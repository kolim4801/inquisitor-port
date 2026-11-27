/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/core.h"
#include "platform/platform.h"
#include "sim/sim.h"

static bool parse_tick_count(const char *s, uint64_t *out)
{
    if (!s || s[0] == '\0') return false;
    uint64_t v = 0u;
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (uint64_t)(s[i] - '0');
        if (v > UINT64_C(1000000)) return false;
    }
    *out = v;
    return true;
}

static bool parse_seed_u64(const char *s, uint64_t *out)
{
    if (!s || s[0] < '0' || s[0] > '9') return false;
    int base = 10;
    const char *p = s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        p = s + 2;
        if (*p == '\0') return false;
    }
    for (size_t i = 0u; p[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)p[i];
        bool ok = (c >= '0' && c <= '9') ||
                  (base == 16 && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
        if (!ok) return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, base);
    if (errno == ERANGE || !end || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

int main(int argc, char *argv[])
{
    if (argc == 1) {
        (void)inq_core_name();
        (void)inq_core_api_version();
        (void)inq_platform_name();
        (void)inq_platform_api_version();
        (void)inq_sim_name();
        (void)inq_sim_api_version();
        puts("inquisitorport 0.1.0");
        return 0;
    }
    if (argc == 2) {
        if (strcmp(argv[1], "--version") == 0) {
            puts("inquisitorport 0.1.0");
            return 0;
        }
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            puts("Usage: inquisitorport [--version|--help] "
                 "[--ticks <N>|--replay <N>] [--seed <u64>] [--settings <path>]");
            return 0;
        }
    }

    bool have_ticks = false, have_replay = false;
    uint64_t ticks = 0u, seed = 1u;
    const char *settings_path = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--ticks") == 0) {
            if (i + 1 >= argc || !parse_tick_count(argv[++i], &ticks)) {
                fputs("inquisitorport: invalid --ticks value\n", stderr);
                return 2;
            }
            have_ticks = true;
        } else if (strcmp(arg, "--replay") == 0) {
            if (i + 1 >= argc || !parse_tick_count(argv[++i], &ticks)) {
                fputs("inquisitorport: invalid --replay value\n", stderr);
                return 2;
            }
            have_replay = true;
        } else if (strcmp(arg, "--seed") == 0) {
            if (i + 1 >= argc || !parse_seed_u64(argv[++i], &seed)) {
                fputs("inquisitorport: invalid --seed value\n", stderr);
                return 2;
            }
        } else if (strcmp(arg, "--settings") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                fputs("inquisitorport: missing --settings path\n", stderr);
                return 2;
            }
            settings_path = argv[++i];
        } else {
            fputs("inquisitorport: unknown argument\n", stderr);
            return 2;
        }
    }

    if (have_ticks && have_replay) {
        fputs("inquisitorport: --ticks and --replay are mutually exclusive\n", stderr);
        return 2;
    }
    if (!have_ticks && !have_replay) {
        fputs("inquisitorport: expected --ticks or --replay\n", stderr);
        return 2;
    }

    struct inq_settings cfg;
    char err[128];
    if (settings_path) {
        if (!inq_settings_load_file(settings_path, &cfg, err, sizeof err)) {
            fprintf(stderr, "inquisitorport: settings error: %s\n", err);
            return 2;
        }
    } else {
        inq_settings_defaults(&cfg);
    }

    if (!inq_platform_init(true)) {
        fputs("inquisitorport: platform init failed\n", stderr);
        return 1;
    }
    uint64_t digest = 0u;
    if (have_replay) {
        if (!inq_sim_run_replay(seed, ticks, &digest)) {
            inq_platform_shutdown();
            return 1;
        }
    } else {
        struct inq_sim_state st;
        inq_sim_init(&st, seed);
        for (uint64_t t = 0u; t < ticks; ++t)
            inq_sim_step(&st);
        digest = inq_sim_digest(&st);
    }
    inq_platform_shutdown();

    printf("RESULT mode=%s ticks=%" PRIu64 " seed=0x%016" PRIx64
           " digest=0x%016" PRIx64 " res=%ux%u lang=%s\n",
           have_replay ? "replay" : "ticks",
           ticks, seed, digest, cfg.width, cfg.height,
           inq_lang_code(cfg.lang));
    return 0;
}
