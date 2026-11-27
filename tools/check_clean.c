/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <time.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdint.h>

#define INQ_MAX_FILE (1048576u)
#define INQ_MAX_LIST (16u * 1024u * 1024u)
#define INQ_GIT_TIMEOUT_MS 5000

static int g_status = 0;
static size_t g_scanned = 0;
static regex_t g_dec_re, g_asm_re;
static char *g_git_bin = NULL;

static int has_embedded_credential(const char *s, size_t n);

static void failf(const char *fmt, ...)
{
    char stack_buf[512];
    char *msg = stack_buf;
    char *heap_buf = NULL;
    va_list args;
    va_list copy;
    va_start(args, fmt);
    va_copy(copy, args);
    int needed = vsnprintf(stack_buf, sizeof stack_buf, fmt, copy);
    va_end(copy);
    if (needed >= 0 && (size_t)needed >= sizeof stack_buf) {
        size_t capacity = (size_t)needed + 1;
        heap_buf = malloc(capacity);
        if (heap_buf && vsnprintf(heap_buf, capacity, fmt, args) == needed)
            msg = heap_buf;
        else
            needed = -1;
    }
    va_end(args);
    if (needed < 0) {
        fputs("check-clean: (diagnostic formatting failed)\n", stderr);
    } else if (has_embedded_credential(msg, (size_t)needed)) {
        fputs("check-clean: [REDACTED]\n", stderr);
    } else {
        fputs("check-clean: ", stderr);
        for (size_t i = 0; i < (size_t)needed; ++i) {
            unsigned char c = (unsigned char)msg[i];
            if (c >= 0x20 && c <= 0x7e)
                fputc(c, stderr);
            else
                fprintf(stderr, "\\x%02x", (unsigned int)c);
        }
        fputc('\n', stderr);
    }
    free(heap_buf);
    g_status = 1;
}

static unsigned char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int ieq(const char *a, const char *b)
{
    while (*a && ascii_lower(*a) == ascii_lower(*b)) {
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static int ends_with_ci(const char *text, const char *suffix)
{
    size_t len = strlen(text), suffix_len = strlen(suffix);
    return len >= suffix_len && ieq(text + len - suffix_len, suffix);
}

static int path_is_within(const char *path, const char *base)
{
    if (!path || !base || !*base || strcmp(base, "/") == 0)
        return 0;
    size_t blen = strlen(base);
    return strncmp(path, base, blen) == 0 &&
           (path[blen] == '\0' || path[blen] == '/');
}

static int try_git_candidate(const char *cand, const char *req_real,
                             const char *repo_bound)
{
    char resolved[PATH_MAX];
    struct stat st;
    if (!realpath(cand, resolved))
        return 0;
    if (path_is_within(resolved, req_real) ||
        path_is_within(resolved, repo_bound))
        return 0;
    if (stat(resolved, &st) != 0 || !S_ISREG(st.st_mode) ||
        (st.st_mode & S_IWOTH) != 0 || access(resolved, X_OK) != 0)
        return 0;
    g_git_bin = strdup(resolved);
    return g_git_bin != NULL;
}

static int resolve_git_bin(const char *req_real, const char *repo_bound)
{
    static const char *const std[] = {
        "/usr/bin/git", "/bin/git", "/usr/local/bin/git"
    };
    for (size_t i = 0; i < sizeof std / sizeof std[0]; ++i) {
        if (try_git_candidate(std[i], req_real, repo_bound))
            return 1;
    }
    const char *seg = getenv("PATH");
    while (seg && *seg) {
        const char *end = strchr(seg, ':');
        size_t len = end ? (size_t)(end - seg) : strlen(seg);
        if (len && seg[0] == '/') {
            while (len > 1 && seg[len - 1] == '/') --len;
            char *cand = malloc(len + 5);
            if (!cand) return 0;
            memcpy(cand, seg, len);
            strcpy(cand + len, len == 1 ? "git" : "/git");
            int has_dot = (strstr(cand, "/../") != NULL ||
                           strstr(cand, "/./") != NULL);
            size_t clen = strlen(cand);
            if (clen >= 3 && strcmp(cand + clen - 3, "/..") == 0) has_dot = 1;
            if (clen >= 2 && strcmp(cand + clen - 2, "/.") == 0) has_dot = 1;
            if (!has_dot && len < PATH_MAX) {
                char seg_dir[PATH_MAX], dir_real[PATH_MAX];
                memcpy(seg_dir, seg, len);
                seg_dir[len] = '\0';
                if (realpath(seg_dir, dir_real) &&
                    !path_is_within(dir_real, req_real) &&
                    !path_is_within(dir_real, repo_bound) &&
                    try_git_candidate(cand, req_real, repo_bound)) {
                    free(cand);
                    return 1;
                }
            }
            free(cand);
        }
        seg = end ? end + 1 : NULL;
    }
    return 0;
}

static long long now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* Returns 0 on success, or -1 with no output on failure. */
static int run_git(const char *const argv[], size_t cap,
                   unsigned char **out, size_t *out_len)
{
    int fd[2], status = 0;
    if (!g_git_bin) return -1;
    size_t used = 0;
    unsigned char extra;
    ssize_t count = -1;
    *out = NULL;
    *out_len = 0;
    unsigned char *buf = malloc(cap ? cap : 1);
    if (!buf)
        return -1;
    if (pipe(fd) < 0) {
        free(buf);
        return -1;
    }
    pid_t child = fork();
    if (child == 0) {
        int devnull;
        setpgid(0, 0);
        close(fd[0]);
        if (fd[1] != STDOUT_FILENO) {
            if (dup2(fd[1], STDOUT_FILENO) < 0)
                _exit(126);
            close(fd[1]);
        }
        devnull = open("/dev/null", O_RDWR);
        if (devnull < 0)
            _exit(126);
        if (dup2(devnull, STDIN_FILENO) < 0 || dup2(devnull, STDERR_FILENO) < 0)
            _exit(126);
        if (devnull != STDIN_FILENO && devnull != STDERR_FILENO)
            close(devnull);
        execv(g_git_bin, (char *const *)argv);
        _exit(127);
    }
    close(fd[1]);
    if (child < 0) {
        close(fd[0]);
        free(buf);
        return -1;
    }
    if (fcntl(fd[0], F_SETFL, O_NONBLOCK) < 0) {
        close(fd[0]);
        kill(-child, SIGKILL);
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
        free(buf);
        return -1;
    }
    long long deadline = now_ms() + INQ_GIT_TIMEOUT_MS;
    int eof = 0, bad = 0;
    for (;;) {
        long long rem = deadline - now_ms();
        if (rem <= 0) { bad = 1; break; }
        struct pollfd pfd = { fd[0], POLLIN | POLLHUP | POLLERR, 0 };
        int prc = poll(&pfd, 1, (int)rem);
        if (prc < 0) {
            if (errno == EINTR) continue;
            bad = 1;
            break;
        }
        if (prc == 0) { bad = 1; break; }
        for (;;) {
            count = used < cap ? read(fd[0], buf + used, cap - used)
                               : read(fd[0], &extra, 1);
            if (count > 0) {
                if (used < cap) {
                    used += (size_t)count;
                } else {
                    bad = 1;
                    break;
                }
            } else if (count == 0) {
                eof = 1;
                break;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                bad = 1;
                break;
            }
        }
        if (eof || bad) break;
    }
    close(fd[0]);

    pid_t waited = 0;
    if (bad) {
        kill(-child, SIGKILL);
        kill(child, SIGKILL);
        do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    } else {
        for (;;) {
            waited = waitpid(child, &status, WNOHANG);
            if (waited > 0) break;
            if (waited < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (now_ms() >= deadline) {
                bad = 1;
                kill(-child, SIGKILL);
                kill(child, SIGKILL);
                do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
                break;
            }
            struct timespec sl = { 0, 5000000L };
            nanosleep(&sl, NULL);
        }
    }
    if (bad || !eof || waited <= 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(buf);
        return -1;
    }
    *out = buf;
    *out_len = used;
    return 0;
}

static void check_sensitive_path(const char *label, const char *path)
{
    static const char *const blocked[] = {
        "build", "dist", "Testing", "notes-private", ".v2c",
        ".video_agent", ".codex", ".aws", "CHECKLIST.md"
    };
    if (has_embedded_credential(path, strlen(path))) {
        failf("%s: credential-like filename: %s", label, path);
        return;
    }
    for (const char *segment = path;;) {
        const char *slash = strchr(segment, '/');
        size_t len = slash ? (size_t)(slash - segment) : strlen(segment);
        int sensitive = len >= 6 && strncmp(segment, "build-", 6) == 0;
        for (size_t i = 0; !sensitive && i < sizeof blocked / sizeof blocked[0]; ++i)
            sensitive = len == strlen(blocked[i]) && memcmp(segment, blocked[i], len) == 0;
        if (sensitive) {
            failf("%s: sensitive path: %s", label, path);
            return;
        }
        if (!slash)
            return;
        segment = slash + 1;
    }
}

static void check_extension(const char *label, const char *path)
{
    static const char *const blocked[] = {
        ".pem", ".key", ".p12", ".pfx", ".kdbx", ".py",
        ".cpp", ".cc", ".cp", ".cxx", ".c++", ".cppm", ".ccm", ".cxxm", ".c++m",
        ".ixx", ".mpp", ".mxx", ".hpp", ".hh", ".hxx", ".h++", ".ipp", ".tpp", ".txx",
        ".exe", ".dll", ".so", ".a", ".o", ".obj", ".bin", ".dylib", ".lib",
        ".zip", ".7z", ".rar", ".tar", ".gz", ".tgz", ".bz2", ".xz", ".zst", ".cab", ".iso",
        ".dat", ".wmv", ".avi", ".bik", ".smk", ".ogg", ".wav", ".mp3", ".flac",
        ".dds", ".tga", ".bmp", ".sav", ".pdf", ".png", ".jpg", ".jpeg", ".gif",
        ".webp", ".psd", ".ico", ".ttf", ".otf", ".woff", ".woff2"
    };
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    const char *ext = strrchr(base, '.');
    int rejected = ieq(base, "credentials") || ieq(base, ".env") ||
                   ieq(base, ".npmrc") || ieq(base, ".netrc") ||
                   ieq(base, ".pypirc") || ieq(base, "id_rsa") ||
                   ieq(base, "id_dsa") || ieq(base, "id_ecdsa") ||
                   ieq(base, "id_ed25519") ||
                   (ext && strcmp(ext, ".C") == 0) ||
                   (base[0] == '.' && ascii_lower(base[1]) == 'e' &&
                    ascii_lower(base[2]) == 'n' && ascii_lower(base[3]) == 'v' && base[4] == '.');
    for (const char *dot = strchr(base, '.'); !rejected && dot; dot = strchr(dot + 1, '.'))
        rejected = ascii_lower(dot[1]) == 's' && ascii_lower(dot[2]) == 'o' && dot[3] == '.';
    for (size_t i = 0; !rejected && i < sizeof blocked / sizeof blocked[0]; ++i)
        rejected = ends_with_ci(base, blocked[i]);
    if (rejected)
        failf("%s: prohibited file: %s", label, path);
}

static int is_ascii_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static int is_upper_digit(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static int is_alnum(unsigned char c)
{
    return is_upper_digit(c) || (c >= 'a' && c <= 'z');
}

static int is_word(unsigned char c)
{
    return is_alnum(c) || c == '_';
}

static int is_github_token_type(unsigned char c)
{
    return c == 'p' || c == 'o' || c == 'u' || c == 's' || c == 'r';
}

static int is_slack_token_type(unsigned char c)
{
    return c == 'b' || c == 'a' || c == 'p' || c == 'r' || c == 's';
}

static int is_b64url(unsigned char c)
{
    return is_alnum(c) || c == '-' || c == '_';
}

static int is_tok_char(unsigned char c)
{
    return is_b64url(c) || c == '.' || c == '~' || c == '+' || c == '/' || c == '=';
}

static int match_ci_lit(const char *s, size_t left, const char *lit, size_t llen)
{
    if (left < llen)
        return 0;
    for (size_t i = 0; i < llen; ++i)
        if (ascii_lower((unsigned char)s[i]) != (unsigned char)lit[i])
            return 0;
    return 1;
}

static int has_auth_jwt_or_url_cred(const char *s, size_t n, size_t i)
{
    size_t left = n - i;
    if (i && is_word((unsigned char)s[i - 1]))
        return 0;
    if (left >= 22 && s[i] == 'e' && s[i + 1] == 'y' && s[i + 2] == 'J') {
        size_t j = i + 3;
        while (j < n && (is_b64url((unsigned char)s[j]) || s[j] == '=')) ++j;
        if (j - (i + 3) >= 4 && n - j >= 15 && s[j] == '.' &&
            s[j + 1] == 'e' && s[j + 2] == 'y' && s[j + 3] == 'J') {
            size_t s2 = j + 4;
            j = s2;
            while (j < n && (is_b64url((unsigned char)s[j]) || s[j] == '=')) ++j;
            if (j - s2 >= 4 && j < n && s[j] == '.') {
                size_t s3 = j + 1;
                j = s3;
                while (j < n && (is_b64url((unsigned char)s[j]) || s[j] == '=')) ++j;
                if (j - s3 >= 6 && (j == n || !is_word((unsigned char)s[j])))
                    return 1;
            }
        }
    }
    if (match_ci_lit(s + i, left, "authorization", 13)) {
        size_t k = i + 13;
        if (k < n && (s[k] == '"' || s[k] == '\'')) ++k;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) ++k;
        if (k < n && (s[k] == ':' || s[k] == '=')) {
            ++k;
            while (k < n && is_ascii_space((unsigned char)s[k])) ++k;
            if (k < n && (s[k] == '"' || s[k] == '\'')) ++k;
            static const struct { const char *name; unsigned char len, ml, ma; } auths[] = {
                {"aws4-hmac-sha256", 16, 1, 1},
                {"api-key", 7, 1, 1}, {"apikey", 6, 1, 1},
                {"bearer", 6, 1, 1}, {"basic", 5, 1, 1}, {"token", 5, 1, 1},
            };
            for (size_t a = 0; a < sizeof auths / sizeof auths[0]; ++a) {
                size_t sl = auths[a].len;
                if (match_ci_lit(s + k, n - k, auths[a].name, sl) &&
                    k + sl < n && (s[k + sl] == ' ' || s[k + sl] == '\t')) {
                    size_t t = k + sl;
                    while (t < n && (s[t] == ' ' || s[t] == '\t')) ++t;
                    if (t < n && (s[t] == '"' || s[t] == '\'')) ++t;
                    size_t start = t, al = 0;
                    for (; t < n && is_tok_char((unsigned char)s[t]); ++t)
                        if (is_alnum((unsigned char)s[t])) ++al;
                    if (t - start >= auths[a].ml && al >= auths[a].ma) return 1;
                    break;
                }
            }
        }
    } else if (match_ci_lit(s + i, left, "bearer", 6) &&
               left > 7 && (s[i + 6] == ' ' || s[i + 6] == '\t')) {
        size_t t = i + 6;
        while (t < n && (s[t] == ' ' || s[t] == '\t')) ++t;
        if (t < n && (s[t] == '"' || s[t] == '\'')) ++t;
        size_t start = t, al = 0;
        for (; t < n && is_tok_char((unsigned char)s[t]); ++t)
            if (is_alnum((unsigned char)s[t])) ++al;
        if (t - start >= 16 && al >= 12) return 1;
    }
    static const char *const schemes[] = {
        "http://", "https://", "ftp://", "ftps://", "git://", "ssh://", "sftp://",
        "postgres://", "postgresql://", "mysql://", "redis://", "rediss://",
        "mongodb://", "mongodb+srv://", "amqp://", "amqps://",
        "ldap://", "ldaps://", "smtp://", "smtps://"
    };
    for (size_t u = 0; u < sizeof schemes / sizeof schemes[0]; ++u) {
        size_t sl = strlen(schemes[u]);
        if (!match_ci_lit(s + i, left, schemes[u], sl)) continue;
        size_t k = i + sl, u0 = k;
        while (k < n && !is_ascii_space((unsigned char)s[k]) &&
               s[k] != '/' && s[k] != '@' && s[k] != ':' &&
               s[k] != '?' && s[k] != '#' && s[k] != '"' && s[k] != '\'') ++k;
        if (k < n && s[k] == ':') {
            size_t p0 = ++k;
            while (k < n && !is_ascii_space((unsigned char)s[k]) &&
                   s[k] != '/' && s[k] != '@' && s[k] != '?' &&
                   s[k] != '#' && s[k] != '"' && s[k] != '\'') ++k;
            if (k - p0 >= 1 && k < n && s[k] == '@') return 1;
        } else if (k < n && s[k] == '@' &&
                   strcmp(schemes[u], "ssh://") != 0 &&
                   strcmp(schemes[u], "sftp://") != 0 &&
                   strcmp(schemes[u], "git://") != 0) {
            size_t ulen = k - u0;
            if (ulen >= 20u) {
                size_t digits = 0, upper = 0, lower = 0, hex = 0;
                int has_dot = 0;
                for (size_t j = u0; j < k; ++j) {
                    unsigned char c = (unsigned char)s[j];
                    if (c >= '0' && c <= '9') { ++digits; ++hex; }
                    else if (c >= 'A' && c <= 'Z') { ++upper; if (c <= 'F') ++hex; }
                    else if (c >= 'a' && c <= 'z') { ++lower; if (c <= 'f') ++hex; }
                    else if (c == '.') has_dot = 1;
                }
                if (!has_dot && digits > 0 && (upper + lower) > 0 &&
                    (hex == ulen || (upper > 0 && lower > 0) || digits >= 4u))
                    return 1;
            }
        }
    }
    return 0;
}

static int is_lower_hex(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

static int has_prefixed_token(const char *s, size_t n, size_t i)
{
    static const struct {
        const char *pfx;
        unsigned char min_len, min_alnum, dash, under, dot, hex_only, need_dot;
    } specs[] = {
        {"npm_", 24, 20, 0, 1, 0, 0, 0}, {"pypi-", 24, 20, 1, 1, 0, 0, 0},
        {"hf_", 20, 20, 0, 0, 0, 0, 0}, {"glpat-", 20, 16, 1, 1, 0, 0, 0},
        {"glptt-", 20, 16, 1, 1, 0, 0, 0}, {"glrt-", 20, 16, 1, 1, 0, 0, 0},
        {"shpat_", 24, 24, 0, 0, 0, 0, 0}, {"shpca_", 24, 24, 0, 0, 0, 0, 0},
        {"shppa_", 24, 24, 0, 0, 0, 0, 0}, {"shpss_", 24, 24, 0, 0, 0, 0, 0},
        {"dop_v1_", 32, 32, 0, 0, 0, 0, 0}, {"doo_v1_", 32, 32, 0, 0, 0, 0, 0},
        {"dor_v1_", 32, 32, 0, 0, 0, 0, 0}, {"hvs.", 20, 16, 1, 1, 1, 0, 0},
        {"hvb.", 20, 16, 1, 1, 1, 0, 0}, {"AGE-SECRET-KEY-1", 30, 30, 0, 0, 0, 0, 0},
        {"dapi", 32, 32, 0, 0, 0, 1, 0}, {"SG.", 33, 30, 1, 1, 1, 0, 1},
    };
    size_t left = n - i;
    for (size_t k = 0; k < sizeof specs / sizeof specs[0]; ++k) {
        size_t plen = strlen(specs[k].pfx);
        if (left < plen || memcmp(s + i, specs[k].pfx, plen) != 0)
            continue;
        size_t start = i + plen, j = start, al = 0, fdot = 0;
        for (; j < n; ++j) {
            unsigned char c = (unsigned char)s[j];
            if (specs[k].hex_only ? is_lower_hex(c) : is_alnum(c)) ++al;
            else if ((specs[k].dash && c == '-') || (specs[k].under && c == '_')) {}
            else if (specs[k].dot && c == '.') { if (!fdot) fdot = j; }
            else break;
        }
        if (specs[k].hex_only && j < n && is_word((unsigned char)s[j])) continue;
        if (j - start < specs[k].min_len || al < specs[k].min_alnum) continue;
        if (specs[k].need_dot && (!fdot || fdot - start < 10 || j - fdot - 1 < 10)) continue;
        return 1;
    }
    return 0;
}

static int has_embedded_credential(const char *s, size_t n)
{
    static const char pem_begin[] = {'-','-','-','-','-','B','E','G','I','N',' '};
    static const char priv_key[] = {'P','R','I','V','A','T','E',' ','K','E','Y'};
    static const char pem_end[] = {'-','-','-','-','-'};
    static const char *const props[] = {
        "aws_" "secret_access_key", "aws-" "secret-access-key",
        "aws_" "secret_key", "aws-" "secret-key",
        "aws_" "session_token", "aws-" "session-token",
        "secret_" "access_key", "secret" "accesskey", "aws" "secretaccesskey",
        "api_" "key", "api-" "key", "api" "key",
        "api_" "token", "api-" "token",
        "access_" "token", "access-" "token",
        "auth_" "token", "auth-" "token",
        "refresh_" "token", "refresh-" "token",
        "client_" "secret", "client-" "secret",
        "private_" "key", "private-" "key",
        "secret_" "key", "secret-" "key",
        "secret_" "token", "secret-" "token",
        "bearer_" "token", "bearer-" "token",
        "oauth_" "token", "oauth-" "token",
        "id_" "token", "id-" "token",
        "session_" "token", "session-" "token",
        "signing_" "secret", "signing-" "secret",
        "webhook_" "secret", "webhook-" "secret",
        "x-amz-" "credential", "x-amz-" "signature",
        "x-amz-security-" "token", "aws" "accesskeyid",
        "x-goog-" "credential", "x-goog-" "signature",
        "pass" "word", "pas" "swd", "pass" "phrase", "to" "ken",
    };
    static const char github_pat[] = {'g','i','t','h','u','b','_','p','a','t','_'};
    static const char *const sk_qualifiers[] = {
        "proj-", "svcacct-", "admin-", "ant-", "live-", "test-"
    };
    for (size_t i = 0; i < n; ++i) {
        size_t left = n - i;
        size_t j;
        if (left >= sizeof pem_begin &&
            memcmp(s + i, pem_begin, sizeof pem_begin) == 0) {
            size_t start = i + sizeof pem_begin;
            size_t k = start;
            while (k < n && (is_upper_digit((unsigned char)s[k]) || s[k] == ' ')) ++k;
            if (n - k >= sizeof pem_end && memcmp(s + k, pem_end, sizeof pem_end) == 0) {
                for (j = start; k - j >= sizeof priv_key; ++j) {
                    if (memcmp(s + j, priv_key, sizeof priv_key) == 0) return 1;
                }
            }
        }
        for (size_t p = 0; p < sizeof props / sizeof props[0]; ++p) {
            size_t klen = strlen(props[p]);
            if (left < klen || (left > klen && is_word((unsigned char)s[i + klen])))
                continue;
            if (i && is_alnum((unsigned char)s[i - 1]))
                continue;
            if (match_ci_lit(s + i, left, props[p], klen)) {
                size_t k = i + klen;
                if (k < n && (s[k] == '"' || s[k] == '\'')) ++k;
                while (k < n && is_ascii_space((unsigned char)s[k])) ++k;
                if (k < n && (s[k] == '=' || s[k] == ':')) {
                    ++k;
                    while (k < n && is_ascii_space((unsigned char)s[k])) ++k;
                    if (k < n && (s[k] == '|' || s[k] == '>')) {
                        ++k;
                        if (k < n && (s[k] == '-' || s[k] == '+')) ++k;
                        while (k < n && is_ascii_space((unsigned char)s[k])) ++k;
                    }
                    char q = 0;
                    if (k < n && (s[k] == '"' || s[k] == '\'')) q = s[k++];
                    size_t v = k;
                    int has_graph = 0;
                    for (; v < n; ++v) {
                        unsigned char ch = (unsigned char)s[v];
                        if (q) {
                            if (ch == (unsigned char)q || ch == 0x7f || (ch < 0x20 && ch != '\t')) break;
                            if (ch == '\\' && v + 1 < n) {
                                unsigned char nx = (unsigned char)s[v + 1];
                                if (nx > 0x20 && nx != 0x7f) has_graph = 1;
                                ++v;
                                continue;
                            }
                        } else {
                            if (ch <= 0x20 || ch == 0x7f || ch == ',' || ch == ';' ||
                                ch == ')' || ch == ']' || ch == '}' || ch == '`') break;
                        }
                        if (ch > 0x20 && ch != 0x7f) has_graph = 1;
                    }
                    if (v > k && has_graph) {
                        size_t vlen = v - k;
                        int is_env = 0;
                        if (s[k] == '$' && vlen >= 2 &&
                            (q == 0 || (q == '"' && v < n && s[v] == '"'))) {
                            size_t es = k + 1;
                            int braced = (s[es] == '{');
                            if (braced) ++es;
                            size_t eend = (q == '"' && braced) ? (v - 1) : v;
                            int tail_ok = !braced ||
                                (q == '"' ? (vlen >= 4 && s[v - 1] == '}')
                                          : (v < n && s[v] == '}' &&
                                             (v + 1 == n || is_ascii_space((unsigned char)s[v + 1]) ||
                                              s[v + 1] == ',' || s[v + 1] == ';' || s[v + 1] == '#')));
                            if (tail_ok && es < eend) {
                                unsigned char e0 = (unsigned char)s[es];
                                if ((e0 >= 'A' && e0 <= 'Z') || e0 == '_') {
                                    is_env = 1;
                                    for (size_t ei = es + 1; ei < eend; ++ei) {
                                        unsigned char ec = (unsigned char)s[ei];
                                        if (!((ec >= 'A' && ec <= 'Z') ||
                                              (ec >= '0' && ec <= '9') || ec == '_')) {
                                            is_env = 0;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                        if (q != 0) {
                            if (!is_env) return 1;
                        } else {
                            static const char *const inert[] = {
                                "null", "none", "nil", "false", "true", "0", "1"
                            };
                            int safe = is_env;
                            for (size_t x = 0; !safe && x < sizeof inert / sizeof inert[0]; ++x)
                                safe = (vlen == strlen(inert[x])) &&
                                       match_ci_lit(s + k, vlen, inert[x], vlen);
                            size_t after = (is_env && v < n && s[v] == '}') ? (v + 1) : v;
                            if (safe && after < n && (s[after] == ' ' || s[after] == '\t')) {
                                size_t t = after + 1;
                                while (t < n && (s[t] == ' ' || s[t] == '\t')) ++t;
                                if (t < n && s[t] != '\r' && s[t] != '\n' && s[t] != '#' &&
                                    s[t] != ',' && s[t] != '}' && s[t] != ']' && s[t] != ';' &&
                                    !(s[t] == '/' && t + 1 < n &&
                                      (s[t + 1] == '/' || s[t + 1] == '*')))
                                    safe = 0;
                            }
                            if (!safe) return 1;
                        }
                    }
                }
            }
        }
        if (i && is_word((unsigned char)s[i - 1])) continue;
        if (has_auth_jwt_or_url_cred(s, n, i) || has_prefixed_token(s, n, i)) return 1;
        if (left >= 20 && s[i] == 'A' &&
            (s[i + 1] == 'K' || s[i + 1] == 'S' || s[i + 1] == 'B' || s[i + 1] == 'C') &&
            s[i + 2] == 'I' && s[i + 3] == 'A') {
            for (j = i + 4; j < i + 20 && is_upper_digit((unsigned char)s[j]); ++j) {}
            if (j == i + 20 && (j == n || !is_word((unsigned char)s[j]))) return 1;
        }
        size_t github_prefix = 0;
        if (left >= 4 && s[i] == 'g' && s[i + 1] == 'h' &&
            is_github_token_type((unsigned char)s[i + 2]) && s[i + 3] == '_') {
            github_prefix = 4;
        } else if (left >= sizeof github_pat &&
                   memcmp(s + i, github_pat, sizeof github_pat) == 0) {
            github_prefix = sizeof github_pat;
        }
        if (github_prefix) {
            size_t start = i + github_prefix;
            for (j = start; j < n && is_word((unsigned char)s[j]); ++j) {}
            if (j - start >= 16) return 1;
        }
        if (left >= 8 && (s[i] == 's' || s[i] == 'r') &&
            s[i + 1] == 'k' && s[i + 2] == '_' && s[i + 7] == '_' &&
            (memcmp(s + i + 3, "live", 4) == 0 || memcmp(s + i + 3, "test", 4) == 0)) {
            size_t start = i + 8;
            for (j = start; j < n && is_alnum((unsigned char)s[j]); ++j) {}
            if (j - start >= 16) return 1;
        }
        size_t minimum_alnum;
        size_t minimum_length = 0;
        int allow_underscore = 1;
        if (left >= 4 && s[i] == 'A' && s[i + 1] == 'I' && s[i + 2] == 'z' && s[i + 3] == 'a') {
            j = i + 4;
            minimum_length = 30;
            minimum_alnum = 28;
        } else if (left >= 3 &&
                   s[i] == 's' && s[i + 1] == 'k' && s[i + 2] == '-') {
            j = i + 3;
            for (size_t q = 0; q < sizeof sk_qualifiers / sizeof *sk_qualifiers; ++q) {
                size_t length = strlen(sk_qualifiers[q]);
                if (n - j >= length && memcmp(s + j, sk_qualifiers[q], length) == 0) {
                    j += length;
                    break;
                }
            }
            minimum_alnum = 16;
        } else if (left >= 5 &&
                   ((s[i] == 'x' && s[i + 1] == 'o' && s[i + 2] == 'x' &&
                     is_slack_token_type((unsigned char)s[i + 3]) && s[i + 4] == '-') ||
                    (s[i] == 'x' && s[i + 1] == 'a' && s[i + 2] == 'p' &&
                     s[i + 3] == 'p' && s[i + 4] == '-'))) {
            j = i + 5;
            minimum_alnum = 10;
            allow_underscore = 0;
        } else {
            continue;
        }
        size_t start = j;
        size_t alnum = 0;
        for (; j < n; ++j) {
            if (is_alnum((unsigned char)s[j])) {
                ++alnum;
            } else if (s[j] != '-' && !(allow_underscore && s[j] == '_')) {
                break;
            }
        }
        if (j - start >= minimum_length && alnum >= minimum_alnum) return 1;
    }
    return 0;
}

static int has_python_shebang(const char *s, size_t n)
{
    if (n < 2 || s[0] != '#' || s[1] != '!') return 0;
    const char *newline = memchr(s, '\n', n);
    if (newline) n = (size_t)(newline - s);
    if (s[n - 1] == '\r') --n;
    for (size_t i = 2; n - i >= 7; ++i) {
        if ((s[i] != '/' && s[i] != ' ' && s[i] != '\t') ||
            memcmp(s + i + 1, "python", 6) != 0) continue;
        size_t j = i + 7;
        while (j < n && ((s[j] >= '0' && s[j] <= '9') || s[j] == '.')) ++j;
        if (j == n || s[j] == ' ' || s[j] == '\t') return 1;
    }
    return 0;
}

static void inspect_buffer(const char *label, const char *path,
                           const unsigned char *buf, size_t len)
{
    static const struct { size_t len; unsigned char bytes[8]; } magic[] = {
        {4, {0x7f, 0x45, 0x4c, 0x46}},
        {8, {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a}},
        {3, {0xff, 0xd8, 0xff}},
        {4, {0x50, 0x4b, 0x03, 0x04}},
        {4, {0x50, 0x4b, 0x05, 0x06}},
        {4, {0x50, 0x4b, 0x07, 0x08}},
        {2, {0x1f, 0x8b}},
        {6, {0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c}},
        {6, {0xfd, 0x37, 0x7a, 0x58, 0x5a, 0x00}},
        {6, {0x52, 0x61, 0x72, 0x21, 0x1a, 0x07}},
        {5, {0x4f, 0x67, 0x67, 0x53, 0x00}},
        {4, {0x30, 0x26, 0xb2, 0x75}},
    };
    ++g_scanned;
    if (len > INQ_MAX_FILE) {
        failf("%s: oversized (> 1 MiB): %s", label, path);
        return;
    }
    for (size_t i = 0; i < sizeof magic / sizeof magic[0]; ++i) {
        if (len >= magic[i].len && memcmp(buf, magic[i].bytes, magic[i].len) == 0) {
            failf("%s: forbidden file signature: %s", label, path);
            return;
        }
    }
    if ((len >= 8 && memcmp(buf, "%PDF-", 5) == 0 &&
         (buf[5] == '1' || buf[5] == '2') && buf[6] == '.' &&
         buf[7] >= '0' && buf[7] <= '9') ||
        (len >= 10 && buf[0] == 'B' && buf[1] == 'Z' &&
         buf[2] == 'h' && buf[3] >= '1' && buf[3] <= '9' &&
         (memcmp(buf + 4, "\x31\x41\x59\x26\x53\x59", 6) == 0 ||
          memcmp(buf + 4, "\x17\x72\x45\x38\x50\x90", 6) == 0))) {
        failf("%s: forbidden file signature: %s", label, path);
        return;
    }
    int has_binary = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = buf[i];
        if (c == 0 || (c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0x7f) {
            has_binary = 1;
            break;
        }
    }
    if (has_binary) {
        if ((len >= 2 && buf[0] == 0x4d && buf[1] == 0x5a) ||
            (len >= 4 && memcmp(buf, "DRPK", 4) == 0) ||
            (len >= 4 && memcmp(buf, "RIFF", 4) == 0))
            failf("%s: forbidden file signature: %s", label, path);
        else
            failf("%s: binary or disallowed control bytes: %s", label, path);
        return;
    }
    char *txt = malloc(len + 1);
    if (!txt) {
        failf("%s: allocation failed: %s", label, path);
        return;
    }
    if (len) memcpy(txt, buf, len);
    txt[len] = '\0';
    if (has_python_shebang(txt, len)) failf("%s: Python shebang forbidden: %s", label, path);
    if (has_embedded_credential(txt, len)) failf("%s: embedded secret: %s", label, path);
    int dec_rc = regexec(&g_dec_re, txt, 0, NULL, 0);
    int asm_rc = regexec(&g_asm_re, txt, 0, NULL, 0);
    if (dec_rc == 0 || asm_rc == 0)
        failf("%s: decompiler-derived identifier or disassembly: %s", label, path);
    else if (dec_rc != REG_NOMATCH || asm_rc != REG_NOMATCH)
        failf("%s: regex scan failed (%d/%d): %s", label, dec_rc, asm_rc, path);
    free(txt);
}

static void inspect_worktree(const char *relpath, int require_exists)
{
    int dirfd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) {
        failf("worktree: cannot open root: %s", strerror(errno));
        return;
    }
    const char *component = relpath;
    int fd;
    struct stat lst;
    for (;;) {
        const char *slash = strchr(component, '/');
        size_t size = slash ? (size_t)(slash - component) : strlen(component);
        if (size == 0 || (size == 1 && component[0] == '.') ||
            (size == 2 && memcmp(component, "..", 2) == 0)) {
            failf("worktree: invalid path component: %s", relpath);
            close(dirfd);
            return;
        }
        if (slash) {
            char *name = malloc(size + 1);
            if (!name) {
                failf("worktree: allocation failed: %s", relpath);
                close(dirfd);
                return;
            }
            memcpy(name, component, size);
            name[size] = '\0';
            struct stat dst;
            if (fstatat(dirfd, name, &dst, AT_SYMLINK_NOFOLLOW) < 0) {
                int error = errno;
                free(name);
                close(dirfd);
                if (require_exists || error != ENOENT)
                    failf("worktree: cannot stat parent directory: %s: %s", relpath, strerror(error));
                return;
            }
            if (S_ISLNK(dst.st_mode)) {
                close(dirfd);
                free(name);
                ++g_scanned;
                failf("worktree: symlink forbidden: %s", relpath);
                return;
            }
            if (!S_ISDIR(dst.st_mode)) {
                close(dirfd);
                free(name);
                failf("worktree: non-directory parent: %s", relpath);
                return;
            }
            fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            int error = errno;
            free(name);
            close(dirfd);
            if (fd < 0) {
                if (require_exists || error != ENOENT)
                    failf("worktree: cannot open parent directory: %s: %s", relpath, strerror(error));
                return;
            }
            struct stat dst2;
            if (fstat(fd, &dst2) < 0 || !S_ISDIR(dst2.st_mode) ||
                dst.st_dev != dst2.st_dev || dst.st_ino != dst2.st_ino) {
                close(fd);
                failf("worktree: directory changed during scan: %s", relpath);
                return;
            }
            dirfd = fd;
            component = slash + 1;
            continue;
        }
        if (fstatat(dirfd, component, &lst, AT_SYMLINK_NOFOLLOW) < 0) {
            int error = errno;
            close(dirfd);
            if (require_exists || error != ENOENT)
                failf("worktree: cannot stat file: %s: %s", relpath, strerror(error));
            return;
        }
        if (S_ISLNK(lst.st_mode)) {
            close(dirfd);
            ++g_scanned;
            failf("worktree: symlink forbidden: %s", relpath);
            return;
        }
        if (!S_ISREG(lst.st_mode)) {
            close(dirfd);
            ++g_scanned;
            failf("worktree: non-regular file: %s", relpath);
            return;
        }
        if (lst.st_size > (off_t)INQ_MAX_FILE) {
            close(dirfd);
            ++g_scanned;
            failf("worktree: oversized (> 1 MiB): %s", relpath);
            return;
        }
        fd = openat(dirfd, component, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        int error = errno;
        close(dirfd);
        if (fd < 0) {
            if (error == ELOOP) {
                ++g_scanned;
                failf("worktree: symlink forbidden: %s", relpath);
            } else if (require_exists || error != ENOENT) {
                failf("worktree: cannot open file: %s: %s", relpath, strerror(error));
            }
            return;
        }
        break;
    }

    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_dev != lst.st_dev || st.st_ino != lst.st_ino) {
        failf("worktree: file changed during scan: %s", relpath);
    } else if (st.st_size > (off_t)INQ_MAX_FILE) {
        ++g_scanned;
        failf("worktree: oversized (> 1 MiB): %s", relpath);
    } else {
        size_t capacity = INQ_MAX_FILE + 1, used = 0;
        unsigned char *buf = malloc(capacity);
        if (!buf) {
            failf("worktree: allocation failed: %s", relpath);
            close(fd);
            return;
        }
        ssize_t count = 0;
        while (used < capacity) {
            count = read(fd, buf + used, capacity - used);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            used += (size_t)count;
        }
        int error = errno;
        close(fd);
        if (count < 0) failf("worktree: cannot read file: %s: %s", relpath, strerror(error));
        else inspect_buffer("worktree", relpath, buf, used);
        free(buf);
        return;
    }
    close(fd);
}

static int parse_u64(const char *s, size_t n, size_t *out)
{
    size_t value = 0;

    if (n != 0 && s[n - 1] == '\n')
        --n;
    if (n == 0)
        return 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        size_t digit = (size_t)(s[i] - '0');
        if (value > ((size_t)-1 - digit) / 10)
            return 0;
        value = value * 10 + digit;
    }
    *out = value;
    return 1;
}

struct oid_set {
    char **keys;
    size_t cap;
    size_t count;
};

static void oid_set_free(struct oid_set *set)
{
    if (!set) return;
    for (size_t i = 0; i < set->cap; ++i)
        free(set->keys[i]);
    free(set->keys);
    set->keys = NULL;
    set->cap = 0;
    set->count = 0;
}

static size_t oid_hash(const char *s)
{
    unsigned long long h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return (size_t)h;
}

static int oid_set_seen_or_add(struct oid_set *set, const char *oid)
{
    if (!set || !oid || !*oid) return 0;
    if (set->cap == 0 || (set->count + 1u) * 2u > set->cap) {
        if (set->cap > SIZE_MAX / 2u / sizeof(char *)) return 0;
        size_t new_cap = set->cap ? set->cap * 2u : 256u;
        char **nk = calloc(new_cap, sizeof(char *));
        if (!nk) return 0;
        for (size_t i = 0; i < set->cap; ++i) {
            if (!set->keys[i]) continue;
            size_t pos = oid_hash(set->keys[i]) & (new_cap - 1u);
            while (nk[pos]) pos = (pos + 1u) & (new_cap - 1u);
            nk[pos] = set->keys[i];
        }
        free(set->keys);
        set->keys = nk;
        set->cap = new_cap;
    }
    size_t pos = oid_hash(oid) & (set->cap - 1u);
    while (set->keys[pos]) {
        if (strcmp(set->keys[pos], oid) == 0) return 1;
        pos = (pos + 1u) & (set->cap - 1u);
    }
    size_t n = strlen(oid) + 1u;
    char *dup = malloc(n);
    if (!dup) return 0;
    memcpy(dup, oid, n);
    set->keys[pos] = dup;
    ++set->count;
    return 0;
}

static void scan_git_entry_cached(const char *label, const char *mode,
                                  const char *oid, const char *path,
                                  struct oid_set *seen)
{
    check_sensitive_path(label, path);
    check_extension(label, path);
    if (strcmp(mode, "160000") == 0) {
        failf("%s: gitlink/submodule forbidden: %s", label, path);
    } else if (strcmp(mode, "120000") == 0) {
        ++g_scanned;
        failf("%s: symlink forbidden: %s", label, path);
    } else {
        if (seen && oid_set_seen_or_add(seen, oid))
            return;
        const char *size_args[] = {
            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
            "cat-file", "-s", oid, NULL
        };
        unsigned char *size_buf = NULL;
        size_t size_len = 0;
        size_t sz;

        if (run_git(size_args, 64, &size_buf, &size_len) != 0 || !size_buf) {
            failf("%s: cannot query blob size: %s", label, path);
        } else if (!parse_u64((const char *)size_buf, size_len, &sz)) {
            failf("%s: invalid blob size: %s", label, path);
        } else if (sz > INQ_MAX_FILE) {
            ++g_scanned;
            failf("%s: oversized (> 1 MiB): %s", label, path);
        } else {
            const char *blob_args[] = {
                "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
                "cat-file", "blob", oid, NULL
            };
            unsigned char *blob = NULL;
            size_t blob_len = 0;

            if (run_git(blob_args, INQ_MAX_FILE + 1, &blob, &blob_len) != 0 || !blob)
                failf("%s: cannot read blob: %s", label, path);
            else
                inspect_buffer(label, path, blob, blob_len);
            free(blob);
        }
        free(size_buf);
    }
}

static void scan_git_entry(const char *label, const char *mode,
                           const char *oid, const char *path)
{
    scan_git_entry_cached(label, mode, oid, path, NULL);
}

static void scan_index(void)
{
    const char *args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "ls-files", "-z", "--cached", "--stage", NULL
    };
    unsigned char *list = NULL;
    size_t len = 0;

    if (run_git(args, INQ_MAX_LIST, &list, &len) != 0 || !list) {
        failf("index: git ls-files failed");
        free(list);
        return;
    }

    char *entry = (char *)list;
    char *end = entry + len;
    while (entry < end) {
        char *nul = memchr(entry, '\0', (size_t)(end - entry));
        if (!nul) {
            failf("index: unterminated ls-files entry");
            break;
        }
        char *tab = memchr(entry, '\t', (size_t)(nul - entry));
        char *mode_end = tab ? memchr(entry, ' ', (size_t)(tab - entry)) : NULL;
        char *oid_end = mode_end
            ? memchr(mode_end + 1, ' ', (size_t)(tab - mode_end - 1))
            : NULL;
        if (!oid_end || mode_end == entry || oid_end == mode_end + 1 ||
            tab - oid_end != 2 || oid_end[1] < '0' || oid_end[1] > '3' ||
            tab + 1 == nul) {
            failf("index: malformed ls-files entry");
            entry = nul + 1;
            continue;
        }
        *mode_end = '\0';
        *oid_end = '\0';
        const char *mode = entry;
        const char *oid = mode_end + 1;
        const char *path = tab + 1;

        scan_git_entry("index", mode, oid, path);
        inspect_worktree(path, 0);
        entry = nul + 1;
    }
    free(list);
}

static int is_valid_oid(const char *s, size_t len);

static void scan_tree_commit(const char *label, const char *rev,
                             struct oid_set *seen_blobs,
                             struct oid_set *seen_trees)
{
    const char *ls_tree[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "ls-tree", "-r", "-t", "-z", rev, "--", NULL
    };
    unsigned char *list = NULL;
    size_t len = 0;
    if (run_git(ls_tree, INQ_MAX_LIST, &list, &len) != 0 || !list) {
        failf("%s: git ls-tree %s failed", label, rev);
        free(list);
        return;
    }
    char *entry = (char *)list, *end = entry + len;
    while (entry < end) {
        char *nul = memchr(entry, '\0', (size_t)(end - entry));
        if (!nul) { failf("%s: unterminated ls-tree entry", label); break; }
        char *tab = memchr(entry, '\t', (size_t)(nul - entry));
        char *sp1 = tab ? memchr(entry, ' ', (size_t)(tab - entry)) : NULL;
        char *sp2 = sp1 ? memchr(sp1 + 1, ' ', (size_t)(tab - sp1 - 1)) : NULL;
        if (!sp2 || sp1 == entry || sp2 == sp1 + 1 || sp2 + 1 == tab || tab + 1 == nul) {
            failf("%s: malformed ls-tree entry", label);
            entry = nul + 1;
            continue;
        }
        *sp1 = '\0'; *sp2 = '\0'; *tab = '\0';
        const char *mode = entry, *type = sp1 + 1, *oid = sp2 + 1, *path = tab + 1;
        if (strcmp(type, "tree") == 0) {
            check_sensitive_path(label, path);
            check_extension(label, path);
            if (seen_trees && is_valid_oid(oid, strlen(oid)))
                oid_set_seen_or_add(seen_trees, oid);
            entry = nul + 1;
            continue;
        }
        if (strcmp(type, "blob") != 0 && strcmp(type, "commit") != 0) {
            failf("%s: unexpected object type %s: %s", label, type, path);
            entry = nul + 1;
            continue;
        }
        scan_git_entry_cached(label, mode, oid, path, seen_blobs);
        entry = nul + 1;
    }
    free(list);
}

static int is_valid_oid(const char *s, size_t len)
{
    if (!s || (len != 40 && len != 64))
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F')))
            return 0;
    }
    return 1;
}

static void check_not_shallow_or_grafted(void)
{
    static const char *const shallow_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "rev-parse", "--is-shallow-repository", NULL
    };
    unsigned char *out = NULL;
    size_t len = 0;
    if (run_git(shallow_args, 64, &out, &len) != 0 || !out ||
        len != 6 || memcmp(out, "false\n", 6) != 0)
        failf("history: shallow repository forbidden");
    free(out);

    static const char *const meta_names[] = {"shallow", "info/grafts"};
    for (size_t i = 0; i < sizeof meta_names / sizeof meta_names[0]; ++i) {
        const char *gp_args[] = {
            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
            "rev-parse", "--git-path", meta_names[i], NULL
        };
        unsigned char *gp = NULL;
        size_t gp_len = 0;
        if (run_git(gp_args, PATH_MAX, &gp, &gp_len) != 0 || !gp ||
            gp_len < 2 || gp[gp_len - 1] != '\n' ||
            memchr(gp, '\0', gp_len) != NULL) {
            failf("history: cannot verify %s metadata", meta_names[i]);
            free(gp);
            continue;
        }
        gp[gp_len - 1] = '\0';
        struct stat st;
        if (lstat((const char *)gp, &st) == 0 || errno != ENOENT)
            failf("history: shallow or grafted repository metadata forbidden");
        free(gp);
    }
}

static void scan_commit_object(const char *oid, char out_tree[65])
{
    if (out_tree) out_tree[0] = '\0';
    const char *sz_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "cat-file", "-s", oid, NULL
    };
    unsigned char *sz_buf = NULL;
    size_t sz_len = 0, sz = 0;
    if (run_git(sz_args, 64, &sz_buf, &sz_len) != 0 || !sz_buf ||
        !parse_u64((const char *)sz_buf, sz_len, &sz)) {
        failf("history-commit: cannot query size: %s", oid);
        free(sz_buf);
        return;
    }
    free(sz_buf);
    if (sz > INQ_MAX_FILE) {
        ++g_scanned;
        failf("history-commit: oversized (> 1 MiB): %s", oid);
        return;
    }
    const char *cat_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "cat-file", "commit", oid, NULL
    };
    unsigned char *buf = NULL;
    size_t len = 0;
    if (run_git(cat_args, INQ_MAX_FILE + 1, &buf, &len) != 0 || !buf) {
        failf("history-commit: cannot read commit: %s", oid);
    } else {
        inspect_buffer("history-commit", oid, buf, len);
        if (out_tree) {
            const char *p = (const char *)buf, *end = p + len;
            while (p < end) {
                const char *nl = memchr(p, '\n', (size_t)(end - p));
                size_t l = nl ? (size_t)(nl - p) : (size_t)(end - p);
                if (l == 0) break;
                if (l > 5 && memcmp(p, "tree ", 5) == 0 && l - 5 < 65 &&
                    is_valid_oid(p + 5, l - 5)) {
                    memcpy(out_tree, p + 5, l - 5);
                    out_tree[l - 5] = '\0';
                    break;
                }
                if (!nl) break;
                p = nl + 1;
            }
        }
    }
    free(buf);
}

static void scan_commit_reachable(const char *rev, int use_all_reflog,
                                  int has_head,
                                  struct oid_set *seen_blobs,
                                  struct oid_set *seen_commits,
                                  struct oid_set *seen_trees)
{
    const char *rev_args[9];
    size_t idx = 0;
    rev_args[idx++] = "git";
    rev_args[idx++] = "--no-replace-objects";
    rev_args[idx++] = "-c";
    rev_args[idx++] = "core.fsmonitor=false";
    rev_args[idx++] = "rev-list";
    if (use_all_reflog) {
        rev_args[idx++] = "--all";
        rev_args[idx++] = "--reflog";
        if (has_head) rev_args[idx++] = "HEAD";
    } else {
        rev_args[idx++] = rev;
        rev_args[idx++] = "--";
    }
    rev_args[idx] = NULL;

    unsigned char *revs = NULL;
    size_t revs_len = 0;
    if (run_git(rev_args, INQ_MAX_LIST, &revs, &revs_len) != 0 || !revs) {
        failf("history: git rev-list failed");
        free(revs);
        return;
    }
    char *line = (char *)revs, *end = line + revs_len;
    while (line < end) {
        char *nl = memchr(line, '\n', (size_t)(end - line));
        if (!nl) {
            failf("history: unterminated rev-list output");
            break;
        }
        *nl = '\0';
        size_t oid_len = (size_t)(nl - line);
        if (oid_len > 0) {
            if (!is_valid_oid(line, oid_len)) {
                failf("history: malformed commit oid");
                break;
            }
            if (!seen_commits || !oid_set_seen_or_add(seen_commits, line)) {
                char tree_oid[65];
                scan_commit_object(line, tree_oid);
                const char *tref = tree_oid[0] ? tree_oid : line;
                if (!tree_oid[0] || !seen_trees || !oid_set_seen_or_add(seen_trees, tree_oid))
                    scan_tree_commit("history", tref, seen_blobs, seen_trees);
            }
        }
        line = nl + 1;
    }
    free(revs);
}

static void scan_tag_chain(const char *oid, const char *refname,
                           struct oid_set *seen_blobs,
                           struct oid_set *seen_commits,
                           struct oid_set *seen_trees, int depth)
{
    if (depth >= 16) {
        failf("history-tag: tag chain too deep: %s", refname);
        return;
    }
    if (seen_blobs && oid_set_seen_or_add(seen_blobs, oid))
        return;
    const char *sz_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "cat-file", "-s", oid, NULL
    };
    unsigned char *sz_buf = NULL;
    size_t sz_len = 0, sz = 0;
    if (run_git(sz_args, 64, &sz_buf, &sz_len) != 0 || !sz_buf ||
        !parse_u64((const char *)sz_buf, sz_len, &sz)) {
        failf("history-tag: cannot query size: %s", refname);
        free(sz_buf);
        return;
    }
    free(sz_buf);
    if (sz > INQ_MAX_FILE) {
        ++g_scanned;
        failf("history-tag: oversized (> 1 MiB): %s", refname);
        return;
    }
    const char *cat_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "cat-file", "tag", oid, NULL
    };
    unsigned char *buf = NULL;
    size_t len = 0;
    if (run_git(cat_args, INQ_MAX_FILE + 1, &buf, &len) != 0 || !buf) {
        failf("history-tag: cannot read tag: %s", refname);
        free(buf);
        return;
    }
    inspect_buffer("history-tag", refname, buf, len);

    char target_oid[65] = {0}, target_type[16] = {0};
    const char *p = (const char *)buf, *end = p + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t l = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (l == 0) break;
        if (l > 7 && memcmp(p, "object ", 7) == 0 && l - 7 < sizeof target_oid) {
            memcpy(target_oid, p + 7, l - 7);
            target_oid[l - 7] = '\0';
        } else if (l > 5 && memcmp(p, "type ", 5) == 0 && l - 5 < sizeof target_type) {
            memcpy(target_type, p + 5, l - 5);
            target_type[l - 5] = '\0';
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);
    if (!is_valid_oid(target_oid, strlen(target_oid)) || !target_type[0]) {
        failf("history-tag: malformed tag header: %s", refname);
        return;
    }
    if (strcmp(target_type, "tag") == 0)
        scan_tag_chain(target_oid, refname, seen_blobs, seen_commits, seen_trees, depth + 1);
    else if (strcmp(target_type, "blob") == 0)
        scan_git_entry_cached("history-tag", "100644", target_oid, refname, seen_blobs);
    else if (strcmp(target_type, "tree") == 0) {
        if (!seen_trees || !oid_set_seen_or_add(seen_trees, target_oid))
            scan_tree_commit("history-tag", target_oid, seen_blobs, seen_trees);
    } else if (strcmp(target_type, "commit") == 0)
        scan_commit_reachable(target_oid, 0, 0, seen_blobs, seen_commits, seen_trees);
    else
        failf("history-tag: unexpected target type %s: %s", target_type, refname);
}

static void scan_ref_text(const char *label, const char *text)
{
    if (!text || !*text)
        return;
    if (has_embedded_credential(text, strlen(text)))
        failf("%s: embedded secret in ref", label);
    int dec_rc = regexec(&g_dec_re, text, 0, NULL, 0);
    int asm_rc = regexec(&g_asm_re, text, 0, NULL, 0);
    if (dec_rc == 0 || asm_rc == 0)
        failf("%s: disallowed identifier in ref", label);
    else if (dec_rc != REG_NOMATCH || asm_rc != REG_NOMATCH)
        failf("%s: regex scan failed", label);
}

static void scan_text_chunks(const char *label, const char *name,
                             const unsigned char *buf, size_t len);

static void scan_meta_file_fd(const char *label, const char *rel, int fd,
                              size_t sz_hint)
{
    int chunked = (strcmp(label, "history-reflog") == 0 ||
                   strcmp(rel, "packed-refs") == 0);
    size_t max_sz = chunked ? INQ_MAX_LIST : INQ_MAX_FILE;
    if (sz_hint > max_sz) {
        ++g_scanned;
        failf("%s: oversized (> %s): %s", label, chunked ? "16 MiB" : "1 MiB", rel);
        return;
    }
    size_t cap = sz_hint ? sz_hint : 4096u;
    if (cap > max_sz)
        cap = max_sz;
    unsigned char *buf = malloc(cap + 1u);
    if (!buf) {
        failf("%s: allocation failed: %s", label, rel);
        return;
    }
    size_t len = 0;
    for (;;) {
        if (len == cap) {
            if (cap >= max_sz) {
                unsigned char extra;
                ssize_t r = read(fd, &extra, 1);
                if (r > 0) {
                    ++g_scanned;
                    failf("%s: oversized (> %s): %s", label, chunked ? "16 MiB" : "1 MiB", rel);
                    free(buf);
                    return;
                }
                if (r < 0 && errno == EINTR)
                    continue;
                if (r < 0) {
                    failf("%s: read failed: %s", label, rel);
                    free(buf);
                    return;
                }
                break;
            }
            size_t ncap = cap * 2u;
            if (ncap > max_sz)
                ncap = max_sz;
            unsigned char *nbuf = realloc(buf, ncap + 1u);
            if (!nbuf) {
                failf("%s: allocation failed: %s", label, rel);
                free(buf);
                return;
            }
            buf = nbuf;
            cap = ncap;
        }
        ssize_t r = read(fd, buf + len, cap - len);
        if (r == 0)
            break;
        if (r < 0) {
            if (errno == EINTR)
                continue;
            failf("%s: read failed: %s", label, rel);
            free(buf);
            return;
        }
        len += (size_t)r;
    }
    if (chunked && len > 0)
        scan_text_chunks(label, rel, buf, len);
    else
        inspect_buffer(label, rel, buf, len);
    free(buf);
}

static void scan_git_meta_dir(const char *label, int dir_fd, const char *prefix,
                              int depth)
{
    if (depth >= 16) {
        failf("%s: metadata directory too deep", label);
        close(dir_fd);
        return;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        failf("%s: cannot open metadata directory: %s", label, prefix);
        close(dir_fd);
        return;
    }
    int dfd = dirfd(dir);
    struct dirent *ent;
    for (;;) {
        errno = 0;
        ent = readdir(dir);
        if (!ent) {
            if (errno != 0)
                failf("%s: cannot read metadata directory: %s", label, prefix);
            break;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        size_t plen = strlen(prefix), nlen = strlen(ent->d_name);
        char *rel = malloc(plen + nlen + 2u);
        if (!rel) {
            failf("%s: allocation failed", label);
            break;
        }
        memcpy(rel, prefix, plen);
        rel[plen] = '/';
        memcpy(rel + plen + 1u, ent->d_name, nlen + 1u);
        scan_ref_text(label, rel);
        struct stat lst;
        if (fstatat(dfd, ent->d_name, &lst, AT_SYMLINK_NOFOLLOW) != 0) {
            failf("%s: cannot stat git metadata: %s", label, rel);
            free(rel);
            continue;
        }
        if (S_ISLNK(lst.st_mode)) {
            failf("%s: symlink forbidden in git metadata", label);
            free(rel);
            continue;
        }
        if (!S_ISDIR(lst.st_mode) && !S_ISREG(lst.st_mode)) {
            failf("%s: unexpected file type in git metadata: %s", label, rel);
            free(rel);
            continue;
        }
        int cfd = openat(dfd, ent->d_name,
                         O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (cfd < 0) {
            if (errno == ELOOP)
                failf("%s: symlink forbidden in git metadata", label);
            else
                failf("%s: cannot open git metadata: %s", label, rel);
            free(rel);
            continue;
        }
        struct stat st;
        if (fstat(cfd, &st) != 0 || st.st_dev != lst.st_dev ||
            st.st_ino != lst.st_ino ||
            (S_ISDIR(lst.st_mode) != S_ISDIR(st.st_mode)) ||
            (S_ISREG(lst.st_mode) != S_ISREG(st.st_mode))) {
            failf("%s: git metadata changed during scan: %s", label, rel);
            close(cfd);
        } else if (S_ISDIR(st.st_mode)) {
            scan_git_meta_dir(label, cfd, rel, depth + 1);
        } else {
            scan_meta_file_fd(label, rel, cfd,
                              st.st_size >= 0 ? (size_t)st.st_size : 0u);
            close(cfd);
        }
        free(rel);
    }
    closedir(dir);
}

static void scan_git_meta_fs(const char *label, const char *display_name,
                             const char *fs_path)
{
    struct stat lst;
    if (lstat(fs_path, &lst) != 0) {
        if (errno != ENOENT)
            failf("%s: cannot inspect %s", label, display_name);
        return;
    }
    if (S_ISLNK(lst.st_mode)) {
        failf("%s: symlink forbidden in git metadata", label);
        return;
    }
    if (!S_ISDIR(lst.st_mode) && !S_ISREG(lst.st_mode)) {
        failf("%s: unexpected file type in git metadata: %s", label, display_name);
        return;
    }
    int fd = open(fs_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ELOOP)
            failf("%s: symlink forbidden in git metadata", label);
        else
            failf("%s: cannot open %s", label, display_name);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_dev != lst.st_dev ||
        st.st_ino != lst.st_ino ||
        (S_ISDIR(lst.st_mode) != S_ISDIR(st.st_mode)) ||
        (S_ISREG(lst.st_mode) != S_ISREG(st.st_mode))) {
        failf("%s: git metadata changed during scan: %s", label, display_name);
        close(fd);
    } else if (S_ISDIR(st.st_mode)) {
        scan_git_meta_dir(label, fd, display_name, 0);
    } else {
        scan_meta_file_fd(label, display_name, fd,
                          st.st_size >= 0 ? (size_t)st.st_size : 0u);
        close(fd);
    }
}

static void scan_ref_target(const char *otype, const char *oid,
                            const char *refname, struct oid_set *seen_blobs,
                            struct oid_set *seen_commits,
                            struct oid_set *seen_trees)
{
    if (strcmp(otype, "tag") == 0)
        scan_tag_chain(oid, refname, seen_blobs, seen_commits, seen_trees, 0);
    else if (strcmp(otype, "blob") == 0)
        scan_git_entry_cached("history-ref", "100644", oid, refname, seen_blobs);
    else if (strcmp(otype, "tree") == 0) {
        if (!seen_trees || !oid_set_seen_or_add(seen_trees, oid))
            scan_tree_commit("history-ref", oid, seen_blobs, seen_trees);
    } else if (strcmp(otype, "commit") == 0)
        scan_commit_reachable(oid, 0, 0, seen_blobs, seen_commits, seen_trees);
    else
        failf("history-ref: unexpected ref object type %s: %s", otype, refname);
}

static void scan_refs_metadata(struct oid_set *seen_blobs,
                               struct oid_set *seen_commits,
                               struct oid_set *seen_trees)
{
    static const char *const root_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "for-each-ref", "--include-root-refs",
        "--format=%(objecttype)%09%(objectname)%09%(refname)%09%(symref)", NULL
    };
    static const char *const plain_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "for-each-ref",
        "--format=%(objecttype)%09%(objectname)%09%(refname)%09%(symref)", NULL
    };
    unsigned char *list = NULL;
    size_t len = 0;
    int used_fallback = 0;
    if (run_git(root_args, INQ_MAX_LIST, &list, &len) != 0 || !list) {
        free(list);
        list = NULL;
        len = 0;
        used_fallback = 1;
        if (run_git(plain_args, INQ_MAX_LIST, &list, &len) != 0 || !list) {
            failf("history: git for-each-ref failed");
            free(list);
            return;
        }
    }
    char *line = (char *)list, *end = line + len;
    while (line < end) {
        char *nl = memchr(line, '\n', (size_t)(end - line));
        if (!nl) {
            failf("history: unterminated for-each-ref output");
            break;
        }
        *nl = '\0';
        if (nl > line) {
            char *t1 = strchr(line, '\t');
            char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            char *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
            if (!t1 || !t2 || !t3 || t1 == line || t2 == t1 + 1 || t3 == t2 + 1) {
                failf("history: malformed for-each-ref line");
                break;
            }
            *t1 = '\0';
            *t2 = '\0';
            *t3 = '\0';
            const char *otype = line, *oid = t1 + 1, *refname = t2 + 1, *symref = t3 + 1;
            scan_ref_text("history-ref", refname);
            if (symref[0] != '\0')
                scan_ref_text("history-ref", symref);
            if (!is_valid_oid(oid, strlen(oid))) {
                failf("history: malformed ref oid: %s", refname);
                break;
            }
            scan_ref_target(otype, oid, refname, seen_blobs, seen_commits, seen_trees);
        }
        line = nl + 1;
    }
    free(list);
    if (!used_fallback)
        return;

    static const char *const pseudorefs[] = {
        "HEAD", "ORIG_HEAD", "AUTO_MERGE", "MERGE_HEAD",
        "CHERRY_PICK_HEAD", "REVERT_HEAD", "FETCH_HEAD"
    };
    for (size_t i = 0; i < sizeof pseudorefs / sizeof pseudorefs[0]; ++i) {
        char spec[40];
        snprintf(spec, sizeof spec, "%s^{object}", pseudorefs[i]);
        const char *rp_args[] = {
            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
            "rev-parse", "--verify", "--quiet", spec, NULL
        };
        unsigned char *obuf = NULL, *tbuf = NULL;
        size_t olen = 0, tlen = 0;
        if (run_git(rp_args, 128, &obuf, &olen) != 0 || !obuf ||
            olen < 2 || obuf[olen - 1] != '\n') {
            free(obuf);
            continue;
        }
        obuf[olen - 1] = '\0';
        if (!is_valid_oid((const char *)obuf, olen - 1u)) {
            failf("history: malformed pseudoref oid: %s", pseudorefs[i]);
            free(obuf);
            continue;
        }
        const char *tp_args[] = {
            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
            "cat-file", "-t", (const char *)obuf, NULL
        };
        if (run_git(tp_args, 64, &tbuf, &tlen) != 0 || !tbuf ||
            tlen < 2 || tbuf[tlen - 1] != '\n' ||
            memchr(tbuf, '\0', tlen) != NULL) {
            failf("history-ref: cannot query pseudoref type: %s", pseudorefs[i]);
        } else {
            tbuf[tlen - 1] = '\0';
            scan_ref_target((const char *)tbuf, (const char *)obuf,
                            pseudorefs[i], seen_blobs, seen_commits, seen_trees);
        }
        free(obuf);
        free(tbuf);
    }
}

static void scan_text_chunks(const char *label, const char *name,
                             const unsigned char *buf, size_t len)
{
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos + INQ_MAX_FILE;
        if (end >= len) {
            end = len;
        } else {
            size_t nl = end;
            while (nl > pos && buf[nl - 1] != '\n')
                --nl;
            if (nl == pos) {
                ++g_scanned;
                failf("%s: oversized %s entry", label, name);
                break;
            }
            end = nl;
        }
        inspect_buffer(label, name, buf + pos, end - pos);
        pos = end;
    }
}

static void scan_reflog_entries(int has_head)
{
    const char *args[] = {
        "git", "--no-pager", "--no-replace-objects",
        "-c", "core.fsmonitor=false",
        "-c", "log.showSignature=false",
        "-c", "log.mailmap=false",
        "-c", "mailmap.file=/dev/null",
        "-c", "gpg.program=/bin/false",
        "-c", "gpg.openpgp.program=/bin/false",
        "-c", "gpg.x509.program=/bin/false",
        "-c", "gpg.ssh.program=/bin/false",
        "log", "-g", "--no-patch", "--no-mailmap", "--no-show-signature",
        "--no-decorate", "--no-notes",
        "--format=%gD%x09%gn%x09%ge%x09%gs",
        "--all", has_head ? "HEAD" : NULL, NULL
    };
    unsigned char *list = NULL;
    size_t len = 0;
    if (run_git(args, INQ_MAX_LIST, &list, &len) != 0 || !list) {
        failf("history-reflog: git log -g failed");
        free(list);
        return;
    }
    scan_text_chunks("history-reflog", "reflog", list, len);
    free(list);
}

static void scan_all_stored_objects(struct oid_set *seen_blobs,
                                    struct oid_set *seen_commits,
                                    struct oid_set *seen_trees)
{
    static const char *const args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "cat-file", "--batch-all-objects",
        "--batch-check=%(objecttype) %(objectname) %(objectsize)", NULL
    };
    unsigned char *list = NULL;
    size_t len = 0;
    if (run_git(args, INQ_MAX_LIST, &list, &len) != 0 || !list) {
        failf("history-object: git cat-file --batch-all-objects failed");
        free(list);
        return;
    }
    char *line = (char *)list, *end = line + len;
    while (line < end) {
        char *nl = memchr(line, '\n', (size_t)(end - line));
        if (!nl || memchr(line, '\0', (size_t)(nl - line)) != NULL) {
            failf("history-object: invalid cat-file output");
            break;
        }
        *nl = '\0';
        if (nl > line) {
            char *sp1 = strchr(line, ' '), *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
            size_t sz = 0;
            if (!sp1 || !sp2 || sp1 == line || sp2 == sp1 + 1 || sp2[1] == '\0' ||
                strchr(sp2 + 1, ' ') != NULL) {
                failf("history-object: malformed cat-file line");
                break;
            }
            *sp1 = '\0'; *sp2 = '\0';
            const char *otype = line, *oid = sp1 + 1, *szs = sp2 + 1;
            if (!is_valid_oid(oid, strlen(oid)) || !parse_u64(szs, strlen(szs), &sz)) {
                failf("history-object: invalid object header");
                break;
            }
            if (strcmp(otype, "blob") == 0) {
                if (!oid_set_seen_or_add(seen_blobs, oid)) {
                    if (sz > INQ_MAX_FILE) {
                        ++g_scanned;
                        failf("history-object: oversized (> 1 MiB): %s", oid);
                    } else {
                        const char *bargs[] = {
                            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
                            "cat-file", "blob", oid, NULL
                        };
                        unsigned char *buf = NULL; size_t blen = 0;
                        if (run_git(bargs, INQ_MAX_FILE + 1, &buf, &blen) != 0 || !buf)
                            failf("history-object: cannot read blob: %s", oid);
                        else
                            inspect_buffer("history-object", oid, buf, blen);
                        free(buf);
                    }
                }
            } else if (strcmp(otype, "commit") == 0) {
                if (!oid_set_seen_or_add(seen_commits, oid)) {
                    char tree_oid[65];
                    scan_commit_object(oid, tree_oid);
                    const char *tref = tree_oid[0] ? tree_oid : oid;
                    if (!tree_oid[0] || !seen_trees ||
                        !oid_set_seen_or_add(seen_trees, tree_oid))
                        scan_tree_commit("history-object", tref, seen_blobs, seen_trees);
                }
            } else if (strcmp(otype, "tag") == 0) {
                scan_tag_chain(oid, oid, seen_blobs, seen_commits, seen_trees, 0);
            } else if (strcmp(otype, "tree") == 0) {
                if (!seen_trees || !oid_set_seen_or_add(seen_trees, oid))
                    scan_tree_commit("history-object", oid, seen_blobs, seen_trees);
            } else {
                failf("history-object: unexpected object type %s: %s", otype, oid);
            }
        }
        line = nl + 1;
    }
    free(list);
}

static int read_small_regular_file(const char *path, char *out, size_t cap)
{
    struct stat lst;
    if (lstat(path, &lst) != 0)
        return (errno == ENOENT) ? 0 : -1;
    if (!S_ISREG(lst.st_mode) || lst.st_size < 0 || (size_t)lst.st_size >= cap)
        return -1;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_dev != lst.st_dev ||
        st.st_ino != lst.st_ino || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    size_t used = 0;
    for (;;) {
        if (used >= cap - 1u) {
            char extra;
            ssize_t r = read(fd, &extra, 1);
            if (r > 0) {
                close(fd);
                return -1;
            }
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) {
                close(fd);
                return -1;
            }
            break;
        }
        ssize_t r = read(fd, out + used, (cap - 1u) - used);
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        used += (size_t)r;
    }
    close(fd);
    if (memchr(out, '\0', used) != NULL)
        return -1;
    out[used] = '\0';
    return 1;
}

static int resolve_rel_dir(const char *base_dir, const char *rel,
                           char out[PATH_MAX])
{
    if (!rel || !*rel)
        return 0;
    char resolved[PATH_MAX];
    if (rel[0] == '/') {
        if (!realpath(rel, resolved))
            return 0;
    } else {
        size_t bl = strlen(base_dir), rl = strlen(rel);
        char *joined = malloc(bl + rl + 2u);
        if (!joined) return 0;
        memcpy(joined, base_dir, bl);
        joined[bl] = '/';
        memcpy(joined + bl + 1u, rel, rl + 1u);
        char *ok = realpath(joined, resolved);
        free(joined);
        if (!ok) return 0;
    }
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode))
        return 0;
    memcpy(out, resolved, strlen(resolved) + 1u);
    return 1;
}

static int config_has_forbidden_include(const unsigned char *buf, size_t len)
{
    const char *p = (const char *)buf, *end = p + len;
    while (p < end) {
        const char *nul = memchr(p, '\0', (size_t)(end - p));
        if (!nul || nul == p)
            return 1;
        const char *nl = memchr(p, '\n', (size_t)(nul - p));
        size_t klen = nl ? (size_t)(nl - p) : (size_t)(nul - p);
        if ((klen == 12u && match_ci_lit(p, klen, "include.path", 12u)) ||
            (klen >= 10u && match_ci_lit(p, klen, "includeif.", 10u)))
            return 1;
        p = nul + 1;
    }
    return 0;
}

static void rm_rf_dirfd(int dir_fd, int depth)
{
    if (depth >= 16) {
        close(dir_fd);
        return;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        close(dir_fd);
        return;
    }
    int dfd = dirfd(dir);
    for (;;) {
        struct dirent *ent = readdir(dir);
        if (!ent) break;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        struct stat st;
        if (fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            int cfd = openat(dfd, ent->d_name,
                             O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
            if (cfd >= 0)
                rm_rf_dirfd(cfd, depth + 1);
            unlinkat(dfd, ent->d_name, AT_REMOVEDIR);
        } else {
            unlinkat(dfd, ent->d_name, 0);
        }
    }
    closedir(dir);
}

static void rm_rf_path(const char *path)
{
    if (!path || !*path)
        return;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0)
        rm_rf_dirfd(fd, 0);
    rmdir(path);
}

static int is_safe_tmp_dir(const char *real)
{
    size_t n = strlen(real);
    if (n == 0 || n >= PATH_MAX || real[0] != '/')
        return 0;
    char cur[PATH_MAX];
    memcpy(cur, real, n + 1u);
    uid_t euid = geteuid();
    for (;;) {
        struct stat st;
        if (lstat(cur, &st) != 0 || !S_ISDIR(st.st_mode))
            return 0;
        if (st.st_uid != euid && st.st_uid != 0)
            return 0;
        if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0 && (st.st_mode & S_ISVTX) == 0)
            return 0;
        if (strcmp(cur, "/") == 0)
            break;
        char *sl = strrchr(cur, '/');
        if (!sl)
            return 0;
        if (sl == cur)
            cur[1] = '\0';
        else
            *sl = '\0';
    }
    return 1;
}

static int pick_safe_tmp_root(const char *wtree, char out[PATH_MAX])
{
    const char *cands[3] = { getenv("TMPDIR"), "/srv/storage/tmp", "/var/tmp" };
    for (size_t i = 0; i < 3u; ++i) {
        const char *c = cands[i];
        char real[PATH_MAX];
        struct stat st;
        if (!c || !*c || !realpath(c, real))
            continue;
        if (strcmp(real, "/tmp") == 0 || path_is_within(real, "/tmp") ||
            path_is_within(real, wtree))
            continue;
        if (stat(real, &st) == 0 && S_ISDIR(st.st_mode) &&
            is_safe_tmp_dir(real) && access(real, W_OK | X_OK) == 0) {
            memcpy(out, real, strlen(real) + 1u);
            return 1;
        }
    }
    return 0;
}

static int copy_regular_file_fd(int src_fd, const char *dst_path,
                                size_t max_bytes, size_t *budget)
{
    unlink(dst_path);
    int dst_fd = open(dst_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (dst_fd < 0)
        return 0;
    unsigned char buf[4096];
    size_t total = 0;
    int ok = 1;
    for (;;) {
        ssize_t r = read(src_fd, buf, sizeof buf);
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        if ((size_t)r > max_bytes - total || (budget && (size_t)r > *budget)) {
            ok = 0;
            break;
        }
        total += (size_t)r;
        if (budget) *budget -= (size_t)r;
        size_t woff = 0;
        while (woff < (size_t)r) {
            ssize_t w = write(dst_fd, buf + woff, (size_t)r - woff);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = 0;
                break;
            }
            woff += (size_t)w;
        }
        if (!ok) break;
    }
    close(dst_fd);
    if (!ok) unlink(dst_path);
    return ok;
}

static int copy_meta_subtree_fd(int src_fd, const char *dst_dir, int depth,
                                int mode, size_t *budget)
{
    if (depth >= 16) {
        failf("history: git metadata directory too deep");
        close(src_fd);
        return 0;
    }
    if (mkdir(dst_dir, 0700) != 0 && errno != EEXIST) {
        failf("history: cannot create shadow directory");
        close(src_fd);
        return 0;
    }
    DIR *dir = fdopendir(src_fd);
    if (!dir) {
        failf("history: cannot open git metadata directory");
        close(src_fd);
        return 0;
    }
    int dfd = dirfd(dir);
    size_t dl = strlen(dst_dir);
    int ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno != 0) {
                failf("history: cannot read git metadata directory");
                ok = 0;
            }
            break;
        }
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            continue;
        if (mode == 1) {
            if (strcmp(name, "shallow") == 0) {
                failf("history: shallow or grafted repository metadata forbidden");
                ok = 0;
                break;
            }
            if (strcmp(name, "config") == 0 ||
                (depth == 0 && strcmp(name, "config.worktree") == 0) ||
                strcmp(name, "objects") == 0 || strcmp(name, "index") == 0 ||
                strcmp(name, "hooks") == 0 || strcmp(name, "info") == 0 ||
                strcmp(name, "commondir") == 0 || strcmp(name, "gitdir") == 0)
                continue;
        } else if (mode == 2 &&
                   (strcmp(name, "alternates") == 0 ||
                    strcmp(name, "http-alternates") == 0)) {
            failf("history-config: git object alternates forbidden");
            ok = 0;
            break;
        } else if (mode == 4 && strcmp(name, "grafts") == 0) {
            failf("history: shallow or grafted repository metadata forbidden");
            ok = 0;
            break;
        }
        struct stat lst;
        if (fstatat(dfd, name, &lst, AT_SYMLINK_NOFOLLOW) != 0) {
            failf("history: cannot stat git metadata entry");
            ok = 0;
            break;
        }
        if (S_ISLNK(lst.st_mode)) {
            failf("history: symlink forbidden in git metadata");
            ok = 0;
            break;
        }
        if (!S_ISDIR(lst.st_mode) && !S_ISREG(lst.st_mode)) {
            failf("history: unexpected file type in git metadata: %s", name);
            ok = 0;
            break;
        }
        size_t nl = strlen(name);
        char *dst_child = malloc(dl + nl + 2u);
        if (!dst_child) {
            failf("history: allocation failed");
            ok = 0;
            break;
        }
        memcpy(dst_child, dst_dir, dl);
        dst_child[dl] = '/';
        memcpy(dst_child + dl + 1u, name, nl + 1u);
        int cfd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat st;
        if (cfd < 0 || fstat(cfd, &st) != 0 || st.st_dev != lst.st_dev ||
            st.st_ino != lst.st_ino ||
            (S_ISDIR(lst.st_mode) != S_ISDIR(st.st_mode)) ||
            (S_ISREG(lst.st_mode) != S_ISREG(st.st_mode))) {
            if (cfd >= 0) close(cfd);
            free(dst_child);
            failf("history: git metadata changed during snapshot");
            ok = 0;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            int sub_mode = (mode == 2 || mode == 4) ? mode
                         : (mode == 1 && strcmp(name, "worktrees") == 0) ? 0
                         : ((depth == 1 && strstr(dst_dir, "/worktrees") != NULL) ? 1 : 0);
            if (!copy_meta_subtree_fd(cfd, dst_child, depth + 1, sub_mode, budget)) {
                free(dst_child);
                ok = 0;
                break;
            }
        } else {
            size_t lim = (mode == 2) ? (budget ? *budget : INQ_MAX_LIST)
                       : (mode == 4) ? INQ_MAX_FILE : INQ_MAX_LIST;
            if (!copy_regular_file_fd(cfd, dst_child, lim, budget)) {
                close(cfd);
                free(dst_child);
                failf("history: cannot snapshot git metadata: %s", name);
                ok = 0;
                break;
            }
            close(cfd);
        }
        free(dst_child);
    }
    closedir(dir);
    return ok;
}

struct cfg_snapshot {
    int is_reftable;
    int is_sha256;
    unsigned char *raw[64];
    size_t raw_len[64];
    unsigned char *parsed[64];
    size_t parsed_len[64];
    const char *names[64];
    size_t count;
};

static void cfg_snapshot_free(struct cfg_snapshot *cfg)
{
    if (!cfg) return;
    for (size_t i = 0; i < cfg->count; ++i) {
        free(cfg->raw[i]);
        free(cfg->parsed[i]);
    }
    memset(cfg, 0, sizeof *cfg);
}

static int read_fd_all(int fd, size_t cap, unsigned char **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    unsigned char *buf = malloc(cap ? cap : 1u);
    if (!buf) return -1;
    size_t used = 0;
    for (;;) {
        if (used >= cap) {
            unsigned char extra;
            ssize_t r = read(fd, &extra, 1u);
            if (r > 0) { free(buf); return -1; }
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) { free(buf); return -1; }
            break;
        }
        ssize_t r = read(fd, buf + used, cap - used);
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return -1;
        }
        used += (size_t)r;
    }
    *out = buf;
    *out_len = used;
    return 0;
}

static int inspect_config_lines(const unsigned char *buf, size_t len,
                                struct cfg_snapshot *cfg, int apply_ext)
{
    if (config_has_forbidden_include(buf, len)) {
        failf("history-config: git config include directive forbidden");
        return 0;
    }
    const char *p = (const char *)buf, *end = p + len;
    while (p < end) {
        const char *nul = memchr(p, '\0', (size_t)(end - p));
        if (!nul || nul == p) {
            failf("history-config: malformed git config output");
            return 0;
        }
        const char *nl = memchr(p, '\n', (size_t)(nul - p));
        size_t klen = nl ? (size_t)(nl - p) : (size_t)(nul - p);
        const char *val = nl ? (nl + 1) : NULL;
        size_t vlen = nl ? (size_t)(nul - val) : 0u;
        if (apply_ext && klen >= 11u && match_ci_lit(p, klen, "extensions.", 11u)) {
            if (klen == 21u && match_ci_lit(p, klen, "extensions.refstorage", 21u) && val) {
                if (vlen == 8u && match_ci_lit(val, vlen, "reftable", 8u))
                    cfg->is_reftable = 1;
                else if (!(vlen == 5u && match_ci_lit(val, vlen, "files", 5u))) {
                    failf("history-config: unsupported git extension in config");
                    return 0;
                }
            } else if (klen == 23u && match_ci_lit(p, klen, "extensions.objectformat", 23u) && val) {
                if (vlen == 6u && match_ci_lit(val, vlen, "sha256", 6u))
                    cfg->is_sha256 = 1;
                else if (!(vlen == 4u && match_ci_lit(val, vlen, "sha1", 4u))) {
                    failf("history-config: unsupported git extension in config");
                    return 0;
                }
            } else if (klen == 25u && match_ci_lit(p, klen, "extensions.worktreeconfig", 25u) &&
                       (!val || (vlen == 4u && match_ci_lit(val, vlen, "true", 4u)) ||
                                (vlen == 5u && match_ci_lit(val, vlen, "false", 5u)))) {
                /* allowed */
            } else {
                failf("history-config: unsupported git extension in config");
                return 0;
            }
        }
        p = nul + 1;
    }
    return 1;
}

static int write_all_0600(const char *path, const unsigned char *buf, size_t len)
{
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return 0;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(path);
            return 0;
        }
        off += (size_t)w;
    }
    if (close(fd) != 0) {
        unlink(path);
        return 0;
    }
    return 1;
}

static int parse_safe_config_file(const char *cfg_path, const char *disp_name,
                                  const char *shadow_dir,
                                  struct cfg_snapshot *cfg, int apply_ext)
{
    struct stat lst;
    if (lstat(cfg_path, &lst) != 0) {
        if (errno == ENOENT) return 1;
        failf("history-config: cannot inspect git config");
        return 0;
    }
    if (S_ISLNK(lst.st_mode) || !S_ISREG(lst.st_mode) || lst.st_size < 0 ||
        (size_t)lst.st_size > INQ_MAX_FILE) {
        failf("history-config: invalid or non-regular git config");
        return 0;
    }
    int fd = open(cfg_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_dev != lst.st_dev ||
        st.st_ino != lst.st_ino || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        failf("history-config: git config changed or inaccessible");
        return 0;
    }
    unsigned char *raw = NULL, *parsed = NULL;
    size_t raw_len = 0, parsed_len = 0;
    int rrc = read_fd_all(fd, INQ_MAX_FILE, &raw, &raw_len);
    close(fd);
    if (rrc != 0 || !raw) {
        failf("history-config: cannot read git config");
        free(raw);
        return 0;
    }
    size_t sl = strlen(shadow_dir);
    char *tmp_cfg = malloc(sl + 12u);
    if (!tmp_cfg) {
        free(raw);
        failf("history-config: allocation failed");
        return 0;
    }
    memcpy(tmp_cfg, shadow_dir, sl);
    memcpy(tmp_cfg + sl, "/.cfg_tmp", 10u);
    if (!write_all_0600(tmp_cfg, raw, raw_len)) {
        free(tmp_cfg);
        free(raw);
        failf("history-config: cannot stage config preflight");
        return 0;
    }
    const char *args[] = {
        "git", "--no-replace-objects", "--git-dir=/dev/null", "-C", "/",
        "config", "--file", tmp_cfg, "--no-includes", "--list", "-z", NULL
    };
    int grc = run_git(args, INQ_MAX_LIST, &parsed, &parsed_len);
    unlink(tmp_cfg);
    free(tmp_cfg);
    if (grc != 0 || !parsed) {
        failf("history-config: git config parse failed");
        free(raw);
        free(parsed);
        return 0;
    }
    if (!inspect_config_lines(parsed, parsed_len, cfg, apply_ext)) {
        free(raw);
        free(parsed);
        return 0;
    }
    for (size_t i = 0; i < parsed_len; ) {
        unsigned char *nul = memchr(parsed + i, '\0', parsed_len - i);
        if (!nul) break;
        unsigned char *nl = memchr(parsed + i, '\n', (size_t)(nul - (parsed + i)));
        if (nl) *nl = '=';
        *nul = '\n';
        i = (size_t)(nul - parsed) + 1u;
    }
    if (cfg->count >= sizeof cfg->raw / sizeof cfg->raw[0]) {
        failf("history-config: too many git config files");
        free(raw);
        free(parsed);
        return 0;
    }
    cfg->raw[cfg->count] = raw;
    cfg->raw_len[cfg->count] = raw_len;
    cfg->parsed[cfg->count] = parsed;
    cfg->parsed_len[cfg->count] = parsed_len;
    cfg->names[cfg->count] = disp_name;
    ++cfg->count;
    return 1;
}

static int preflight_config_pair(const char *dir, const char *shadow_dir,
                                 struct cfg_snapshot *cfg, int apply_ext)
{
    static const char *const names[] = {"config", "config.worktree"};
    size_t dl = strlen(dir);
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        size_t nl = strlen(names[i]);
        char *p = malloc(dl + nl + 2u);
        if (!p) {
            failf("history-config: allocation failed");
            return 0;
        }
        memcpy(p, dir, dl);
        p[dl] = '/';
        memcpy(p + dl + 1u, names[i], nl + 1u);
        int ok = parse_safe_config_file(p, names[i], shadow_dir, cfg, i == 0 ? apply_ext : 0);
        free(p);
        if (!ok) return 0;
    }
    return 1;
}

static int preflight_worktree_configs(const char *base_dir,
                                      const char *skip_dir,
                                      const char *shadow_dir,
                                      struct cfg_snapshot *cfg)
{
    size_t bl = strlen(base_dir);
    char *wt_root = malloc(bl + 12u);
    if (!wt_root) { failf("history-config: allocation failed"); return 0; }
    memcpy(wt_root, base_dir, bl);
    memcpy(wt_root + bl, "/worktrees", 11u);
    struct stat wlst, wst;
    if (lstat(wt_root, &wlst) != 0) {
        int ok = (errno == ENOENT);
        free(wt_root);
        if (!ok) failf("history-config: cannot inspect worktrees");
        return ok;
    }
    int wfd = S_ISDIR(wlst.st_mode)
            ? open(wt_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    free(wt_root);
    DIR *dir = (wfd >= 0 && fstat(wfd, &wst) == 0 && wst.st_dev == wlst.st_dev &&
                wst.st_ino == wlst.st_ino && S_ISDIR(wst.st_mode))
             ? fdopendir(wfd) : NULL;
    if (!dir) {
        if (wfd >= 0) close(wfd);
        failf("history-config: invalid worktrees directory");
        return 0;
    }
    int dfd = dirfd(dir), ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno != 0) { failf("history-config: cannot read worktrees directory"); ok = 0; }
            break;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        struct stat elst;
        if (fstatat(dfd, ent->d_name, &elst, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISDIR(elst.st_mode)) {
            failf("history-config: invalid worktree directory");
            ok = 0;
            break;
        }
        size_t el = strlen(ent->d_name);
        char *wp = malloc(bl + el + 13u);
        if (!wp) { failf("history-config: allocation failed"); ok = 0; break; }
        snprintf(wp, bl + el + 13u, "%s/worktrees/%s", base_dir, ent->d_name);
        if (!skip_dir || strcmp(wp, skip_dir) != 0) {
            if (!preflight_config_pair(wp, shadow_dir, cfg, 0))
                ok = 0;
        }
        free(wp);
        if (!ok) break;
    }
    closedir(dir);
    return ok;
}

static int snapshot_hooks_dir(const char *src_dir, const char *dst_dir,
                              const char *wtree, const char *gdir,
                              const char *cdir, size_t *budget, int depth)
{
    if (depth >= 16) { failf("history: hooks directory too deep"); return 0; }
    struct stat dlst, dst_st;
    if (lstat(src_dir, &dlst) != 0) {
        if (depth == 0 && errno == ENOENT) return 1;
        failf("history-config: cannot inspect hooks"); return 0;
    }
    int dfd = S_ISDIR(dlst.st_mode)
            ? open(src_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    DIR *dir = (dfd >= 0 && fstat(dfd, &dst_st) == 0 && dst_st.st_dev == dlst.st_dev &&
                dst_st.st_ino == dlst.st_ino && S_ISDIR(dst_st.st_mode))
             ? fdopendir(dfd) : NULL;
    if (!dir) {
        if (dfd >= 0) close(dfd);
        failf("history-config: invalid hooks directory"); return 0;
    }
    if (mkdir(dst_dir, 0700) != 0 && errno != EEXIST) {
        closedir(dir); failf("history: cannot create shadow hooks directory"); return 0;
    }
    int rfd = dirfd(dir), ok = 1;
    size_t sl = strlen(src_dir), dl = strlen(dst_dir);
    uid_t euid = geteuid();
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno != 0) { failf("history: cannot read hooks directory"); ok = 0; }
            break;
        }
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        struct stat lst, st;
        if (fstatat(rfd, name, &lst, AT_SYMLINK_NOFOLLOW) != 0) {
            failf("history: cannot stat hook entry"); ok = 0; break;
        }
        size_t nl = strlen(name);
        char *sc = malloc(sl + nl + 2u), *dc = malloc(dl + nl + 2u);
        if (!sc || !dc) { free(sc); free(dc); failf("history: allocation failed"); ok = 0; break; }
        memcpy(sc, src_dir, sl); sc[sl] = '/'; memcpy(sc + sl + 1u, name, nl + 1u);
        memcpy(dc, dst_dir, dl); dc[dl] = '/'; memcpy(dc + dl + 1u, name, nl + 1u);
        if (S_ISLNK(lst.st_mode)) {
            char lbuf[PATH_MAX], t_real[PATH_MAX], pdir[PATH_MAX];
            ssize_t rl = readlinkat(rfd, name, lbuf, sizeof lbuf - 1u);
            struct stat tst, pst;
            if (rl <= 0 || (size_t)rl >= sizeof lbuf - 1u) {
                free(sc); free(dc); failf("history-meta: invalid hook symlink"); ok = 0; break;
            }
            lbuf[rl] = '\0';
            scan_ref_text("history-meta", lbuf);
            if (!realpath(sc, t_real) || lstat(t_real, &tst) != 0 || !S_ISREG(tst.st_mode)) {
                free(sc); free(dc); failf("history-meta: unsafe hook symlink target: %s", name); ok = 0; break;
            }
            int in_repo = path_is_within(t_real, wtree) || path_is_within(t_real, gdir) ||
                          (cdir[0] && path_is_within(t_real, cdir));
            if (in_repo) {
                int cfd = open(t_real, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
                int cok = (cfd >= 0 && fstat(cfd, &st) == 0 && st.st_dev == tst.st_dev &&
                           st.st_ino == tst.st_ino && S_ISREG(st.st_mode))
                        ? copy_regular_file_fd(cfd, dc, INQ_MAX_FILE, budget) : 0;
                if (cfd >= 0) close(cfd);
                if (!cok) { free(sc); free(dc); failf("history-meta: unsafe hook symlink target: %s", name); ok = 0; break; }
            } else {
                memcpy(pdir, t_real, strlen(t_real) + 1u);
                char *psl = strrchr(pdir, '/');
                if (psl) { if (psl == pdir) pdir[1] = '\0'; else *psl = '\0'; }
                int tok = (tst.st_uid == 0 || tst.st_uid == euid) &&
                          (tst.st_mode & (S_IWGRP | S_IWOTH)) == 0 &&
                          (tst.st_mode & S_IROTH) != 0 && (tst.st_mode & S_IXUSR) != 0 &&
                          psl != NULL && lstat(pdir, &pst) == 0 && S_ISDIR(pst.st_mode) &&
                          (pst.st_uid == 0 || pst.st_uid == euid) &&
                          (pst.st_mode & (S_IWGRP | S_IWOTH)) == 0;
                if (!tok) { free(sc); free(dc); failf("history-meta: external hook symlink forbidden: %s", name); ok = 0; break; }
            }
        } else if (S_ISDIR(lst.st_mode)) {
            ok = snapshot_hooks_dir(sc, dc, wtree, gdir, cdir, budget, depth + 1);
        } else if (S_ISREG(lst.st_mode)) {
            int cfd = openat(rfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
            int cok = (cfd >= 0 && fstat(cfd, &st) == 0 && st.st_dev == lst.st_dev &&
                       st.st_ino == lst.st_ino && S_ISREG(st.st_mode))
                    ? copy_regular_file_fd(cfd, dc, INQ_MAX_FILE, budget) : 0;
            if (cfd >= 0) close(cfd);
            if (!cok) { failf("history: cannot snapshot hook: %s", name); ok = 0; }
        } else {
            failf("history: unexpected file type in git metadata: %s", name);
            ok = 0;
        }
        free(sc); free(dc);
        if (!ok) break;
    }
    closedir(dir);
    return ok;
}

static int snapshot_audit_subdir(const char *parent, const char *sub,
                                 const char *dst, int mode, size_t *budget)
{
    size_t pl = strlen(parent), sl = strlen(sub);
    char *src = malloc(pl + sl + 2u);
    if (!src) { failf("history-config: allocation failed"); return 0; }
    memcpy(src, parent, pl); src[pl] = '/';
    memcpy(src + pl + 1u, sub, sl + 1u);
    struct stat lst, st;
    if (lstat(src, &lst) != 0) {
        int ok = (errno == ENOENT);
        free(src);
        if (!ok) failf("history-config: cannot inspect %s", sub);
        return ok;
    }
    int fd = S_ISDIR(lst.st_mode)
           ? open(src, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    free(src);
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_dev != lst.st_dev ||
        st.st_ino != lst.st_ino || !S_ISDIR(st.st_mode)) {
        if (fd >= 0) close(fd);
        failf("history-config: invalid git internal file type: %s", sub);
        return 0;
    }
    return copy_meta_subtree_fd(fd, dst, 0, mode, budget);
}

static int write_shadow_config_and_snapshot(const char *shadow_dir,
                                            const char *wtree, const char *gdir,
                                            const char *cdir,
                                            const struct cfg_snapshot *cfg,
                                            char out_sgitdir[PATH_MAX])
{
    size_t sl = strlen(shadow_dir);
    const char *wt_name = NULL;
    if (cdir[0] && strcmp(cdir, gdir) != 0) {
        size_t cl = strlen(cdir);
        if (strncmp(gdir, cdir, cl) == 0 && strncmp(gdir + cl, "/worktrees/", 11u) == 0 &&
            gdir[cl + 11u] != '\0' && strchr(gdir + cl + 11u, '/') == NULL)
            wt_name = gdir + cl + 11u;
    }
    if (wt_name) {
        int wn = snprintf(out_sgitdir, PATH_MAX, "%s/worktrees/%s", shadow_dir, wt_name);
        if (wn <= 0 || (size_t)wn >= PATH_MAX) { failf("history-config: path too long"); return 0; }
    } else {
        memcpy(out_sgitdir, shadow_dir, sl + 1u);
    }
    char synth[256];
    int ver = (cfg->is_reftable || cfg->is_sha256) ? 1 : 0;
    int n = snprintf(synth, sizeof synth,
                     "[core]\n\trepositoryformatversion = %d\n\tfilemode = true\n\tbare = false\n%s%s%s",
                     ver,
                     ver ? "[extensions]\n" : "",
                     cfg->is_reftable ? "\trefStorage = reftable\n" : "",
                     cfg->is_sha256 ? "\tobjectFormat = sha256\n" : "");
    if (n <= 0 || (size_t)n >= sizeof synth) {
        failf("history-config: cannot build shadow config");
        return 0;
    }
    char *scfg = malloc(sl + 9u);
    if (!scfg) {
        failf("history-config: allocation failed");
        return 0;
    }
    memcpy(scfg, shadow_dir, sl);
    memcpy(scfg + sl, "/config", 8u);
    int wc = write_all_0600(scfg, (const unsigned char *)synth, (size_t)n);
    free(scfg);
    if (!wc) {
        failf("history-config: cannot write shadow config");
        return 0;
    }
    size_t budget = 128u * 1024u * 1024u;
    char *adir = malloc(sl + 24u);
    if (!adir) { failf("history-config: allocation failed"); return 0; }
    snprintf(adir, sl + 24u, "%s/.audit", shadow_dir);
    if (mkdir(adir, 0700) != 0 && errno != EEXIST) {
        free(adir);
        failf("history-config: cannot create audit directory");
        return 0;
    }
    const char *dirs[2] = { cdir[0] && strcmp(cdir, gdir) != 0 ? cdir : NULL, gdir };
    for (size_t i = 0; i < 2u; ++i) {
        if (!dirs[i]) continue;
        struct stat lst, st;
        if (lstat(dirs[i], &lst) != 0 || !S_ISDIR(lst.st_mode)) {
            free(adir); failf("history-config: invalid git directory"); return 0;
        }
        int fd = open(dirs[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0 || fstat(fd, &st) != 0 || st.st_dev != lst.st_dev ||
            st.st_ino != lst.st_ino || !S_ISDIR(st.st_mode)) {
            if (fd >= 0) close(fd);
            free(adir); failf("history-config: git directory changed during snapshot"); return 0;
        }
        if (i == 0 || !wt_name) {
            if (!copy_meta_subtree_fd(fd, shadow_dir, 0, 1, &budget)) { free(adir); return 0; }
        } else {
            close(fd);
        }
        size_t ddl = strlen(dirs[i]);
        char *hsrc = malloc(ddl + 8u);
        if (!hsrc) { free(adir); failf("history-config: allocation failed"); return 0; }
        memcpy(hsrc, dirs[i], ddl); memcpy(hsrc + ddl, "/hooks", 7u);
        snprintf(adir, sl + 24u, "%s/.audit/%c_hooks", shadow_dir, i == 0 ? 'c' : 'g');
        int hok = snapshot_hooks_dir(hsrc, adir, wtree, gdir, cdir, &budget, 0);
        free(hsrc);
        if (!hok) { free(adir); return 0; }
        snprintf(adir, sl + 24u, "%s/.audit/%c_info", shadow_dir, i == 0 ? 'c' : 'g');
        if (!snapshot_audit_subdir(dirs[i], "info", adir, 4, &budget)) { free(adir); return 0; }
    }
    free(adir);
    if (wt_name) {
        size_t sgl = strlen(out_sgitdir), wl = strlen(wtree);
        char *wmeta = malloc(sgl + 12u), *gline = malloc(wl + 8u);
        if (!wmeta || !gline) { free(wmeta); free(gline); failf("history-config: allocation failed"); return 0; }
        snprintf(wmeta, sgl + 12u, "%s/commondir", out_sgitdir);
        int wok = write_all_0600(wmeta, (const unsigned char *)"../..\n", 6u);
        if (wok) {
            snprintf(wmeta, sgl + 12u, "%s/gitdir", out_sgitdir);
            snprintf(gline, wl + 8u, "%s/.git\n", wtree);
            wok = write_all_0600(wmeta, (const unsigned char *)gline, wl + 6u);
        }
        free(wmeta); free(gline);
        if (!wok) { failf("history-config: cannot build shadow worktree metadata"); return 0; }
    }
    const char *obj_base = cdir[0] ? cdir : gdir;
    size_t ol = strlen(obj_base), gl = strlen(gdir), sgl = strlen(out_sgitdir);
    char *src_obj = malloc(ol + 9u), *dst_obj = malloc(sl + 9u);
    char *src_idx = malloc(gl + 7u), *dst_idx = malloc(sgl + 7u);
    if (!src_obj || !dst_obj || !src_idx || !dst_idx) {
        free(src_obj); free(dst_obj); free(src_idx); free(dst_idx);
        failf("history-config: allocation failed");
        return 0;
    }
    memcpy(src_obj, obj_base, ol); memcpy(src_obj + ol, "/objects", 9u);
    memcpy(dst_obj, shadow_dir, sl); memcpy(dst_obj + sl, "/objects", 9u);
    memcpy(src_idx, gdir, gl); memcpy(src_idx + gl, "/index", 7u);
    memcpy(dst_idx, out_sgitdir, sgl); memcpy(dst_idx + sgl, "/index", 7u);
    struct stat olst, ost;
    int obj_ok = (lstat(src_obj, &olst) == 0 && S_ISDIR(olst.st_mode));
    int ofd = obj_ok ? open(src_obj, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    if (!obj_ok || ofd < 0 || fstat(ofd, &ost) != 0 ||
        ost.st_dev != olst.st_dev || ost.st_ino != olst.st_ino || !S_ISDIR(ost.st_mode)) {
        if (ofd >= 0) close(ofd);
        free(src_obj); free(dst_obj); free(src_idx); free(dst_idx);
        failf("history-config: cannot snapshot objects directory");
        return 0;
    }
    free(src_obj);
    int copy_obj_ok = copy_meta_subtree_fd(ofd, dst_obj, 0, 2, &budget);
    free(dst_obj);
    if (!copy_obj_ok) {
        free(src_idx); free(dst_idx);
        return 0;
    }
    struct stat ilst, ist;
    if (lstat(src_idx, &ilst) == 0) {
        if (!S_ISREG(ilst.st_mode)) {
            free(src_idx); free(dst_idx);
            failf("history-config: invalid git internal file type: index");
            return 0;
        }
        int ifd = open(src_idx, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (ifd < 0 || fstat(ifd, &ist) != 0 || ist.st_dev != ilst.st_dev ||
            ist.st_ino != ilst.st_ino || !S_ISREG(ist.st_mode)) {
            if (ifd >= 0) close(ifd);
            free(src_idx); free(dst_idx);
            failf("history-config: git index changed during snapshot");
            return 0;
        }
        int idx_ok = copy_regular_file_fd(ifd, dst_idx, INQ_MAX_LIST, &budget);
        close(ifd);
        free(src_idx); free(dst_idx);
        if (!idx_ok) {
            failf("history-config: cannot snapshot git index");
            return 0;
        }
    } else if (errno == ENOENT) {
        free(src_idx); free(dst_idx);
    } else {
        free(src_idx); free(dst_idx);
        failf("history-config: cannot inspect index");
        return 0;
    }
    return 1;
}

static int validate_objects_dir(int dir_fd, int depth)
{
    if (depth >= 16) {
        failf("history-config: objects directory too deep");
        close(dir_fd);
        return 0;
    }
    DIR *dir = fdopendir(dir_fd);
    if (!dir) {
        failf("history-config: cannot open objects directory");
        close(dir_fd);
        return 0;
    }
    int dfd = dirfd(dir);
    int ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno != 0) {
                failf("history-config: cannot read objects directory");
                ok = 0;
            }
            break;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        struct stat lst;
        if (fstatat(dfd, ent->d_name, &lst, AT_SYMLINK_NOFOLLOW) != 0) {
            failf("history-config: cannot stat objects entry");
            ok = 0;
            break;
        }
        if (S_ISLNK(lst.st_mode)) {
            failf("history-config: symlink forbidden in objects");
            ok = 0;
            break;
        }
        if (!S_ISDIR(lst.st_mode) && !S_ISREG(lst.st_mode)) {
            failf("history-config: non-regular file in objects");
            ok = 0;
            break;
        }
        if (S_ISDIR(lst.st_mode)) {
            int cfd = openat(dfd, ent->d_name,
                             O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
            struct stat st;
            if (cfd < 0 || fstat(cfd, &st) != 0 || st.st_dev != lst.st_dev ||
                st.st_ino != lst.st_ino || !S_ISDIR(st.st_mode)) {
                if (cfd >= 0) close(cfd);
                failf("history-config: invalid objects subdirectory");
                ok = 0;
                break;
            }
            if (!validate_objects_dir(cfd, depth + 1)) {
                ok = 0;
                break;
            }
        }
    }
    closedir(dir);
    return ok;
}

static int preflight_git_internals(const char *dir)
{
    size_t dl = strlen(dir);
    static const char *const alts[] = {
        "objects/info/alternates",
        "objects/info/http-alternates",
        "shallow",
        "info/grafts"
    };
    static const struct { const char *rel; int want_dir; } meta[] = {
        { "objects", 1 },
        { "objects/info", 1 },
        { "HEAD", 0 },
        { "index", 0 }
    };
    for (size_t i = 0; i < sizeof meta / sizeof meta[0]; ++i) {
        size_t rl = strlen(meta[i].rel);
        char *p = malloc(dl + rl + 2u);
        if (!p) {
            failf("history-config: allocation failed");
            return 0;
        }
        memcpy(p, dir, dl);
        p[dl] = '/';
        memcpy(p + dl + 1u, meta[i].rel, rl + 1u);
        struct stat st;
        int rc = lstat(p, &st);
        free(p);
        if (rc == 0) {
            int type_ok = meta[i].want_dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode);
            if (!type_ok) {
                failf("history-config: invalid git internal file type: %s", meta[i].rel);
                return 0;
            }
        } else if (errno != ENOENT) {
            failf("history-config: cannot inspect %s", meta[i].rel);
            return 0;
        }
    }
    for (size_t i = 0; i < sizeof alts / sizeof alts[0]; ++i) {
        size_t al = strlen(alts[i]);
        char *p = malloc(dl + al + 2u);
        if (!p) {
            failf("history-config: allocation failed");
            return 0;
        }
        memcpy(p, dir, dl);
        p[dl] = '/';
        memcpy(p + dl + 1u, alts[i], al + 1u);
        struct stat st;
        int rc = lstat(p, &st);
        free(p);
        if (rc == 0 || errno != ENOENT) {
            failf("%s", i < 2 ? "history-config: git object alternates forbidden"
                              : "history: shallow or grafted repository metadata forbidden");
            return 0;
        }
    }
    char *obj = malloc(dl + 10u);
    if (!obj) {
        failf("history-config: allocation failed");
        return 0;
    }
    memcpy(obj, dir, dl);
    memcpy(obj + dl, "/objects", 9u);
    struct stat olst;
    if (lstat(obj, &olst) == 0) {
        int ofd = open(obj, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat ost;
        if (ofd < 0 || fstat(ofd, &ost) != 0 || ost.st_dev != olst.st_dev ||
            ost.st_ino != olst.st_ino || !S_ISDIR(ost.st_mode)) {
            if (ofd >= 0) close(ofd);
            free(obj);
            failf("history-config: invalid git internal file type: objects");
            return 0;
        }
        free(obj);
        return validate_objects_dir(ofd, 0);
    }
    free(obj);
    return 1;
}

static int is_valid_linked_worktree_gitdir(const char *wtree, const char *gdir,
                                           const char *cdir)
{
    if (!cdir[0] || strcmp(cdir, gdir) == 0)
        return 0;
    size_t cl = strlen(cdir), wl = strlen(wtree), gl = strlen(gdir);
    if (strncmp(gdir, cdir, cl) != 0 || strncmp(gdir + cl, "/worktrees/", 11u) != 0)
        return 0;
    const char *wt = gdir + cl + 11u;
    if (*wt == '\0' || strchr(wt, '/') != NULL ||
        cl + 9u > PATH_MAX || wl + 6u > PATH_MAX || gl + 8u > PATH_MAX)
        return 0;
    char *chk = malloc(cl + 9u);
    if (!chk) return 0;
    struct stat st;
    snprintf(chk, cl + 9u, "%s/HEAD", cdir);
    int head_ok = (lstat(chk, &st) == 0 && S_ISREG(st.st_mode));
    snprintf(chk, cl + 9u, "%s/objects", cdir);
    int obj_ok = (lstat(chk, &st) == 0 && S_ISDIR(st.st_mode));
    free(chk);
    if (!head_ok || !obj_ok) return 0;
    char *gfile = malloc(gl + 8u);
    if (!gfile) return 0;
    snprintf(gfile, gl + 8u, "%s/gitdir", gdir);
    char gbuf[PATH_MAX];
    int grc = read_small_regular_file(gfile, gbuf, sizeof gbuf);
    free(gfile);
    if (grc != 1) return 0;
    size_t gbl = strlen(gbuf);
    while (gbl > 0 && (gbuf[gbl - 1] == '\n' || gbuf[gbl - 1] == '\r'))
        gbuf[--gbl] = '\0';
    if (gbl == 0) return 0;
    char back_real[PATH_MAX], expect[PATH_MAX];
    if (gbuf[0] == '/') {
        if (!realpath(gbuf, back_real)) return 0;
    } else {
        char *joined = malloc(gl + gbl + 2u);
        if (!joined) return 0;
        snprintf(joined, gl + gbl + 2u, "%s/%s", gdir, gbuf);
        char *ok = realpath(joined, back_real);
        free(joined);
        if (!ok) return 0;
    }
    snprintf(expect, sizeof expect, "%s/.git", wtree);
    return strcmp(back_real, expect) == 0;
}

static int preflight_resolved_gitdir(const char *wtree, const char *gdir,
                                     const char *shadow_dir,
                                     char out_gdir[PATH_MAX],
                                     char out_cdir[PATH_MAX],
                                     char out_wtree[PATH_MAX],
                                     char out_sgitdir[PATH_MAX],
                                     struct cfg_snapshot *cfg)
{
    out_cdir[0] = '\0';
    size_t gl = strlen(gdir);
    char *cfile = malloc(gl + 12u);
    if (!cfile) { failf("history-config: allocation failed"); return 0; }
    memcpy(cfile, gdir, gl); memcpy(cfile + gl, "/commondir", 11u);
    char cbuf[PATH_MAX], cdir[PATH_MAX];
    int crc = read_small_regular_file(cfile, cbuf, sizeof cbuf);
    free(cfile);
    if (crc < 0) { failf("history-config: invalid commondir file"); return 0; }
    cdir[0] = '\0';
    if (crc == 1) {
        size_t cl = strlen(cbuf);
        while (cl > 0 && (cbuf[cl - 1] == '\n' || cbuf[cl - 1] == '\r')) cbuf[--cl] = '\0';
        if (!resolve_rel_dir(gdir, cbuf, cdir)) { failf("history-config: invalid commondir target"); return 0; }
    }
    if (path_is_within(gdir, wtree)) {
        if (cdir[0] && !path_is_within(cdir, wtree) &&
            !is_valid_linked_worktree_gitdir(wtree, gdir, cdir)) {
            failf("history-config: external git commondir outside checkout forbidden");
            return 0;
        }
    } else if (!is_valid_linked_worktree_gitdir(wtree, gdir, cdir)) {
        failf("history-config: external gitdir outside checkout forbidden");
        return 0;
    }
    int g_ext = (cdir[0] && strcmp(cdir, gdir) != 0) ? 0 : 1;
    if (!preflight_git_internals(gdir) || !preflight_config_pair(gdir, shadow_dir, cfg, g_ext))
        return 0;
    if (cdir[0] && strcmp(cdir, gdir) != 0 &&
        (!preflight_git_internals(cdir) || !preflight_config_pair(cdir, shadow_dir, cfg, 1)))
        return 0;
    if (cdir[0]) memcpy(out_cdir, cdir, strlen(cdir) + 1u);
    if (!preflight_worktree_configs(cdir[0] ? cdir : gdir, gdir, shadow_dir, cfg))
        return 0;
    if (!write_shadow_config_and_snapshot(shadow_dir, wtree, gdir, cdir, cfg, out_sgitdir))
        return 0;
    memcpy(out_gdir, gdir, gl + 1u);
    memcpy(out_wtree, wtree, strlen(wtree) + 1u);
    return 1;
}

static int preflight_git_config(const char *req_real,
                                const char *shadow_dir,
                                char out_gdir[PATH_MAX],
                                char out_cdir[PATH_MAX],
                                char out_wtree[PATH_MAX],
                                char out_sgitdir[PATH_MAX],
                                struct cfg_snapshot *cfg)
{
    char walk[PATH_MAX];
    memcpy(walk, req_real, strlen(req_real) + 1u);
    for (;;) {
        size_t wl = strlen(walk);
        if (wl + 6u <= PATH_MAX) {
            char dotgit[PATH_MAX + 8];
            struct stat gst;
            memcpy(dotgit, walk, wl);
            memcpy(dotgit + wl, "/.git", 6u);
            if (lstat(dotgit, &gst) == 0) {
                char wreal[PATH_MAX];
                if (!realpath(walk, wreal)) {
                    failf("history-config: cannot resolve checkout root");
                    return 0;
                }
                if (S_ISLNK(gst.st_mode)) {
                    failf("history-config: symlink .git forbidden");
                    return 0;
                } else if (S_ISDIR(gst.st_mode)) {
                    char headp[PATH_MAX + 16], gdir[PATH_MAX];
                    struct stat hst;
                    memcpy(headp, dotgit, wl + 5u);
                    memcpy(headp + wl + 5u, "/HEAD", 6u);
                    if (lstat(headp, &hst) == 0) {
                        if (!realpath(dotgit, gdir)) {
                            failf("history-config: cannot resolve .git directory");
                            return 0;
                        }
                        return preflight_resolved_gitdir(wreal, gdir, shadow_dir,
                                                         out_gdir, out_cdir, out_wtree,
                                                         out_sgitdir, cfg);
                    }
                    if (errno != ENOENT) {
                        failf("history-config: cannot inspect .git/HEAD");
                        return 0;
                    }
                    if (!preflight_config_pair(dotgit, shadow_dir, cfg, 0))
                        return 0;
                } else if (S_ISREG(gst.st_mode)) {
                    char ptr[PATH_MAX + 16], gdir[PATH_MAX];
                    if (read_small_regular_file(dotgit, ptr, sizeof ptr) != 1 ||
                        memcmp(ptr, "gitdir:", 7u) != 0) {
                        failf("history-config: invalid .git pointer file");
                        return 0;
                    }
                    char *t = ptr + 7;
                    while (*t == ' ' || *t == '\t') ++t;
                    size_t tl = strlen(t);
                    while (tl > 0 && (t[tl - 1] == '\n' || t[tl - 1] == '\r'))
                        t[--tl] = '\0';
                    if (!resolve_rel_dir(wreal, t, gdir)) {
                        failf("history-config: invalid gitdir target");
                        return 0;
                    }
                    return preflight_resolved_gitdir(wreal, gdir, shadow_dir,
                                                     out_gdir, out_cdir, out_wtree,
                                                     out_sgitdir, cfg);
                } else {
                    failf("history-config: unexpected .git file type");
                    return 0;
                }
            } else if (errno != ENOENT) {
                failf("history-config: cannot inspect .git");
                return 0;
            }
        }
        char *sl = strrchr(walk, '/');
        if (!sl || sl == walk) break;
        *sl = '\0';
    }
    failf("not inside a Git worktree");
    return 0;
}

static void scan_meta_dir_items(const char *base_dir, int include_wt_cfg)
{
    static const struct { const char *lbl; const char *rel; } meta_items[] = {
        { "history-meta", "HEAD" },
        { "history-meta", "FETCH_HEAD" },
        { "history-meta", "ORIG_HEAD" },
        { "history-meta", "AUTO_MERGE" },
        { "history-meta", "MERGE_HEAD" },
        { "history-meta", "MERGE_MSG" },
        { "history-meta", "CHERRY_PICK_HEAD" },
        { "history-meta", "REVERT_HEAD" },
        { "history-meta", "SQUASH_MSG" },
        { "history-meta", "COMMIT_EDITMSG" },
        { "history-meta", "TAG_EDITMSG" },
        { "history-meta", "BISECT_LOG" },
        { "history-meta", "BISECT_NAMES" },
        { "history-meta", "description" },
        { "history-meta", "rebase-merge" },
        { "history-meta", "rebase-apply" },
        { "history-meta", "sequencer" },
        { "history-meta", "rr-cache" },
        { "history-reflog", "logs" },
        { "history-ref", "refs" },
        { "history-ref", "packed-refs" }
    };
    size_t bl = strlen(base_dir);
    for (size_t i = 0; i < sizeof meta_items / sizeof meta_items[0]; ++i) {
        size_t rl = strlen(meta_items[i].rel);
        char *mp = malloc(bl + rl + 2u);
        if (!mp) { failf("%s: allocation failed", meta_items[i].lbl); break; }
        memcpy(mp, base_dir, bl); mp[bl] = '/';
        memcpy(mp + bl + 1u, meta_items[i].rel, rl + 1u);
        scan_git_meta_fs(meta_items[i].lbl, meta_items[i].rel, mp);
        free(mp);
    }
    if (include_wt_cfg) {
        char *wp = malloc(bl + 18u);
        if (!wp) { failf("history-config: allocation failed"); return; }
        memcpy(wp, base_dir, bl);
        memcpy(wp + bl, "/config.worktree", 17u);
        scan_git_meta_fs("history-config", "config.worktree", wp);
        free(wp);
    }
}

static void scan_head(const char *shadow_dir, const struct cfg_snapshot *cfg)
{
    check_not_shallow_or_grafted();
    static const char *const tree_probe[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "rev-parse", "--verify", "--quiet", "HEAD^{tree}", NULL
    };
    static const char *const sym_probe[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "symbolic-ref", "--quiet", "HEAD", NULL
    };
    unsigned char *probe = NULL;
    size_t probe_len = 0;
    int has_head = (run_git(tree_probe, 128, &probe, &probe_len) == 0);
    free(probe);
    probe = NULL;
    probe_len = 0;
    if (has_head) {
        if (run_git(sym_probe, PATH_MAX, &probe, &probe_len) == 0 && probe &&
            probe_len > 1 && probe[probe_len - 1] == '\n' && !memchr(probe, '\0', probe_len)) {
            probe[probe_len - 1] = '\0';
            scan_ref_text("head-ref", (const char *)probe);
        }
        free(probe);
        probe = NULL;
        probe_len = 0;
    } else {
        if (run_git(sym_probe, PATH_MAX, &probe, &probe_len) != 0 || !probe ||
            probe_len < 13 || memcmp(probe, "refs/heads/", 11) != 0 ||
            probe[probe_len - 1] != '\n' || memchr(probe, '\0', probe_len)) {
            free(probe);
            failf("head: invalid or broken HEAD reference");
            goto scan_history;
        }
        probe[probe_len - 1] = '\0';
        scan_ref_text("head-ref", (const char *)probe);
        const char *path_args[] = {
            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
            "rev-parse", "--git-path", (const char *)probe, NULL
        };
        const char *ref_args[] = {
            "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
            "for-each-ref", "--format=%(refname)", (const char *)probe, NULL
        };
        unsigned char *gp = NULL, *refs = NULL;
        size_t gp_len = 0, refs_len = 0;
        int gprc = run_git(path_args, PATH_MAX, &gp, &gp_len);
        int rrc = run_git(ref_args, PATH_MAX, &refs, &refs_len);
        free(probe);
        int broken = (gprc != 0 || !gp || gp_len < 2 || gp[gp_len - 1] != '\n' ||
                      memchr(gp, '\0', gp_len) != NULL || rrc != 0 || refs_len != 0);
        if (!broken) {
            gp[gp_len - 1] = '\0';
            struct stat st;
            if (lstat((const char *)gp, &st) == 0 || errno != ENOENT)
                broken = 1;
        }
        free(gp);
        free(refs);
        if (broken)
            failf("head: broken HEAD branch reference");
    }
scan_history:;
    struct oid_set seen_blobs = {0};
    struct oid_set seen_commits = {0};
    struct oid_set seen_trees = {0};
    if (has_head)
        scan_tree_commit("head", "HEAD", &seen_blobs, &seen_trees);
    scan_commit_reachable(NULL, 1, has_head, &seen_blobs, &seen_commits, &seen_trees);
    scan_refs_metadata(&seen_blobs, &seen_commits, &seen_trees);
    scan_all_stored_objects(&seen_blobs, &seen_commits, &seen_trees);
    scan_reflog_entries(has_head);
    for (size_t i = 0; i < cfg->count; ++i) {
        inspect_buffer("history-config", cfg->names[i],
                       cfg->raw[i], cfg->raw_len[i]);
        scan_text_chunks("history-config", cfg->names[i],
                         cfg->parsed[i], cfg->parsed_len[i]);
    }
    {
        size_t sdl = strlen(shadow_dir);
        scan_meta_dir_items(shadow_dir, 0);
        char *ap = malloc(sdl + 12u);
        if (!ap) {
            failf("history-meta: allocation failed");
        } else {
            memcpy(ap, shadow_dir, sdl);
            memcpy(ap + sdl, "/.audit", 8u);
            scan_git_meta_fs("history-meta", ".audit", ap);
            free(ap);
        }
        char *wtp = malloc(sdl + 12u);
        if (!wtp) {
            failf("history-meta: allocation failed");
        } else {
            memcpy(wtp, shadow_dir, sdl);
            memcpy(wtp + sdl, "/worktrees", 11u);
            struct stat wlst, wst;
            if (lstat(wtp, &wlst) == 0) {
                int wfd = S_ISDIR(wlst.st_mode)
                        ? open(wtp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
                DIR *wdir = (wfd >= 0 && fstat(wfd, &wst) == 0 && wst.st_dev == wlst.st_dev &&
                             wst.st_ino == wlst.st_ino && S_ISDIR(wst.st_mode))
                          ? fdopendir(wfd) : NULL;
                if (!wdir) {
                    if (wfd >= 0) close(wfd);
                    failf("history-meta: invalid worktrees directory");
                } else {
                    int dfd = dirfd(wdir);
                    for (;;) {
                        errno = 0;
                        struct dirent *ent = readdir(wdir);
                        if (!ent) {
                            if (errno != 0) failf("history-meta: cannot read worktrees directory");
                            break;
                        }
                        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
                            continue;
                        scan_ref_text("history-meta", ent->d_name);
                        struct stat elst;
                        if (fstatat(dfd, ent->d_name, &elst, AT_SYMLINK_NOFOLLOW) != 0 ||
                            !S_ISDIR(elst.st_mode)) {
                            failf("history-meta: invalid worktree metadata entry: %s", ent->d_name);
                            continue;
                        }
                        size_t el = strlen(ent->d_name);
                        char *wsub = malloc(sdl + el + 13u);
                        if (!wsub) { failf("history-meta: allocation failed"); break; }
                        snprintf(wsub, sdl + el + 13u, "%s/worktrees/%s", shadow_dir, ent->d_name);
                        scan_meta_dir_items(wsub, 1);
                        free(wsub);
                    }
                    closedir(wdir);
                }
            } else if (errno != ENOENT) {
                failf("history-meta: cannot inspect worktrees");
            }
            free(wtp);
        }
    }
    oid_set_free(&seen_blobs);
    oid_set_free(&seen_commits);
    oid_set_free(&seen_trees);
}

static void scan_untracked(void)
{
    static const char *const args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "ls-files", "-z", "--others", "--", NULL
    };
    unsigned char *list = NULL;
    size_t len = 0;
    if (run_git(args, INQ_MAX_LIST, &list, &len) != 0 || !list) {
        failf("worktree: git ls-files failed");
        free(list);
        return;
    }

    const char *path = (const char *)list;
    const char *end = path + len;
    while (path < end) {
        const char *nul = memchr(path, '\0', (size_t)(end - path));
        if (!nul || nul == path) {
            failf("worktree: malformed ls-files entry");
            break;
        }
        check_sensitive_path("worktree", path);
        check_extension("worktree", path);
        inspect_worktree(path, 1);
        path = nul + 1;
    }
    free(list);
}

int main(int argc, char **argv)
{
    const char *root = NULL;
    const char *inside_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "rev-parse", "--is-inside-work-tree", NULL
    };
    const char *top_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "rev-parse", "--show-toplevel", NULL
    };
    const char *gdir_args[] = {
        "git", "--no-replace-objects", "-c", "core.fsmonitor=false",
        "rev-parse", "--absolute-git-dir", NULL
    };
    const char *dec_pat =
        "(^|[^[:alnum:]_])(F" "UN_[[:xdigit:]]{6,}|D" "AT_00[[:xdigit:]]+|"
        "undef" "ined[1248]|__this" "call|(sub|byte|word|dword|qword|unk|loc|off)"
        "_[[:xdigit:]]{4,})([^[:alnum:]_]|$)";
    const char *asm_pat =
        "(^|[[:blank:]])(0x)?[[:xdigit:]]{6,16}:?[[:blank:]]+"
        "([[:xdigit:]]{2}[[:blank:]]+)*"
        "(mov|push|pop|call|jmp|jne|je|jz|jnz|lea|add|sub|xor|test|cmp|ret|retn|int3|nop)"
        "[bwlq]?([^[:alnum:]_]|$)";
    const int regex_flags = REG_EXTENDED | REG_NOSUB | REG_NEWLINE;
    unsigned char *inside = NULL;
    unsigned char *toplevel = NULL;
    unsigned char *git_dir = NULL;
    unsigned char *git_dir2 = NULL;
    size_t inside_len = 0;
    size_t top_len = 0;
    size_t git_dir_len = 0;
    size_t git_dir2_len = 0;
    char shadow_dir[PATH_MAX], shadow_gdir[PATH_MAX], tmp_root[PATH_MAX];
    char pre_gdir[PATH_MAX], pre_cdir[PATH_MAX], pre_wtree[PATH_MAX];
    struct cfg_snapshot cfg;
    int have_re = 0;
    shadow_dir[0] = '\0';
    memset(&cfg, 0, sizeof cfg);

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (arg[0] == '-') {
            failf("unknown option: %s", arg);
            goto done;
        } else if (root) {
            failf("unexpected positional argument: %s", arg);
            goto done;
        } else {
            root = arg;
        }
    }
    if (!root)
        root = ".";

    static const char *const git_overrides[] = {
        "GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY",
        "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_COMMON_DIR", "GIT_NAMESPACE",
        "GIT_CONFIG", "GIT_CONFIG_GLOBAL", "GIT_CONFIG_SYSTEM",
        "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT", "GIT_REPLACE_REF_BASE",
        "GIT_GRAFT_FILE", "GIT_SHALLOW_FILE", "GIT_EXEC_PATH",
        "GIT_EXTERNAL_DIFF", "GIT_TEMPLATE_DIR"
    };
    for (size_t i = 0; i < sizeof git_overrides / sizeof git_overrides[0]; ++i) {
        if (unsetenv(git_overrides[i]) != 0) {
            failf("cannot clear %s: %s", git_overrides[i], strerror(errno));
            goto done;
        }
    }
    if (setenv("GIT_NO_REPLACE_OBJECTS", "1", 1) != 0 ||
        setenv("GIT_NO_LAZY_FETCH", "1", 1) != 0 ||
        setenv("GIT_ALLOW_PROTOCOL", "", 1) != 0 ||
        setenv("GIT_CONFIG_NOSYSTEM", "1", 1) != 0 ||
        setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1) != 0 ||
        setenv("LC_ALL", "C", 1) != 0) {
        failf("cannot set environment: %s", strerror(errno));
        goto done;
    }
    if (chdir(root) != 0) {
        failf("cannot enter %s: %s", root, strerror(errno));
        goto done;
    }
    char req_real[PATH_MAX], top_real[PATH_MAX];
    if (!getcwd(req_real, sizeof req_real) || strcmp(req_real, "/") == 0) {
        failf("cannot resolve requested directory");
        goto done;
    }
    char repo_bound[PATH_MAX], walk[PATH_MAX];
    memcpy(repo_bound, req_real, strlen(req_real) + 1);
    memcpy(walk, req_real, strlen(req_real) + 1);
    for (;;) {
        size_t wlen = strlen(walk);
        if (wlen + 6 <= PATH_MAX) {
            char dotgit[PATH_MAX + 8];
            struct stat gst;
            memcpy(dotgit, walk, wlen);
            memcpy(dotgit + wlen, "/.git", 6);
            if (lstat(dotgit, &gst) == 0)
                memcpy(repo_bound, walk, wlen + 1);
        }
        char *sl = strrchr(walk, '/');
        if (!sl || sl == walk) break;
        *sl = '\0';
    }
    if (!resolve_git_bin(req_real, repo_bound)) {
        failf("cannot locate git executable");
        goto done;
    }
    if (!pick_safe_tmp_root(repo_bound, tmp_root)) {
        failf("cannot locate safe temporary directory");
        goto done;
    }
    size_t tr_len = strlen(tmp_root);
    if (tr_len + 16u >= sizeof shadow_dir) {
        failf("temporary directory path too long");
        goto done;
    }
    memcpy(shadow_dir, tmp_root, tr_len);
    memcpy(shadow_dir + tr_len, "/inq-git-XXXXXX", 16u);
    if (!mkdtemp(shadow_dir)) {
        shadow_dir[0] = '\0';
        failf("cannot create shadow git directory");
        goto done;
    }
    if (regcomp(&g_dec_re, dec_pat, regex_flags) != 0) {
        failf("cannot compile decompiler regex");
        goto done;
    }
    if (regcomp(&g_asm_re, asm_pat, regex_flags) != 0) {
        failf("cannot compile assembly regex");
        regfree(&g_dec_re);
        goto done;
    }
    have_re = 1;
    if (!preflight_git_config(req_real, shadow_dir, pre_gdir, pre_cdir, pre_wtree, shadow_gdir, &cfg))
        goto done;
    if (path_is_within(g_git_bin, pre_gdir) ||
        (pre_cdir[0] && path_is_within(g_git_bin, pre_cdir)) ||
        path_is_within(shadow_dir, pre_gdir) ||
        (pre_cdir[0] && path_is_within(shadow_dir, pre_cdir))) {
        failf("git executable or shadow directory conflicts with repository metadata");
        goto done;
    }
    if (setenv("GIT_DIR", shadow_gdir, 1) != 0 ||
        setenv("GIT_WORK_TREE", pre_wtree, 1) != 0) {
        failf("cannot pin Git environment: %s", strerror(errno));
        goto done;
    }
    run_git(inside_args, 64, &inside, &inside_len);
    if (!inside || inside_len != 5 || memcmp(inside, "true\n", 5) != 0) {
        failf("not inside a Git worktree: %s", root);
        goto done;
    }
    run_git(gdir_args, INQ_MAX_LIST, &git_dir, &git_dir_len);
    if (!git_dir || git_dir_len < 2 || git_dir[git_dir_len - 1] != '\n' ||
        memchr(git_dir, '\0', git_dir_len)) {
        failf("invalid Git metadata directory");
        goto done;
    }
    git_dir[git_dir_len - 1] = '\0';
    run_git(top_args, INQ_MAX_LIST, &toplevel, &top_len);
    if (!toplevel || top_len < 2 || toplevel[top_len - 1] != '\n' ||
        memchr(toplevel, '\0', top_len)) {
        failf("invalid Git worktree root");
        goto done;
    }
    toplevel[top_len - 1] = '\0';
    if (chdir((const char *)toplevel) != 0 || !getcwd(top_real, sizeof top_real)) {
        failf("cannot enter Git worktree root");
        goto done;
    }
    size_t trlen = strlen(top_real);
    int contains = (trlen == 1 && top_real[0] == '/') ||
                   (strncmp(req_real, top_real, trlen) == 0 &&
                    (req_real[trlen] == '\0' || req_real[trlen] == '/'));
    if (!contains) {
        failf("Git worktree root does not contain requested path");
        goto done;
    }
    run_git(gdir_args, INQ_MAX_LIST, &git_dir2, &git_dir2_len);
    if (!git_dir2 || git_dir2_len < 2 || git_dir2[git_dir2_len - 1] != '\n' ||
        memchr(git_dir2, '\0', git_dir2_len)) {
        failf("invalid Git metadata directory");
        goto done;
    }
    git_dir2[git_dir2_len - 1] = '\0';
    if (strcmp((const char *)git_dir, (const char *)git_dir2) != 0) {
        failf("Git repository changed after entering worktree");
        goto done;
    }
    char gdir_real[PATH_MAX];
    if (!realpath((const char *)git_dir, gdir_real) ||
        path_is_within(g_git_bin, top_real) ||
        path_is_within(g_git_bin, gdir_real)) {
        failf("git executable must be outside Git repository");
        goto done;
    }
    if (strcmp(top_real, pre_wtree) != 0 ||
        strcmp(gdir_real, shadow_gdir) != 0) {
        failf("Git repository layout mismatch or escapes checkout");
        goto done;
    }
    if (setenv("GIT_DIR", shadow_gdir, 1) != 0 ||
        setenv("GIT_WORK_TREE", top_real, 1) != 0) {
        failf("cannot pin Git environment: %s", strerror(errno));
        goto done;
    }
    scan_head(shadow_dir, &cfg);
    scan_index();
    scan_untracked();
    if (g_scanned == 0)
        failf("no files found; refusing an empty scan");

done:
    if (have_re) {
        regfree(&g_dec_re);
        regfree(&g_asm_re);
    }
    cfg_snapshot_free(&cfg);
    if (shadow_dir[0])
        rm_rf_path(shadow_dir);
    free(git_dir2);
    free(git_dir);
    free(toplevel);
    free(inside);
    free(g_git_bin);
    if (g_status != 0) {
        fputs("check-clean: FAILED\n", stderr);
        return 1;
    }
    fputs("check-clean: clean\n", stdout);
    return 0;
}
