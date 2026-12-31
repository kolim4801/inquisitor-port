#define _XOPEN_SOURCE 700

#ifdef _WIN32
#include <stdio.h>
int main(void)
{
    puts("setup GUI integration test skipped on Windows");
    return 77;
}
#else
#include "core/core.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static char sandbox[4096];

static int remove_entry(const char *path, const struct stat *st, int type,
                        struct FTW *info)
{
    (void)st; (void)type; (void)info;
    return remove(path);
}

static void cleanup(void)
{
    if (sandbox[0]) (void)nftw(sandbox, remove_entry, 32, FTW_DEPTH | FTW_PHYS);
}

static int path_join(char *out, size_t cap, const char *base, const char *name)
{
    int n = snprintf(out, cap, "%s/%s", base, name);
    return n >= 0 && (size_t)n < cap;
}

static int run(char *const args[], const char *output)
{
    pid_t pid = fork();
    int status;
    if (pid < 0) return 0;
    if (pid == 0) {
        if (output) {
            int fd = open(output, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0) _exit(127);
            close(fd);
        }
        execv(args[0], args);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 0;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int nonempty(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "setup GUI test failed at line %d: %s\n", __LINE__, #expr); \
    return 1; \
} } while (0)

int main(int argc, char **argv)
{
    const char *tmp = getenv("TMPDIR");
    const char *dirs[] = { "GOG Games", "GOG Games/Inquisitor", "GOG Games/Inquisitor/GameData" };
    const char *files[] = { "01_data.dat", "01_levels.dat", "01_img_ui.dat", "03_cz.dat" };
    char path[4096], data[4096], prefix[4096], output[4096], buf[512], err[256];
    struct inq_settings cfg;
    size_t i;
    FILE *f;
    int n;
    CHECK(argc == 2);
    if (!tmp || !*tmp) tmp = "/srv/storage/tmp";
    n = snprintf(sandbox, sizeof sandbox, "%s/inq-setup-test-XXXXXX", tmp);
    CHECK(n >= 0 && (size_t)n < sizeof sandbox);
    if (!mkdtemp(sandbox)) { sandbox[0] = '\0'; CHECK(0); }
    CHECK(atexit(cleanup) == 0);
    CHECK(setenv("HOME", sandbox, 1) == 0);
    CHECK(setenv("SDL_VIDEODRIVER", "dummy", 1) == 0);
    CHECK(path_join(output, sizeof output, sandbox, "version.txt"));
    {
        char *args[] = { argv[1], "--version", NULL };
        CHECK(run(args, output));
    }
    f = fopen(output, "r");
    CHECK(f != NULL);
    n = (int)fread(buf, 1, sizeof buf - 1, f);
    CHECK(!ferror(f));
    CHECK(fclose(f) == 0);
    buf[n] = '\0';
    CHECK(strstr(buf, INQ_SETUP_VERSION) != NULL);
    {
        char *args[] = { argv[1], "--help", NULL };
        CHECK(run(args, NULL));
    }
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        CHECK(path_join(path, sizeof path, sandbox, dirs[i]));
        CHECK(mkdir(path, 0700) == 0);
    }
    CHECK(path_join(data, sizeof data, sandbox, dirs[2]));
    for (i = 0; i < sizeof files / sizeof files[0]; ++i) {
        CHECK(path_join(path, sizeof path, data, files[i]));
        f = fopen(path, "w");
        CHECK(f != NULL);
        CHECK(fclose(f) == 0);
    }
    CHECK(path_join(prefix, sizeof prefix, sandbox, "prefix"));
    {
        char *args[] = { argv[1], "--auto-install", "--prefix", prefix, "--no-shortcuts", NULL };
        CHECK(run(args, NULL));
    }
    CHECK(path_join(path, sizeof path, prefix, "settings.ini"));
    CHECK(inq_settings_load_file(path, &cfg, err, sizeof err));
    CHECK(cfg.lang == INQ_LANG_CZ && cfg.display_filter == INQ_FILTER_HD &&
          cfg.borders == INQ_BORDERS_ART && cfg.fullscreen && cfg.enhanced_gfx);
    CHECK(path_join(path, sizeof path, prefix, ".gogsetup-launcher.ini"));
    CHECK(access(path, F_OK) == 0);
    for (i = 0; i < 3; ++i) {
        char step[2] = { (char)('0' + i), '\0' };
        char name[16];
        char *args[] = { argv[1], "--step", step, "--screenshot", path,
                         "--exit-after-ms", "150", NULL };
        n = snprintf(name, sizeof name, "step%zu.bmp", i);
        CHECK(n >= 0 && (size_t)n < sizeof name);
        CHECK(path_join(path, sizeof path, sandbox, name));
        CHECK(run(args, NULL));
        CHECK(nonempty(path));
    }
    return 0;
}
#endif
