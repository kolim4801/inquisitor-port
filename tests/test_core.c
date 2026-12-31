/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <SDL.h>

#include "core/core.h"
#include "platform/platform.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

struct ev_tally {
    uint32_t total;
    uint32_t keydowns;
    uint32_t focus_lost;
    uint32_t user_events;
    uint32_t text_edits;
    uint32_t pad_events;
    Uint32 last_ts;
};
static void count_events_cb(const void *sdl_event_ptr, void *ctx)
{
    const SDL_Event *ev = (const SDL_Event *)sdl_event_ptr;
    struct ev_tally *t = (struct ev_tally *)ctx;
    if (!ev || !t) return;
    t->total++;
    if (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
        t->focus_lost++;
    if (ev->type == SDL_USEREVENT && (ev->user.code == 42 || ev->user.code == 99))
        t->user_events++;
#if SDL_VERSION_ATLEAST(2, 0, 22)
    if (ev->type == SDL_TEXTEDITING_EXT)
        t->text_edits++;
#endif
    if (((ev->type == SDL_CONTROLLERBUTTONDOWN || ev->type == SDL_CONTROLLERBUTTONUP) &&
         ev->cbutton.which == 0x7fff0001) ||
        (ev->type == SDL_CONTROLLERDEVICEREMOVED && ev->cdevice.which == 0x7fff0001)) {
        t->pad_events++;
    }
    if (ev->type == SDL_KEYDOWN) {
        t->keydowns++;
        t->last_ts = ev->common.timestamp;
    }
}

static void destroy_win_cb(const void *ev_ptr, void *ctx)
{
    (void)ev_ptr;
    struct inq_window **wp = (struct inq_window **)ctx;
    if (wp && *wp) {
        inq_window_destroy(*wp);
        *wp = NULL;
    }
}

static void shutdown_platform_cb(const void *ev_ptr, void *ctx)
{
    (void)ev_ptr;
    bool *called = (bool *)ctx;
    if (called) *called = true;
    inq_platform_shutdown();
}

struct reinit_ctx {
    bool ran;
    bool reinit_ok;
    bool pushed_next;
};

static void reinit_platform_cb(const void *ev_ptr, void *ctx)
{
    (void)ev_ptr;
    struct reinit_ctx *rc = (struct reinit_ctx *)ctx;
    if (!rc) return;
    rc->ran = true;
    inq_platform_shutdown();
    rc->reinit_ok = inq_platform_init(false);
    if (rc->reinit_ok) {
        SDL_Event ev = {0};
        ev.type = SDL_USEREVENT;
        ev.user.code = 99;
        rc->pushed_next = (SDL_PushEvent(&ev) == 1);
    }
}

static int check_private_file(const char *root, const char *parent, const char *nested,
                              const char *file, const char *missing, const char *link_path,
                              const char *fifo)
{
    static const char payload[] = "private settings\n";
    char buf[64], err[128];
    char traversal[PATH_MAX + 32], trailing[PATH_MAX + 32];
    snprintf(traversal, sizeof traversal, "%s/parent/../missing", root);
    snprintf(trailing, sizeof trailing, "%s/parent/nested/settings.ini/", root);

    size_t len = sizeof buf;
    bool found = true;
    CHECK(inq_platform_read_private_file_optional(missing, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(!found && len == 0u);
    found = true;
    len = sizeof buf;
    CHECK(inq_platform_read_private_file_optional(file, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(!found && len == 0u);

    CHECK(inq_platform_write_private_file_atomic(file, payload, sizeof payload - 1u,
                                                 true, err, sizeof err) == INQ_FILE_WRITE_OK);
    struct stat st;
    CHECK(lstat(parent, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);
    CHECK(lstat(nested, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);
    CHECK(lstat(file, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(inq_platform_read_private_file_optional(file, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(found && len == sizeof payload - 1u && memcmp(buf, payload, len) == 0);

    CHECK(symlink(file, link_path) == 0);
    CHECK(mkfifo(fifo, 0600) == 0);
    CHECK(!inq_platform_read_private_file_optional(file + 1, buf, sizeof buf, &len,
                                                   &found, err, sizeof err));
    CHECK(inq_platform_write_private_file_atomic(file + 1, payload, sizeof payload - 1u,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    const char *const rejected[] = { traversal, trailing, link_path, fifo };
    for (size_t i = 0u; i < sizeof rejected / sizeof rejected[0]; ++i) {
        CHECK(!inq_platform_read_private_file_optional(rejected[i], buf, sizeof buf, &len,
                                                       &found, err, sizeof err));
        CHECK(inq_platform_write_private_file_atomic(rejected[i], payload, sizeof payload - 1u,
                                                     true, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    }
    return 0;
}

static int check_private_parent_modes(const char *dir_0755, const char *file_0755,
                                      const char *dir_0775, const char *file_0775,
                                      const char *hardlink, const char *nested_0700,
                                      const char *nested_file)
{
    const char *const payloads[] = { "private settings\n", "updated settings\n" };
    char buf[64], err[128];
    struct stat st;
    CHECK(mkdir(dir_0755, 0755) == 0 && chmod(dir_0755, 0755) == 0);
    for (size_t i = 0u; i < sizeof payloads / sizeof payloads[0]; ++i) {
        size_t payload_len = strlen(payloads[i]);
        CHECK(inq_platform_write_private_file_atomic(file_0755, payloads[i], payload_len,
                                                     i == 0u, err, sizeof err) == INQ_FILE_WRITE_OK);
        CHECK(lstat(file_0755, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
        CHECK(lstat(dir_0755, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() &&
              (st.st_mode & 0777) == 0755);
        size_t len = sizeof buf;
        bool found = false;
        CHECK(inq_platform_read_private_file_optional(file_0755, buf, sizeof buf, &len,
                                                      &found, err, sizeof err));
        CHECK(found && len == payload_len && memcmp(buf, payloads[i], len) == 0);
    }

    size_t payload_len = strlen(payloads[0]);
    size_t len = sizeof buf;
    bool found = false;
    CHECK(chmod(file_0755, 0660) == 0);
    CHECK(!inq_platform_read_private_file_optional(file_0755, buf, sizeof buf, &len,
                                                   &found, err, sizeof err));
    CHECK(inq_platform_write_private_file_atomic(file_0755, payloads[0], payload_len,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    CHECK(chmod(file_0755, 0600) == 0);

    CHECK(link(file_0755, hardlink) == 0);
    CHECK(lstat(file_0755, &st) == 0 && st.st_nlink == 2);
    CHECK(!inq_platform_read_private_file_optional(file_0755, buf, sizeof buf, &len,
                                                   &found, err, sizeof err));
    CHECK(inq_platform_write_private_file_atomic(file_0755, payloads[0], payload_len,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    CHECK(unlink(hardlink) == 0);

    CHECK(mkdir(dir_0775, 0775) == 0 && chmod(dir_0775, 0775) == 0);
    CHECK(inq_platform_write_private_file_atomic(file_0775, payloads[0], payload_len,
                                                 true, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    CHECK(inq_platform_write_private_file_atomic(file_0775, payloads[0], payload_len,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    CHECK(!inq_platform_read_private_file_optional(file_0775, buf, sizeof buf, &len,
                                                   &found, err, sizeof err));
    CHECK(lstat(file_0775, &st) == -1 && errno == ENOENT);

    CHECK(mkdir(nested_0700, 0700) == 0 && chmod(nested_0700, 0700) == 0);
    CHECK(!inq_platform_read_private_file_optional(nested_file, buf, sizeof buf, &len,
                                                   &found, err, sizeof err));
    CHECK(inq_platform_write_private_file_atomic(nested_file, payloads[0], payload_len,
                                                 true, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    CHECK(inq_platform_write_private_file_atomic(nested_file, payloads[0], payload_len,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_FAILED);
    return 0;
}

struct canonical_symlink_paths {
    char real_cfg[PATH_MAX + 32];
    char canonical_dir[PATH_MAX + 32];
    char settings_file[PATH_MAX + 48];
    char cfg_link[PATH_MAX + 32];
    char chain_link[PATH_MAX + 32];
    char rel_link[PATH_MAX + 32];
    char rel_up[PATH_MAX + 32];
    char unsafe_target_link[PATH_MAX + 32];
    char dangling_link[PATH_MAX + 32];
    char file_target[PATH_MAX + 32];
    char file_link[PATH_MAX + 32];
};

static int check_private_file_canonical_symlink(const char *root,
                                                const struct canonical_symlink_paths *paths,
                                                const char *nested_0700)
{
    static const char payload[] = "private settings\n";
    char missing[PATH_MAX + 32], linked_dir[PATH_MAX + 32];
    char dangling_dir[PATH_MAX + 32], file_dir[PATH_MAX + 32];
    char canon[PATH_MAX + 32], settings[PATH_MAX + 48];
    char buf[64], err[128];
    snprintf(missing, sizeof missing, "%s/does_not_exist", root);
    snprintf(linked_dir, sizeof linked_dir, "%s/cfg_link/inquisitorport", root);
    snprintf(dangling_dir, sizeof dangling_dir, "%s/dangling_link/inquisitorport", root);
    snprintf(file_dir, sizeof file_dir, "%s/file_link/inquisitorport", root);

    CHECK(mkdir(paths->real_cfg, 0700) == 0 && chmod(paths->real_cfg, 0700) == 0);
    CHECK(symlink(paths->real_cfg, paths->cfg_link) == 0);
    CHECK(symlink("cfg_link", paths->chain_link) == 0);
    CHECK(symlink("./real_cfg", paths->rel_link) == 0);
    CHECK(symlink("../real_cfg", paths->rel_up) == 0);
    CHECK(symlink(nested_0700, paths->unsafe_target_link) == 0);
    CHECK(symlink(missing, paths->dangling_link) == 0);
    FILE *target = fopen(paths->file_target, "wb");
    CHECK(target != NULL);
    CHECK(fclose(target) == 0);
    CHECK(symlink(paths->file_target, paths->file_link) == 0);

    CHECK(inq_platform_canonicalize_existing_dir(paths->cfg_link, canon, sizeof canon));
    CHECK(strcmp(canon, paths->real_cfg) == 0);
    CHECK(inq_platform_canonicalize_existing_dir(linked_dir, canon, sizeof canon));
    CHECK(strcmp(canon, paths->canonical_dir) == 0);

    int n = snprintf(settings, sizeof settings, "%s/settings.ini", canon);
    CHECK(n > 0 && (size_t)n < sizeof settings);
    CHECK(inq_platform_write_private_file_atomic(settings, payload, sizeof payload - 1u,
                                                 true, err, sizeof err) == INQ_FILE_WRITE_OK);
    struct stat st;
    CHECK(lstat(paths->settings_file, &st) == 0 &&
          S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    size_t len = sizeof buf;
    bool found = false;
    CHECK(inq_platform_read_private_file_optional(settings, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(found && len == sizeof payload - 1u && memcmp(buf, payload, len) == 0);

    CHECK(inq_platform_canonicalize_existing_dir(linked_dir, canon, sizeof canon));
    CHECK(strcmp(canon, paths->canonical_dir) == 0);
    const char *const symlinks[] = { paths->chain_link, paths->rel_link, paths->rel_up };
    char symlink_dir[PATH_MAX + 48];
    for (size_t i = 0u; i < sizeof symlinks / sizeof symlinks[0]; ++i) {
        n = snprintf(symlink_dir, sizeof symlink_dir, "%s/inquisitorport", symlinks[i]);
        CHECK(n > 0 && (size_t)n < sizeof symlink_dir);
        CHECK(inq_platform_canonicalize_existing_dir(symlink_dir, canon, sizeof canon));
        CHECK(strcmp(canon, paths->canonical_dir) == 0);
    }
    CHECK(!inq_platform_canonicalize_existing_dir(paths->dangling_link, canon, sizeof canon) &&
          canon[0] == '\0');
    canon[0] = '/';
    CHECK(!inq_platform_canonicalize_existing_dir(dangling_dir, canon, sizeof canon) &&
          canon[0] == '\0');
    CHECK(!inq_platform_canonicalize_existing_dir(paths->file_link, canon, sizeof canon));
    CHECK(!inq_platform_canonicalize_existing_dir(file_dir, canon, sizeof canon));
    CHECK(!inq_platform_canonicalize_existing_dir("relative/dir", canon, sizeof canon));
    CHECK(!inq_platform_canonicalize_existing_dir("/srv/../etc", canon, sizeof canon));
    CHECK(!inq_platform_canonicalize_existing_dir(nested_0700, canon, sizeof canon));
    CHECK(!inq_platform_canonicalize_existing_dir(paths->unsafe_target_link, canon, sizeof canon));
    return 0;
}

static int check_private_file_restrictive_umask(const char *parent, const char *nested,
                                                const char *file)
{
    const char payload[] = "private settings\n";
    char buf[64], err[128];
    size_t len = sizeof buf;
    bool found = false;
    struct stat st;

    CHECK(inq_platform_write_private_file_atomic(file, payload, sizeof payload - 1u,
                                                 true, err, sizeof err) == INQ_FILE_WRITE_OK);
    CHECK(lstat(parent, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);
    CHECK(lstat(nested, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);
    CHECK(lstat(file, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(inq_platform_read_private_file_optional(file, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(found && len == sizeof payload - 1u && memcmp(buf, payload, len) == 0);
    return 0;
}

static int check_private_file_search_only(const char *search_0111, const char *leaf_0700,
                                          const char *search_file)
{
    const char payload[] = "private settings\n";
    char buf[64], err[128];
    size_t len = sizeof buf;
    bool found = false;

    CHECK(mkdir(search_0111, 0700) == 0 && chmod(search_0111, 0700) == 0);
    CHECK(mkdir(leaf_0700, 0700) == 0 && chmod(leaf_0700, 0700) == 0);
    CHECK(chmod(search_0111, 0111) == 0);
    CHECK(inq_platform_write_private_file_atomic(search_file, payload, sizeof payload - 1u,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_OK);
    CHECK(inq_platform_read_private_file_optional(search_file, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(found && len == sizeof payload - 1u && memcmp(buf, payload, len) == 0);
    return 0;
}

static int check_private_file_interrupted_dir(const char *dir_0000, const char *file_0000)
{
    const char payload[] = "private settings\n";
    const size_t payload_len = sizeof payload - 1u;
    char buf[64], err[128];
    size_t len = sizeof buf;
    bool found = false;
    struct stat st;

    CHECK(mkdir(dir_0000, 0700) == 0);
    CHECK(chmod(dir_0000, 0000) == 0);
    enum inq_file_write_status write_status =
        inq_platform_write_private_file_atomic(file_0000, payload, payload_len,
                                               true, err, sizeof err);
    CHECK(lstat(dir_0000, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0000);
    if (geteuid() != 0) {
        CHECK(write_status == INQ_FILE_WRITE_FAILED);
        CHECK(!inq_platform_read_private_file_optional(file_0000, buf, sizeof buf, &len,
                                                       &found, err, sizeof err));
    } else if (write_status == INQ_FILE_WRITE_OK) {
        CHECK(lstat(file_0000, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
        CHECK(inq_platform_read_private_file_optional(file_0000, buf, sizeof buf, &len,
                                                      &found, err, sizeof err));
        CHECK(found && len == payload_len && memcmp(buf, payload, len) == 0);
    } else {
        CHECK(false);
    }
    return 0;
}

struct concurrent_settings_update {
    struct inq_settings cfg;
    uint32_t mask;
};

static bool patch_concurrent_settings(const char *existing, size_t existing_len, bool found,
                                      char *out_buf, size_t out_cap, size_t *out_len,
                                      char *err_buf, size_t err_cap, void *opaque)
{
    const struct concurrent_settings_update *update = opaque;
    return found && inq_settings_patch_buf(existing, existing_len, &update->cfg, update->mask,
                                           out_buf, out_cap, out_len, err_buf, err_cap);
}

static bool settings_lock_path(char *path, size_t cap, const char *dir, const char *base)
{
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    inq_hash64_bytes(&hash, base, strlen(base));
    int n = snprintf(path, cap, "%s/.inql.%016" PRIx64 ".lock", dir, inq_hash64_finish(&hash));
    return n > 0 && (size_t)n < cap;
}

static int check_private_file_concurrent_update(const char *conc_dir)
{
    const char initial[] =
        "# user keep\n[video]\nwidth=800\nheight=600\n[locale]\nlanguage=fr\n"
        "[audio]\nmusic_volume=70\nui_volume=100\n";
    char path[PATH_MAX + 48], err[128];
    int n = snprintf(path, sizeof path, "%s/settings.ini", conc_dir);
    CHECK(n > 0 && (size_t)n < sizeof path);
    CHECK(mkdir(conc_dir, 0700) == 0 && chmod(conc_dir, 0700) == 0);
    CHECK(inq_platform_write_private_file_atomic(path, initial, sizeof initial - 1u,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_OK);

    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);

    struct concurrent_settings_update update;
    inq_settings_defaults(&update.cfg);
    update.mask = pid == 0 ? (INQ_SETTINGS_FIELD_WIDTH | INQ_SETTINGS_FIELD_HEIGHT)
                           : (INQ_SETTINGS_FIELD_MUSIC_VOL | INQ_SETTINGS_FIELD_UI_VOL);
    bool all_ok = true;
    for (uint32_t iter = 0u; iter < 15u; ++iter) {
        if (pid == 0) {
            update.cfg.width = 1024u + iter * 2u;
            update.cfg.height = 768u + iter;
        } else {
            update.cfg.music_volume = 10u + iter;
            update.cfg.ui_volume = 85u - iter;
        }
        enum inq_file_write_status status = inq_platform_update_private_file_atomic(
            path, INQ_SETTINGS_MAX_BYTES, INQ_SETTINGS_MAX_BYTES, false, 5000u,
            patch_concurrent_settings, &update, err, sizeof err);
        if (status != INQ_FILE_WRITE_OK) {
            fprintf(stderr, "%s: concurrent settings update failed: %s\n", path, err);
            all_ok = false;
            break;
        }
    }
    if (pid == 0)
        _exit(all_ok ? 0 : 1);

    int wstatus;
    pid_t waited;
    do {
        waited = waitpid(pid, &wstatus, 0);
    } while (waited < 0 && errno == EINTR);
    CHECK(waited == pid);
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    CHECK(all_ok);

    const char comment[] = "# user keep\n";
    char buf[512];
    size_t len;
    bool found;
    struct inq_settings parsed;
    CHECK(inq_platform_read_private_file_optional(path, buf, sizeof buf, &len,
                                                  &found, err, sizeof err));
    CHECK(found && inq_settings_parse_buf(buf, len, &parsed, err, sizeof err));
    CHECK(parsed.width == 1024u + 14u * 2u && parsed.height == 768u + 14u);
    CHECK(parsed.music_volume == 10u + 14u && parsed.ui_volume == 85u - 14u);
    CHECK(parsed.lang == INQ_LANG_FR);
    CHECK(len >= sizeof comment - 1u && memcmp(buf, comment, sizeof comment - 1u) == 0);

    const char umask_base[] = "umask_settings.ini";
    char lock_path[PATH_MAX + 64];
    n = snprintf(path, sizeof path, "%s/%s", conc_dir, umask_base);
    CHECK(n > 0 && (size_t)n < sizeof path);
    CHECK(settings_lock_path(lock_path, sizeof lock_path, conc_dir, umask_base));
    CHECK(inq_platform_write_private_file_atomic(path, initial, sizeof initial - 1u,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_OK);
    update.mask = INQ_SETTINGS_FIELD_WIDTH;
    mode_t saved_umask = umask(0777);
    enum inq_file_write_status status = inq_platform_update_private_file_atomic(
        path, INQ_SETTINGS_MAX_BYTES, INQ_SETTINGS_MAX_BYTES, false, 5000u,
        patch_concurrent_settings, &update, err, sizeof err);
    umask(saved_umask);
    CHECK(status == INQ_FILE_WRITE_OK);
    struct stat st;
    CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    CHECK(lstat(lock_path, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);

    const char busy_base[] = "busy_settings.ini";
    n = snprintf(path, sizeof path, "%s/%s", conc_dir, busy_base);
    CHECK(n > 0 && (size_t)n < sizeof path);
    CHECK(settings_lock_path(lock_path, sizeof lock_path, conc_dir, busy_base));

    fflush(stdout);
    fflush(stderr);
    int ready_pipe[2], release_pipe[2];
    CHECK(pipe(ready_pipe) == 0);
    if (pipe(release_pipe) != 0) {
        close(ready_pipe[0]);
        close(ready_pipe[1]);
        CHECK(false);
    }
    pid = fork();
    if (pid < 0) {
        close(ready_pipe[0]);
        close(ready_pipe[1]);
        close(release_pipe[0]);
        close(release_pipe[1]);
        CHECK(pid >= 0);
    }
    if (pid == 0) {
        close(ready_pipe[0]);
        close(release_pipe[1]);
        int lfd = open(lock_path, O_RDWR | O_CREAT | O_EXCL, 0600);
        struct flock lock = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
        if (lfd < 0 || fchmod(lfd, 0600) != 0 || fcntl(lfd, F_SETLK, &lock) != 0 ||
            write(ready_pipe[1], "r", 1u) != 1)
            _exit(1);
        /* Release a regressed blocking updater while keeping the pipe open. */
        struct pollfd release_fd = { .fd = release_pipe[0], .events = POLLIN };
        bool release_in_time = poll(&release_fd, 1u, 10000) > 0;
        if (!release_in_time) close(lfd);
        char release;
        bool released = read(release_pipe[0], &release, 1u) == 1 && release == 'q';
        _exit(release_in_time && released ? 0 : 1);
    }

    close(ready_pipe[1]);
    close(release_pipe[0]);
    char ready;
    bool child_ready = read(ready_pipe[0], &ready, 1u) == 1 && ready == 'r';
    close(ready_pipe[0]);
    int saved_errno = 0;
    bool child_released = false;
    if (child_ready) {
        status = inq_platform_update_private_file_atomic(
            path, INQ_SETTINGS_MAX_BYTES, INQ_SETTINGS_MAX_BYTES, false, 20u,
            patch_concurrent_settings, &update, err, sizeof err);
        saved_errno = errno;
        child_released = write(release_pipe[1], "q", 1u) == 1;
    }
    close(release_pipe[1]);
    do {
        waited = waitpid(pid, &wstatus, 0);
    } while (waited < 0 && errno == EINTR);
    CHECK(waited == pid);
    CHECK(child_ready && child_released);
    CHECK(status == INQ_FILE_WRITE_FAILED && saved_errno == EAGAIN);
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);

    n = snprintf(path, sizeof path, "%s/fifo_settings.ini", conc_dir);
    CHECK(n > 0 && (size_t)n < sizeof path);
    CHECK(inq_platform_write_private_file_atomic(path, initial, sizeof initial - 1u,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_OK);
    CHECK(settings_lock_path(lock_path, sizeof lock_path, conc_dir, "fifo_settings.ini"));
    CHECK(mkfifo(lock_path, 0600) == 0);
    status = inq_platform_update_private_file_atomic(
        path, INQ_SETTINGS_MAX_BYTES, INQ_SETTINGS_MAX_BYTES, false, 20u,
        patch_concurrent_settings, &update, err, sizeof err);
    CHECK(status == INQ_FILE_WRITE_FAILED && errno == EACCES);

    n = snprintf(path, sizeof path, "%s/read_race.ini", conc_dir);
    CHECK(n > 0 && (size_t)n < sizeof path);
    CHECK(inq_platform_write_private_file_atomic(path, initial, sizeof initial - 1u,
                                                 false, err, sizeof err) == INQ_FILE_WRITE_OK);

    fflush(stdout);
    fflush(stderr);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        for (uint32_t iter = 0u; iter < 64u; ++iter) {
            update.cfg.width = 1024u + iter;
            if (!inq_settings_patch_buf(initial, sizeof initial - 1u, &update.cfg,
                                        INQ_SETTINGS_FIELD_WIDTH, buf, sizeof buf, &len,
                                        err, sizeof err) ||
                inq_platform_write_private_file_atomic(path, buf, len, false, err, sizeof err) !=
                    INQ_FILE_WRITE_OK) {
                fprintf(stderr, "%s: atomic replacement failed: %s\n", path, err);
                _exit(1);
            }
        }
        _exit(0);
    }

    all_ok = true;
    for (unsigned int iter = 0u; iter < 64u; ++iter) {
        if (!inq_platform_read_private_file_optional(path, buf, sizeof buf, &len,
                                                     &found, err, sizeof err) ||
            !found || !inq_settings_parse_buf(buf, len, &parsed, err, sizeof err)) {
            fprintf(stderr, "%s: concurrent read failed: %s\n",
                    path, err[0] != '\0' ? err : "file missing");
            all_ok = false;
            break;
        }
    }
    do {
        waited = waitpid(pid, &wstatus, 0);
    } while (waited < 0 && errno == EINTR);
    CHECK(waited == pid);
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    CHECK(all_ok);
    return 0;
}

static int clean_private_file_concurrent_dir(const char *conc_dir)
{
    DIR *dir = opendir(conc_dir);
    if (!dir && errno == ENOENT) return 0;
    CHECK(dir != NULL);

    int result = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno != 0) {
                perror(conc_dir);
                result = 1;
            }
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        if (unlinkat(dirfd(dir), entry->d_name, 0) != 0) {
            perror(entry->d_name);
            result = 1;
        }
    }
    if (closedir(dir) != 0) {
        perror(conc_dir);
        result = 1;
    }
    return result;
}

static char *canonical_writable_dir(const char *path)
{
    if (!path || !*path) return NULL;
    char *real = realpath(path, NULL);
    struct stat st;
    if (real && stat(real, &st) == 0 && S_ISDIR(st.st_mode) && access(real, W_OK | X_OK) == 0)
        return real;
    free(real);
    return NULL;
}

static char *resolve_temp_root(void)
{
    char *storage = canonical_writable_dir("/srv/storage/tmp");
    if (!storage || strcmp(storage, "/srv/storage/tmp") != 0) {
        free(storage);
        return NULL;
    }
    char *env = canonical_writable_dir(getenv("TMPDIR"));
    if (env && (strcmp(env, storage) == 0 ||
                strncmp(env, "/srv/storage/tmp/", sizeof "/srv/storage/tmp/" - 1u) == 0)) {
        free(storage);
        return env;
    }
    free(env);
    return storage;
}

static int test_private_file(void)
{
    char *tmp = resolve_temp_root();
    if (!tmp) {
        fputs("SKIP private_file: /srv/storage/tmp unavailable\n", stderr);
        return 0;
    }
    char root[PATH_MAX];
    int n = snprintf(root, sizeof root, "%s/inq-core-XXXXXX", tmp);
    free(tmp);
    CHECK(n > 0 && (size_t)n < sizeof root && root[0] == '/');
    CHECK(mkdtemp(root) != NULL);

    char parent[PATH_MAX + 32], nested[PATH_MAX + 32], file[PATH_MAX + 32];
    char missing[PATH_MAX + 32], link_path[PATH_MAX + 32], fifo[PATH_MAX + 32];
    char dir_0755[PATH_MAX + 32], file_0755[PATH_MAX + 32];
    char dir_0775[PATH_MAX + 32], file_0775[PATH_MAX + 32];
    char hardlink[PATH_MAX + 32], nested_0700[PATH_MAX + 32], nested_file[PATH_MAX + 48];
    char umask_parent[PATH_MAX + 32], umask_nested[PATH_MAX + 32], umask_file[PATH_MAX + 48];
    char search_0111[PATH_MAX + 32], leaf_0700[PATH_MAX + 32], search_file[PATH_MAX + 48];
    char dir_0000[PATH_MAX + 32], file_0000[PATH_MAX + 32], conc_dir[PATH_MAX + 32];
    struct canonical_symlink_paths canon_paths;
    snprintf(parent, sizeof parent, "%s/parent", root);
    snprintf(nested, sizeof nested, "%s/parent/nested", root);
    snprintf(file, sizeof file, "%s/parent/nested/settings.ini", root);
    snprintf(missing, sizeof missing, "%s/missing", root);
    snprintf(link_path, sizeof link_path, "%s/link", root);
    snprintf(fifo, sizeof fifo, "%s/fifo", root);
    snprintf(dir_0755, sizeof dir_0755, "%s/mode_0755", root);
    snprintf(file_0755, sizeof file_0755, "%s/mode_0755/settings.ini", root);
    snprintf(dir_0775, sizeof dir_0775, "%s/mode_0775", root);
    snprintf(file_0775, sizeof file_0775, "%s/mode_0775/settings.ini", root);
    snprintf(hardlink, sizeof hardlink, "%s/hardlink", root);
    snprintf(nested_0700, sizeof nested_0700, "%s/mode_0775/nested_0700", root);
    snprintf(nested_file, sizeof nested_file, "%s/mode_0775/nested_0700/settings.ini", root);
    snprintf(umask_parent, sizeof umask_parent, "%s/umask_parent", root);
    snprintf(umask_nested, sizeof umask_nested, "%s/umask_parent/nested", root);
    snprintf(umask_file, sizeof umask_file, "%s/umask_parent/nested/settings.ini", root);
    snprintf(search_0111, sizeof search_0111, "%s/search_0111", root);
    snprintf(leaf_0700, sizeof leaf_0700, "%s/search_0111/leaf_0700", root);
    snprintf(search_file, sizeof search_file, "%s/search_0111/leaf_0700/settings.ini", root);
    snprintf(dir_0000, sizeof dir_0000, "%s/mode_0000", root);
    snprintf(file_0000, sizeof file_0000, "%s/mode_0000/settings.ini", root);
    snprintf(conc_dir, sizeof conc_dir, "%s/concurrent", root);
    snprintf(canon_paths.real_cfg, sizeof canon_paths.real_cfg, "%s/real_cfg", root);
    snprintf(canon_paths.canonical_dir, sizeof canon_paths.canonical_dir,
             "%s/real_cfg/inquisitorport", root);
    snprintf(canon_paths.settings_file, sizeof canon_paths.settings_file,
             "%s/real_cfg/inquisitorport/settings.ini", root);
    snprintf(canon_paths.cfg_link, sizeof canon_paths.cfg_link, "%s/cfg_link", root);
    snprintf(canon_paths.chain_link, sizeof canon_paths.chain_link, "%s/chain_link", root);
    snprintf(canon_paths.rel_link, sizeof canon_paths.rel_link, "%s/rel_link", root);
    snprintf(canon_paths.rel_up, sizeof canon_paths.rel_up, "%s/real_cfg/rel_up", root);
    snprintf(canon_paths.unsafe_target_link, sizeof canon_paths.unsafe_target_link,
             "%s/unsafe_target_link", root);
    snprintf(canon_paths.dangling_link, sizeof canon_paths.dangling_link, "%s/dangling_link", root);
    snprintf(canon_paths.file_target, sizeof canon_paths.file_target, "%s/file_target", root);
    snprintf(canon_paths.file_link, sizeof canon_paths.file_link, "%s/file_link", root);

    int result = check_private_file(root, parent, nested, file, missing, link_path, fifo);
    if (result == 0)
        result = check_private_parent_modes(dir_0755, file_0755, dir_0775, file_0775,
                                            hardlink, nested_0700, nested_file);
    if (result == 0)
        result = check_private_file_canonical_symlink(root, &canon_paths, nested_0700);
    if (result == 0) {
        mode_t saved_umask = umask(0777);
        result = check_private_file_restrictive_umask(umask_parent, umask_nested, umask_file);
        umask(saved_umask);
    }
    if (result == 0)
        result = check_private_file_search_only(search_0111, leaf_0700, search_file);
    if (result == 0)
        result = check_private_file_interrupted_dir(dir_0000, file_0000);
    if (result == 0)
        result = check_private_file_concurrent_update(conc_dir);

    if (clean_private_file_concurrent_dir(conc_dir) != 0)
        result = 1;
    (void)chmod(umask_parent, 0700);
    (void)chmod(umask_nested, 0700);
    (void)chmod(search_0111, 0700);
    (void)chmod(dir_0000, 0700);
    (void)chmod(leaf_0700, 0700);
    const char *const files[] = {
        fifo, link_path, file, missing, hardlink, file_0755, file_0775, nested_file,
        umask_file, search_file, file_0000, canon_paths.settings_file, canon_paths.file_target,
        canon_paths.cfg_link, canon_paths.dangling_link, canon_paths.file_link,
        canon_paths.chain_link, canon_paths.rel_link, canon_paths.rel_up,
        canon_paths.unsafe_target_link
    };
    for (size_t i = 0u; i < sizeof files / sizeof files[0]; ++i) {
        if (unlink(files[i]) != 0 && errno != ENOENT) {
            perror(files[i]);
            result = 1;
        }
    }
    const char *const dirs[] = {
        nested, parent, dir_0755, nested_0700, dir_0775,
        umask_nested, umask_parent, leaf_0700, search_0111, dir_0000,
        canon_paths.canonical_dir, canon_paths.real_cfg, conc_dir, root
    };
    for (size_t i = 0u; i < sizeof dirs / sizeof dirs[0]; ++i) {
        if (rmdir(dirs[i]) != 0 && errno != ENOENT) {
            perror(dirs[i]);
            result = 1;
        }
    }
    return result;
}

int main(void)
{
    int64_t si = 0;
    uint64_t su = 0;
    size_t ss = 0;
    CHECK(inq_add_i64(10, 20, &si) && si == 30);
    CHECK(!inq_add_i64(INT64_MAX, 1, &si));
    CHECK(!inq_add_i64(INT64_MIN, -1, &si));
    CHECK(inq_sub_i64(10, 25, &si) && si == -15);
    CHECK(!inq_sub_i64(INT64_MIN, 1, &si));
    CHECK(inq_sub_i64(-5, INT64_MIN, &si) && si == INT64_MAX - 4);
    CHECK(inq_mul_i64(-7, 6, &si) && si == -42);
    CHECK(!inq_mul_i64(INT64_MIN, -1, &si));
    CHECK(!inq_mul_i64(INT64_MAX / 2 + 1, 2, &si));
    CHECK(inq_add_u64(10u, 20u, &su) && su == 30u);
    CHECK(!inq_add_u64(UINT64_MAX, 1u, &su));
    CHECK(inq_mul_size(0u, SIZE_MAX, &ss) && ss == 0u);
    CHECK(!inq_mul_size(SIZE_MAX, 2u, &ss));

    inq_log_set_level(INQ_LOG_DEBUG);
    CHECK(inq_log_get_level() == INQ_LOG_DEBUG);
    inq_log_set_level((enum inq_log_level)99);
    CHECK(inq_log_get_level() == INQ_LOG_DEBUG);
    inq_log_set_level(INQ_LOG_ERROR);
    CHECK(inq_log_get_level() == INQ_LOG_ERROR);
    inq_logf(INQ_LOG_INFO, "test", "suppressed");
    inq_log_set_level(INQ_LOG_WARN);

    struct inq_rng r1, r2, r3;
    inq_rng_seed_stream(&r1, 0u, INQ_RNG_WORLD);
    inq_rng_seed_stream(&r2, 0u, INQ_RNG_WORLD);
    inq_rng_seed_stream(&r3, 0u, INQ_RNG_COMBAT);
    uint64_t v1 = inq_rng_next_u64(&r1), v2 = inq_rng_next_u64(&r2), v3 = inq_rng_next_u64(&r3);
    CHECK(v1 == v2 && v1 != v3);
    CHECK(inq_rng_range_u32(&r1, 0u) == 0u);
    for (int i = 0; i < 64; ++i)
        CHECK(inq_rng_range_u32(&r1, 7u) < 7u);

    struct inq_hash64 h1, h2;
    inq_hash64_init(&h1);
    CHECK(inq_hash64_finish(&h1) == UINT64_C(0xcbf29ce484222325));
    inq_hash64_bytes(&h1, "foobar", 6u);
    CHECK(inq_hash64_finish(&h1) == UINT64_C(0x85944171f73967e8));

    static const uint8_t le_ref[12] = { 1, 2, 3, 4, 8, 7, 6, 5, 4, 3, 2, 1 };
    inq_hash64_init(&h1);
    inq_hash64_bytes(&h1, le_ref, sizeof le_ref);
    inq_hash64_init(&h2);
    inq_hash64_u32_le(&h2, 0x04030201u);
    inq_hash64_u64_le(&h2, UINT64_C(0x0102030405060708));
    CHECK(inq_hash64_finish(&h1) == inq_hash64_finish(&h2));

    struct inq_settings cfg;
    char err[128];
    inq_settings_defaults(&cfg);
    CHECK(cfg.width == 800u && cfg.height == 600u && cfg.fullscreen && cfg.lang == INQ_LANG_EN);
    CHECK(cfg.vsync && cfg.smooth_camera && cfg.enhanced_gfx);
    CHECK(cfg.display_filter == INQ_FILTER_LINEAR && !cfg.crt_scanlines &&
          !cfg.curved_screen && !cfg.stretch_fill && cfg.borders == INQ_BORDERS_TOUCH);
    CHECK(cfg.master_volume == 80u && cfg.music_volume == 70u && cfg.sfx_volume == 80u);
    CHECK(cfg.ambient_volume == 100u && cfg.ambient_ogg_volume == 100u &&
          cfg.player_volume == 100u && cfg.npc_volume == 100u &&
          cfg.other_volume == 100u && cfg.ui_volume == 100u);

    static const char legacy_ini[] = "[audio]\nmaster_volume=80\nmusic_volume=70\nsfx_volume=80\n";
    CHECK(inq_settings_parse_buf(legacy_ini, sizeof legacy_ini - 1u, &cfg, err, sizeof err));
    CHECK(cfg.enhanced_gfx);
    CHECK(cfg.ambient_volume == 100u && cfg.ambient_ogg_volume == 100u &&
          cfg.player_volume == 100u && cfg.npc_volume == 100u &&
          cfg.other_volume == 100u && cfg.ui_volume == 100u);

    const char *ini_ok =
        "# sample\n[video]\nwidth=1024\nheight=768\nfullscreen=true\nrenderer=gles2\n"
        "[locale]\nlanguage=es\n[audio]\nmaster_volume=50\nmusic_volume=40\nsfx_volume=30\n"
        "ambient_volume=0\nambient_ogg_volume=100\nplayer_volume=61\n"
        "npc_volume=62\nother_volume=63\nui_volume=64\n";
    CHECK(inq_settings_parse_buf(ini_ok, strlen(ini_ok), &cfg, err, sizeof err));
    CHECK(cfg.width == 1024u && cfg.height == 768u && cfg.fullscreen);
    CHECK(cfg.renderer == INQ_RENDER_GLES2 && cfg.lang == INQ_LANG_ES);
    CHECK(cfg.master_volume == 50u && cfg.music_volume == 40u && cfg.sfx_volume == 30u);
    CHECK(cfg.ambient_volume == 0u && cfg.ambient_ogg_volume == 100u &&
          cfg.player_volume == 61u && cfg.npc_volume == 62u &&
          cfg.other_volume == 63u && cfg.ui_volume == 64u);

    struct inq_settings windowed_cfg;
    static const char windowed_ini[] = "[video]\nfullscreen=false\n";
    CHECK(inq_settings_parse_buf(windowed_ini, sizeof windowed_ini - 1u, &windowed_cfg, err, sizeof err));
    CHECK(!windowed_cfg.fullscreen);

    struct inq_settings disk_cfg = cfg;
    disk_cfg.width = 1280u;
    disk_cfg.height = 720u;
    disk_cfg.fullscreen = true;
    disk_cfg.lang = INQ_LANG_FR;
    disk_cfg.renderer = INQ_RENDER_GLES2;
    disk_cfg.master_volume = 44u;
    disk_cfg.ui_volume = 77u;
    struct inq_settings changed = cfg;
    changed.width = 1920u;
    changed.height = 1080u;
    changed.fullscreen = false;
    changed.renderer = INQ_RENDER_SOFTWARE;
    changed.master_volume = 10u;
    changed.ui_volume = 20u;
    changed.enhanced_gfx = false;
    changed.music_volume = 30u;
    inq_settings_merge_fields(&disk_cfg, &changed,
                              INQ_SETTINGS_FIELD_WIDTH | INQ_SETTINGS_FIELD_HEIGHT);
    CHECK(disk_cfg.width == 1920u && disk_cfg.height == 1080u);
    CHECK(disk_cfg.fullscreen && disk_cfg.lang == INQ_LANG_FR &&
          disk_cfg.renderer == INQ_RENDER_GLES2);
    CHECK(disk_cfg.master_volume == 44u && disk_cfg.ui_volume == 77u);
    CHECK(disk_cfg.enhanced_gfx);

    changed.width = cfg.width;
    changed.height = cfg.height;
    inq_settings_merge_fields(&disk_cfg, &changed,
                              INQ_SETTINGS_FIELD_MASTER_VOL | INQ_SETTINGS_FIELD_UI_VOL |
                              INQ_SETTINGS_FIELD_ENHANCED_GFX);
    CHECK(disk_cfg.master_volume == 10u && disk_cfg.ui_volume == 20u && !disk_cfg.enhanced_gfx);
    CHECK(disk_cfg.width == 1920u && disk_cfg.height == 1080u &&
          disk_cfg.fullscreen && disk_cfg.lang == INQ_LANG_FR &&
          disk_cfg.renderer == INQ_RENDER_GLES2 && disk_cfg.music_volume == 40u);

    static const char commented_ini[] =
        "# header\n\n[video]\nrenderer=gles2\n\n[locale]\nlanguage=es\n\n"
        "[audio]\n; audio comment\nmusic_volume = 40  \t";
    static const char expected_music_patch[] =
        "# header\n\n[video]\nrenderer=gles2\n\n[locale]\nlanguage=es\n\n"
        "[audio]\n; audio comment\nmusic_volume = 99  \t";
    char patched_ini[512];
    size_t patched_len;
    struct inq_settings patched_cfg;
    changed.music_volume = 99u;
    CHECK(inq_settings_patch_buf(commented_ini, sizeof commented_ini - 1u,
                                 &changed, INQ_SETTINGS_FIELD_MUSIC_VOL,
                                 patched_ini, sizeof patched_ini, &patched_len,
                                 err, sizeof err));
    CHECK(patched_len == sizeof expected_music_patch - 1u &&
          memcmp(patched_ini, expected_music_patch, sizeof expected_music_patch) == 0);
    CHECK(inq_settings_parse_buf(patched_ini, patched_len, &patched_cfg, err, sizeof err));
    CHECK(patched_cfg.music_volume == 99u && patched_cfg.lang == INQ_LANG_ES &&
          patched_cfg.renderer == INQ_RENDER_GLES2);

    static const char audio_only_ini[] = "# keep\n[audio]\nmusic_volume=50";
    static const char expected_video_patch[] =
        "# keep\n[audio]\nmusic_volume=50\n[video]\nwidth=1280\nheight=720\n";
    changed.width = 1280u;
    changed.height = 720u;
    CHECK(inq_settings_patch_buf(audio_only_ini, sizeof audio_only_ini - 1u,
                                 &changed, INQ_SETTINGS_FIELD_WIDTH | INQ_SETTINGS_FIELD_HEIGHT,
                                 patched_ini, sizeof patched_ini, &patched_len,
                                 err, sizeof err));
    CHECK(patched_len == sizeof expected_video_patch - 1u &&
          memcmp(patched_ini, expected_video_patch, sizeof expected_video_patch) == 0);
    CHECK(inq_settings_parse_buf(patched_ini, patched_len, &patched_cfg, err, sizeof err));
    CHECK(patched_cfg.width == 1280u && patched_cfg.height == 720u &&
          patched_cfg.music_volume == 50u);

    changed = cfg;
    changed.display_filter = INQ_FILTER_HD;
    changed.enhanced_gfx = false;
    changed.crt_scanlines = true;
    changed.curved_screen = true;
    changed.stretch_fill = true;
    changed.borders = INQ_BORDERS_ART;
    changed.vsync = false;
    changed.smooth_camera = false;
    changed.brightness = 75u;
    changed.readable_dialogue = false;
    changed.width = 1920u;
    CHECK(inq_settings_patch_buf(ini_ok, strlen(ini_ok), &changed,
                                 INQ_SETTINGS_FIELD_DISPLAY_FILTER | INQ_SETTINGS_FIELD_ENHANCED_GFX |
                                 INQ_SETTINGS_FIELD_CRT_SCANLINES |
                                 INQ_SETTINGS_FIELD_CURVED_SCREEN | INQ_SETTINGS_FIELD_STRETCH_FILL |
                                 INQ_SETTINGS_FIELD_BORDERS | INQ_SETTINGS_FIELD_VSYNC |
                                 INQ_SETTINGS_FIELD_SMOOTH_CAMERA | INQ_SETTINGS_FIELD_BRIGHTNESS |
                                 INQ_SETTINGS_FIELD_READABLE_DIALOGUE, patched_ini, sizeof patched_ini,
                                 &patched_len, err, sizeof err));
    CHECK(inq_settings_parse_buf(patched_ini, patched_len, &patched_cfg, err, sizeof err));
    CHECK(patched_cfg.width == cfg.width && patched_cfg.height == cfg.height &&
          patched_cfg.fullscreen == cfg.fullscreen && patched_cfg.renderer == cfg.renderer &&
          patched_cfg.lang == cfg.lang && patched_cfg.master_volume == cfg.master_volume &&
          patched_cfg.music_volume == cfg.music_volume && patched_cfg.sfx_volume == cfg.sfx_volume &&
          patched_cfg.ambient_volume == cfg.ambient_volume &&
          patched_cfg.ambient_ogg_volume == cfg.ambient_ogg_volume &&
          patched_cfg.player_volume == cfg.player_volume && patched_cfg.npc_volume == cfg.npc_volume &&
          patched_cfg.other_volume == cfg.other_volume && patched_cfg.ui_volume == cfg.ui_volume &&
          patched_cfg.display_filter == INQ_FILTER_HD && !patched_cfg.enhanced_gfx &&
          patched_cfg.crt_scanlines &&
          patched_cfg.curved_screen && patched_cfg.stretch_fill && patched_cfg.borders == INQ_BORDERS_ART &&
          !patched_cfg.vsync && !patched_cfg.smooth_camera &&
          patched_cfg.brightness == 75u && !patched_cfg.readable_dialogue);
    cfg.display_filter = INQ_FILTER_HD;
    cfg.enhanced_gfx = false;
    cfg.crt_scanlines = true;
    cfg.curved_screen = true;
    cfg.stretch_fill = true;
    cfg.borders = INQ_BORDERS_ART;
    cfg.vsync = false;
    cfg.smooth_camera = false;
    CHECK(inq_settings_validate(&cfg, err, sizeof err));
    cfg.brightness = 75u;
    cfg.readable_dialogue = false;
    char ini_formatted[1024], small[8];
    size_t ini_len = 0u;
    memset(ini_formatted, 'x', sizeof ini_formatted);
    CHECK(inq_settings_format_buf(&cfg, ini_formatted, sizeof ini_formatted, &ini_len,
                                  err, sizeof err));
    CHECK(ini_len > 0u && ini_len < sizeof ini_formatted && ini_formatted[ini_len] == '\0');
    struct inq_settings roundtrip;
    CHECK(inq_settings_parse_buf(ini_formatted, ini_len, &roundtrip, err, sizeof err));
    CHECK(roundtrip.width == cfg.width && roundtrip.height == cfg.height &&
          roundtrip.fullscreen == cfg.fullscreen && roundtrip.lang == cfg.lang &&
          roundtrip.renderer == cfg.renderer && roundtrip.master_volume == cfg.master_volume &&
          roundtrip.music_volume == cfg.music_volume && roundtrip.sfx_volume == cfg.sfx_volume &&
          roundtrip.ambient_volume == cfg.ambient_volume &&
          roundtrip.ambient_ogg_volume == cfg.ambient_ogg_volume &&
          roundtrip.player_volume == cfg.player_volume && roundtrip.npc_volume == cfg.npc_volume &&
          roundtrip.other_volume == cfg.other_volume && roundtrip.ui_volume == cfg.ui_volume &&
          roundtrip.display_filter == INQ_FILTER_HD && !roundtrip.enhanced_gfx &&
          roundtrip.crt_scanlines &&
          roundtrip.curved_screen && roundtrip.stretch_fill && roundtrip.borders == INQ_BORDERS_ART &&
          roundtrip.vsync == cfg.vsync && roundtrip.smooth_camera == cfg.smooth_camera &&
          roundtrip.brightness == cfg.brightness && roundtrip.readable_dialogue == cfg.readable_dialogue);
    memset(small, 'x', sizeof small);
    CHECK(!inq_settings_format_buf(&cfg, small, sizeof small, &ini_len, err, sizeof err));
    CHECK(ini_len == 0u && small[0] == '\0' && err[0] != '\0');

    struct inq_settings invalid = cfg;
    invalid.width = 0u;
    CHECK(!inq_settings_validate(&invalid, err, sizeof err) && err[0] != '\0');
    invalid = cfg;
    invalid.height = 4321u;
    CHECK(!inq_settings_validate(&invalid, err, sizeof err) && err[0] != '\0');
    invalid = cfg;
    invalid.lang = (enum inq_lang)(INQ_LANG_ES + 1);
    CHECK(!inq_settings_validate(&invalid, err, sizeof err) && err[0] != '\0');
    invalid = cfg;
    invalid.renderer = (enum inq_renderer_backend)(INQ_RENDER_SOFTWARE + 1);
    CHECK(!inq_settings_validate(&invalid, err, sizeof err) && err[0] != '\0');
    invalid = cfg;
    invalid.ui_volume = 101u;
    CHECK(!inq_settings_validate(&invalid, err, sizeof err) && err[0] != '\0');

    CHECK(!inq_settings_parse_buf("[bogus]\nx=1\n", 12u, &cfg, err, sizeof err) && err[0] != '\0');
    CHECK(!inq_settings_parse_buf("[video]\ndisplay_filter=bogus\n", strlen("[video]\ndisplay_filter=bogus\n"), &cfg, err, sizeof err));
    CHECK(!inq_settings_parse_buf("[video]\nborders=bogus\n", strlen("[video]\nborders=bogus\n"), &cfg, err, sizeof err));
    CHECK(!inq_settings_parse_buf("[video]\nvsync=bogus\n", strlen("[video]\nvsync=bogus\n"), &cfg, err, sizeof err));
    CHECK(!inq_settings_parse_buf("[video]\nsmooth_camera=bogus\n", strlen("[video]\nsmooth_camera=bogus\n"), &cfg, err, sizeof err));
    CHECK(!inq_settings_parse_buf("[video]\nwidth=100\n", 18u, &cfg, err, sizeof err));
    CHECK(!inq_settings_parse_buf(ini_ok, (size_t)INQ_SETTINGS_MAX_BYTES + 1u, &cfg, err, sizeof err));
    CHECK(!inq_settings_load_file("/nonexistent/inq/settings.ini", &cfg, err, sizeof err));
    CHECK(test_private_file() == 0);

    struct inq_platform_paths paths;
    CHECK(setenv("HOME", "/home/inqtest", 1) == 0);
    CHECK(setenv("XDG_CONFIG_HOME", "relative/dir", 1) == 0);
    CHECK(setenv("XDG_DATA_HOME", "/tmp/../etc", 1) == 0);
    CHECK(inq_platform_resolve_paths(&paths));
    CHECK(strcmp(paths.config_dir, "/home/inqtest/.config/inquisitorport") == 0);
    CHECK(strcmp(paths.data_dir, "/home/inqtest/.local/share/inquisitorport") == 0);
    CHECK(strcmp(paths.save_dir, "/home/inqtest/.local/share/inquisitorport/saves") == 0);

    CHECK(setenv("XDG_CONFIG_HOME", "/opt/inq_cfg/", 1) == 0);
    CHECK(setenv("XDG_DATA_HOME", "/opt/inq_data", 1) == 0);
    CHECK(inq_platform_resolve_paths(&paths));
    CHECK(strcmp(paths.config_dir, "/opt/inq_cfg/inquisitorport") == 0);
    CHECK(strcmp(paths.data_dir, "/opt/inq_data/inquisitorport") == 0);

    CHECK(setenv("XDG_CONFIG_HOME", "/opt/inq_cfg/./sub//", 1) == 0);
    CHECK(inq_platform_resolve_paths(&paths));
    CHECK(strcmp(paths.config_dir, "/opt/inq_cfg/sub/inquisitorport") == 0);

    CHECK(unsetenv("XDG_CONFIG_HOME") == 0 && unsetenv("XDG_DATA_HOME") == 0);
    CHECK(setenv("HOME", "relhome", 1) == 0);
    CHECK(!inq_platform_resolve_paths(&paths));

    uint64_t t0 = inq_monotonic_ns();
    inq_sleep_ms(2u);
    uint64_t t1 = inq_monotonic_ns();
    CHECK(t0 > 0u && t1 >= t0);
    uint64_t past_start = inq_monotonic_ns();
    inq_sleep_until_ns(past_start - 1u);
    CHECK(inq_monotonic_ns() - past_start < UINT64_C(100000000));
    uint64_t deadline = inq_monotonic_ns() + UINT64_C(1000000);
    inq_sleep_until_ns(deadline);
    CHECK(inq_monotonic_ns() >= deadline);

    struct inq_pacer pacer;
    inq_pacer_init(NULL, INQ_PACE_EVENT_ONLY, 0u);
    inq_pacer_set_mode(NULL, INQ_PACE_ACTIVE);
    inq_pacer_mark_dirty(NULL);
    inq_pacer_note_rendered(NULL);
    inq_pacer_step_tick(NULL, 0u);
    CHECK(!inq_pacer_should_render(NULL));
    CHECK(inq_pacer_next_timeout_ms(NULL, 0u, UINT64_MAX) == 0);
    inq_pacer_init(&pacer, INQ_PACE_EVENT_ONLY, 0u);
    CHECK(pacer.tick_ns == 16666667u && !pacer.have_tick);
    CHECK(inq_pacer_should_render(&pacer));
    CHECK(inq_pacer_next_timeout_ms(&pacer, 0u, UINT64_MAX) == 0);
    inq_pacer_note_rendered(&pacer);
    CHECK(!inq_pacer_should_render(&pacer));
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, UINT64_MAX) == -1);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, 100u) == 0);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 101u, 100u) == 0);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, 101u) == 1);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, 1000101u) == 2);
    CHECK(inq_pacer_next_timeout_ms(&pacer, 0u, UINT64_MAX - 1u) == INT32_MAX);
    inq_pacer_mark_dirty(&pacer);
    CHECK(inq_pacer_should_render(&pacer));
    CHECK(inq_pacer_next_timeout_ms(&pacer, 0u, UINT64_MAX) == 0);

    const enum inq_pace_mode tick_modes[] = {INQ_PACE_ADAPTIVE, INQ_PACE_ACTIVE};
    for (size_t i = 0u; i < sizeof tick_modes / sizeof tick_modes[0]; ++i) {
        enum inq_pace_mode other = (tick_modes[i] == INQ_PACE_ADAPTIVE)
            ? INQ_PACE_ACTIVE : INQ_PACE_ADAPTIVE;
        inq_pacer_init(&pacer, INQ_PACE_EVENT_ONLY, 0u);
        inq_pacer_set_mode(&pacer, tick_modes[i]);
        CHECK(pacer.mode == tick_modes[i] && pacer.dirty && !pacer.have_tick);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, UINT64_MAX) == 0);
        inq_pacer_note_rendered(&pacer);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 100u, UINT64_MAX) == 17);
        CHECK(pacer.have_tick && pacer.next_tick_ns == 16666767u);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 101u, 1000101u) == 1);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 101u, 20000101u) == 17);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 16666767u, UINT64_MAX) == 0);
        inq_pacer_step_tick(&pacer, 50000000u);
        CHECK(pacer.next_tick_ns == 50000101u);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 50000000u, UINT64_MAX) == 1);
        inq_pacer_step_tick(&pacer, 66666768u);
        CHECK(pacer.next_tick_ns == 83333435u);
        CHECK(inq_pacer_next_timeout_ms(&pacer, 66666768u, UINT64_MAX) == 17);
        inq_pacer_set_mode(&pacer, tick_modes[i]);
        CHECK(!pacer.dirty && pacer.have_tick && pacer.next_tick_ns == 83333435u);
        inq_pacer_set_mode(&pacer, other);
        CHECK(pacer.mode == other && pacer.dirty && pacer.have_tick &&
              pacer.next_tick_ns == 83333435u);
        inq_pacer_init(&pacer, tick_modes[i], 0u);
        inq_pacer_note_rendered(&pacer);
        inq_pacer_step_tick(&pacer, UINT64_MAX - 1u);
        CHECK(pacer.next_tick_ns == UINT64_MAX);
        CHECK(inq_pacer_next_timeout_ms(&pacer, UINT64_MAX - 1u, UINT64_MAX) == 1);
        CHECK(inq_pacer_next_timeout_ms(&pacer, UINT64_MAX, UINT64_MAX) == 0);
    }
    inq_pacer_set_mode(&pacer, INQ_PACE_EVENT_ONLY);
    inq_pacer_note_rendered(&pacer);
    CHECK(inq_pacer_next_timeout_ms(&pacer, UINT64_MAX, UINT64_MAX) == -1);

    bool quit = true;
    struct inq_event_wait_result event_wait = {true, true, true};
    CHECK(inq_platform_init(true));
    CHECK(inq_window_create("t", 800u, 600u, false) == NULL);
    CHECK(inq_window_create("t", UINT32_MAX, 600u, false) == NULL);
    CHECK(inq_window_create("t", 800u, UINT32_MAX, false) == NULL);
    CHECK(inq_window_pump_events(NULL, &quit) && !quit);
    CHECK(inq_window_wait_events(NULL, 0, NULL, NULL, &event_wait));
    CHECK(!event_wait.received_event && !event_wait.window_damaged &&
          !event_wait.quit_requested);
    uint64_t hl_t0 = inq_monotonic_ns();
    CHECK(inq_window_wait_events(NULL, 5, NULL, NULL, &event_wait));
    CHECK(inq_monotonic_ns() - hl_t0 >= UINT64_C(3000000));
    CHECK(!event_wait.received_event && !event_wait.window_damaged &&
          !event_wait.quit_requested);
    CHECK(!inq_window_wait_events(NULL, -1, NULL, NULL, &event_wait));
    inq_platform_shutdown();

    CHECK(setenv("SDL_VIDEODRIVER", "dummy", 1) == 0);
    CHECK(setenv("SDL_AUTO_UPDATE_JOYSTICKS", "0", 1) == 0);
    CHECK(setenv("SDL_AUTO_UPDATE_SENSORS", "0", 1) == 0);
    CHECK(setenv("SDL_JOYSTICK_HIDAPI", "0", 1) == 0);
    CHECK(inq_platform_init(false));
    CHECK(inq_window_create("bad", UINT32_MAX, 600u, false) == NULL);
    CHECK(inq_window_create("bad", 800u, UINT32_MAX, false) == NULL);
    struct inq_window *w1 = inq_window_create("w1", 800u, 600u, false);
    struct inq_window *w2 = inq_window_create("w2", 800u, 600u, false);
    CHECK(w1 != NULL && w2 != NULL);

    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(inq_window_wait_events(w2, 0, NULL, NULL, &event_wait));
    CHECK(!event_wait.quit_requested);
    CHECK(inq_window_pump_events(w1, &quit) && !quit);
    CHECK(inq_window_wait_events(w1, 1, NULL, NULL, &event_wait));
    CHECK(!event_wait.received_event && !event_wait.window_damaged &&
          !event_wait.quit_requested);

    uint32_t id1 = inq_window_id(w1), id2 = inq_window_id(w2);
    CHECK(id1 != 0u && id2 != 0u && id1 != id2);
    CHECK(inq_window_native_handle(w1) != NULL);

    SDL_Event ev = {0};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = id2;
    ev.key.keysym.sym = SDLK_a;
    Uint32 t_lo = SDL_GetTicks();
    for (int k = 0; k < 8; ++k) CHECK(SDL_PushEvent(&ev) == 1);
    Uint32 t_hi = SDL_GetTicks();
    SDL_Event fl_ev = {0};
    fl_ev.type = SDL_WINDOWEVENT;
    fl_ev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    fl_ev.window.windowID = id2;
    CHECK(SDL_PushEvent(&fl_ev) == 1);
    SDL_Event ue = {0};
    ue.type = SDL_USEREVENT;
    ue.user.windowID = id2;
    ue.user.code = 42;
    CHECK(SDL_PushEvent(&ue) == 1);
    inq_sleep_ms(30u);
    Uint32 t_after_sleep = SDL_GetTicks();
    struct ev_tally ev_t1 = {0};
    CHECK(inq_window_wait_events(w1, 0, count_events_cb, &ev_t1, &event_wait));
    CHECK(event_wait.received_event && ev_t1.keydowns == 8u &&
          ev_t1.focus_lost == 1u && ev_t1.user_events == 1u &&
          ev_t1.last_ts >= t_lo && ev_t1.last_ts <= t_hi &&
          ev_t1.last_ts < t_after_sleep &&
          !event_wait.window_damaged && !event_wait.quit_requested);

    ev = (SDL_Event){0};
    ev.type = SDL_DROPFILE;
    ev.drop.windowID = id1;
    ev.drop.file = SDL_strdup("drop.txt");
    CHECK(ev.drop.file != NULL);
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.received_event);

    ev = (SDL_Event){0};
    ev.type = SDL_DROPTEXT;
    ev.drop.windowID = id2;
    ev.drop.file = SDL_strdup("droptext");
    CHECK(ev.drop.file != NULL);
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_pump_events(w1, &quit) && !quit);

#if SDL_VERSION_ATLEAST(2, 0, 22)
    ev = (SDL_Event){0};
    ev.type = SDL_TEXTEDITING_EXT;
    ev.editExt.windowID = id2;
    ev.editExt.text = SDL_strdup("ime");
    CHECK(ev.editExt.text != NULL);
    CHECK(SDL_PushEvent(&ev) == 1);
    struct ev_tally tx1 = {0};
    CHECK(inq_window_wait_events(w1, 0, count_events_cb, &tx1, &event_wait));
    CHECK(event_wait.received_event && tx1.text_edits == 1u);
#endif

    if (SDL_GetTicks() < 25u) inq_sleep_ms(25u);
    uint64_t before_ns = inq_monotonic_ns();
    ev = (SDL_Event){0};
    ev.type = SDL_KEYDOWN;
    ev.common.timestamp = SDL_GetTicks() - 20u;
    uint64_t after_ns = inq_monotonic_ns();
    uint64_t ts1 = inq_platform_event_time_ns(&ev, after_ns);
    inq_sleep_ms(10u);
    uint64_t ts2 = inq_platform_event_time_ns(&ev, inq_monotonic_ns());
    uint64_t lo_ns = (before_ns > UINT64_C(60000000)) ? (before_ns - UINT64_C(60000000)) : 0u;
    CHECK(ts1 >= lo_ns && ts1 <= after_ns);
    CHECK(ts1 == ts2);
    uint64_t delta26_ms = UINT64_C(26) * UINT64_C(86400) * UINT64_C(1000);
    uint64_t before26_ns = inq_monotonic_ns();
    ev.common.timestamp = (Uint32)(SDL_GetTicks() + (Uint32)delta26_ms);
    uint64_t after26_ns = inq_monotonic_ns();
    uint64_t future_lo_ns = before26_ns + delta26_ms * UINT64_C(1000000) - UINT64_C(100000000);
    uint64_t future_now_ns = after26_ns + delta26_ms * UINT64_C(1000000) + UINT64_C(100000000);
    uint64_t ts26 = inq_platform_event_time_ns(&ev, future_now_ns);
    CHECK(ts26 >= future_lo_ns && ts26 <= future_now_ns);

    uint64_t before_wrap_ns = inq_monotonic_ns();
    Uint32 cur_ticks = SDL_GetTicks();
    uint64_t after_wrap_ns = inq_monotonic_ns();
    uint64_t to_zero_ms = UINT64_C(0x100000000) - (uint64_t)cur_ticks;
    uint64_t wrap_now_ns = after_wrap_ns + (to_zero_ms + 200u) * UINT64_C(1000000);
    ev.common.timestamp = 0u;
    uint64_t ts_zero = inq_platform_event_time_ns(&ev, wrap_now_ns);
    uint64_t zero_lo_ns = before_wrap_ns + to_zero_ms * UINT64_C(1000000) - UINT64_C(100000000);
    uint64_t zero_hi_ns = after_wrap_ns + to_zero_ms * UINT64_C(1000000) + UINT64_C(100000000);
    CHECK(ts_zero >= zero_lo_ns && ts_zero <= zero_hi_ns && ts_zero < wrap_now_ns);

    ev = (SDL_Event){0};
    ev.type = SDL_WINDOWEVENT;
    ev.window.event = SDL_WINDOWEVENT_EXPOSED;
    ev.window.windowID = id2;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.received_event && !event_wait.window_damaged);
    CHECK(inq_window_wait_events(w2, -1, NULL, NULL, &event_wait) &&
          event_wait.window_damaged);

    ev.window.windowID = id1;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_pump_events(w1, &quit) && !quit);
    CHECK(inq_window_wait_events(w1, -1, NULL, NULL, &event_wait) &&
          event_wait.window_damaged);

    ev.window.windowID = UINT32_MAX;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(NULL, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.received_event && !event_wait.window_damaged);

    SDL_Event pe = {0};
    pe.type = SDL_CONTROLLERBUTTONDOWN;
    pe.cbutton.which = 0x7fff0001;
    pe.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    CHECK(SDL_PushEvent(&pe) == 1);
    pe.type = SDL_CONTROLLERBUTTONUP;
    CHECK(SDL_PushEvent(&pe) == 1);
    pe = (SDL_Event){0};
    pe.type = SDL_CONTROLLERDEVICEREMOVED;
    pe.cdevice.which = 0x7fff0001;
    CHECK(SDL_PushEvent(&pe) == 1);
    struct ev_tally p1 = {0};
    CHECK(inq_window_wait_events(w1, 0, count_events_cb, &p1, &event_wait));
    CHECK(event_wait.received_event && p1.pad_events == 3u);

    ev = (SDL_Event){0};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = id2;
    ev.key.keysym.sym = SDLK_b;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w2, 0, destroy_win_cb, &w2, &event_wait));
    CHECK(w2 == NULL && event_wait.quit_requested);

    ev = (SDL_Event){0};
    ev.type = SDL_WINDOWEVENT;
    ev.window.event = SDL_WINDOWEVENT_CLOSE;
    ev.window.windowID = id1;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    CHECK(event_wait.quit_requested);
    CHECK(inq_window_wait_events(w1, -1, NULL, NULL, &event_wait) &&
          event_wait.quit_requested);

    struct inq_window *w4 = inq_window_create("w4", 640u, 480u, false);
    CHECK(w4 != NULL);
    uint32_t id4 = inq_window_id(w4);
    bool shut_cb_ran = false;
    ev = (SDL_Event){0};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = id4;
    ev.key.keysym.sym = SDLK_q;
    CHECK(SDL_PushEvent(&ev) == 1);
    CHECK(inq_window_wait_events(w4, 0, shutdown_platform_cb, &shut_cb_ran, &event_wait));
    CHECK(shut_cb_ran && event_wait.quit_requested);
    CHECK(inq_window_id(w4) == 0u && inq_window_native_handle(w4) == NULL);
    CHECK(!inq_window_wait_events(w4, 0, NULL, NULL, &event_wait));
    inq_window_destroy(w4);

    inq_platform_shutdown();
    /* inq_platform_shutdown() tears down SDL handles without freeing caller-owned struct inq_window handles. */
    CHECK(inq_window_id(w1) == 0u && inq_window_native_handle(w1) == NULL);
    CHECK(!inq_window_pump_events(w1, &quit));
    CHECK(!inq_window_wait_events(w1, 0, NULL, NULL, &event_wait));
    inq_window_destroy(w1);
    inq_window_destroy(w2);

    CHECK(inq_platform_init(false));
    ev = (SDL_Event){0};
    ev.type = SDL_USEREVENT;
    ev.user.code = 77;
    CHECK(SDL_PushEvent(&ev) == 1);
    struct reinit_ctx rctx = {0};
    CHECK(inq_window_wait_events(NULL, 0, reinit_platform_cb, &rctx, &event_wait));
    CHECK(rctx.ran && rctx.reinit_ok && rctx.pushed_next && event_wait.quit_requested);
    struct ev_tally post_reinit = {0};
    CHECK(inq_window_wait_events(NULL, 0, count_events_cb, &post_reinit, &event_wait));
    CHECK(event_wait.received_event && !event_wait.quit_requested && post_reinit.user_events == 1u);
    inq_platform_shutdown();
    return 0;
}
