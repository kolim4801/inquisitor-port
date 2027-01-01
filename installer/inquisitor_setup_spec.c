/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_SETUP_VERSION
#define INQ_SETUP_VERSION "1.0.7"
#endif

#include "gogsetup/gogsetup_wizard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static const char *const gog_ids[] = { "1207659095", NULL };
static const char *const folder_hints[] = { "Inquisitor", "Inquisitor (GOG)", NULL };
static const char *const gog_exe_prefixes[] = { "setup_inquisitor", NULL };

static const GogOptionSpec options[] = {
    { "lang", "Language", GOG_OPT_CHOICE, "auto",
      { "Auto", "EN", "CZ", "FR", "ES" }, { "auto", "en", "cz", "fr", "es" }, 5 },
    { "display_style", "Display Style", GOG_OPT_CHOICE, "hd",
      { "HD (CAS)", "xBR", "Linear", "Sharp", "Integer", "CRT", "CRT Curved", "xBR Curved" },
      { "hd", "xbr", "linear", "sharp", "integer", "crt", "crt-curved", "xbr-curved" }, 8 },
    { "borders", "Borders", GOG_OPT_CHOICE, "art",
      { "Gothic Art", "Touch", "Off" }, { "art", "touch", "off" }, 3 },
    { "window_mode", "Window Mode", GOG_OPT_CHOICE, "fullscreen",
      { "Fullscreen", "1280x720", "1024x768", "800x600" },
      { "fullscreen", "1280x720", "1024x768", "800x600" }, 4 },
    { "enhanced_gfx", "HD-2D Lighting (uncheck for original colours)", GOG_OPT_BOOL, "true", { NULL }, { NULL }, 0 },
    { "vsync", "Enable VSync", GOG_OPT_BOOL, "true", { NULL }, { NULL }, 0 },
    { "smooth_camera", "Smooth Camera Movement", GOG_OPT_BOOL, "true", { NULL }, { NULL }, 0 },
    { "eternal", "Launch in Eternal Inquisition Mode (L6 endless endgame)", GOG_OPT_BOOL, "false", { NULL }, { NULL }, 0 }
};

static bool resolve_data_dir(const char *cand, char *out, size_t cap)
{
    static const char *const dirs[] = { "", "GameData", "app/GameData", "app" };
    static const char *const files[] = { "01_data.dat", "01_levels.dat", "01_img_ui.dat" };
    char dir[GOG_MAX_PATH], found[GOG_MAX_PATH];
    size_t i, j;
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        if (dirs[i][0] == '\0') {
            if (!gog_canonical_dir(cand, dir, sizeof dir)) continue;
        } else {
            if (!gog_ci_find(cand, dirs[i], found, sizeof found) ||
                !gog_canonical_dir(found, dir, sizeof dir)) continue;
        }
        for (j = 0; j < sizeof files / sizeof files[0]; ++j) {
            if (!gog_ci_find(dir, files[j], found, sizeof found) || !gog_is_file(found)) break;
        }
        if (j == sizeof files / sizeof files[0]) return gog_canonical_dir(dir, out, cap);
    }
    return false;
}

static const char *resolve_lang(const char *data_dir, const char *val)
{
    char found[GOG_MAX_PATH];
    if (val && strcmp(val, "auto") != 0) {
        if (strcmp(val, "cz") == 0) return "cz";
        if (strcmp(val, "fr") == 0) return "fr";
        if (strcmp(val, "es") == 0) return "es";
        return "en";
    }
    if (gog_ci_find(data_dir, "03_cz.dat", found, sizeof found) && gog_is_file(found)) return "cz";
    if (gog_ci_find(data_dir, "03_fr.dat", found, sizeof found) && gog_is_file(found)) return "fr";
    if (gog_ci_find(data_dir, "03_es.dat", found, sizeof found) && gog_is_file(found)) return "es";
    return "en";
}

static const char *choice(const GogLauncherConfig *cfg, const char *key, const char *fallback,
                          const char *const *values, size_t count)
{
    const char *v = gog_cfg_get(cfg, key);
    size_t i;
    if (v) for (i = 0; i < count; ++i) if (strcmp(v, values[i]) == 0) return values[i];
    return fallback;
}

static const char *bool_text(bool value) { return value ? "true" : "false"; }

static bool ini_equal(const char *text, size_t len, const char *name)
{
    size_t i;
    if (strlen(name) != len) return false;
    for (i = 0; i < len; ++i)
        if (tolower((unsigned char)text[i]) != (unsigned char)name[i]) return false;
    return true;
}

/* Merge the managed lines from the template into an existing settings file. */
static bool merge_settings(const char *path, const char *defaults)
{
    static const char *const keys[] = { "width", "height", "fullscreen", "vsync",
        "smooth_camera", "display_filter", "enhanced_gfx", "crt_scanlines",
        "curved_screen", "borders", "language" };
    enum { INQ_INI_MAX = 65536, INQ_INI_OUT_MAX = 131072 };
    char *input = NULL, *output = NULL;
    const char *values[11];
    size_t lengths[11], used = 0, len, pos = 0, i;
    unsigned seen = 0, sections = 0;
    int section = 0;
    bool ok = false;
    FILE *f = fopen(path, "rb");
    if (!f) return gog_write_file_atomic(path, defaults, strlen(defaults));
    input = malloc(INQ_INI_MAX + 1);
    output = malloc(INQ_INI_OUT_MAX);
    if (!input || !output) goto done;
    len = fread(input, 1, INQ_INI_MAX + 1, f);
    if (ferror(f) || len == INQ_INI_MAX + 1) goto done;
    if (fclose(f) != 0) { f = NULL; goto done; }
    f = NULL;
    for (i = 0; i < 11; ++i) {
        const char *p = defaults;
        size_t k = strlen(keys[i]);
        while (*p && !(strncmp(p, keys[i], k) == 0 && p[k] == '=')) {
            p = strchr(p, '\n');
            if (!p) goto done;
            ++p;
        }
        values[i] = p;
        lengths[i] = (size_t)(strchr(p, '\n') - p) + 1;
    }
#define APPEND(p, n) do { size_t count_ = (n); if (count_ > INQ_INI_OUT_MAX - used) goto done; memcpy(output + used, (p), count_); used += count_; } while (0)
#define MISSING(s) do { \
        for (i = ((s) == 1 ? 0u : 10u); i < ((s) == 1 ? 10u : 11u); ++i) \
            if (!(seen & (1u << i))) { \
                if (used && output[used - 1] != '\n') APPEND("\n", 1); \
                APPEND(values[i], lengths[i]); seen |= 1u << i; \
            } \
    } while (0)
    while (pos < len) {
        size_t end = pos, a, b, eq;
        while (end < len && input[end] != '\n') ++end;
        a = pos; b = end;
        while (a < b && isspace((unsigned char)input[a])) ++a;
        while (b > a && isspace((unsigned char)input[b - 1])) --b;
        if (b > a && input[a] == '[' && input[b - 1] == ']') {
            if (section) MISSING(section);
            section = 0;
            if (ini_equal(input + a, b - a, "[video]")) section = 1;
            if (ini_equal(input + a, b - a, "[locale]")) section = 2;
            if (section) sections |= 1u << section;
        } else if (section && a < b && input[a] != ';' && input[a] != '#') {
            eq = a;
            while (eq < b && input[eq] != '=') ++eq;
            if (eq < b) {
                size_t key_end = eq;
                while (key_end > a && isspace((unsigned char)input[key_end - 1])) --key_end;
                for (i = section == 1 ? 0u : 10u; i < (section == 1 ? 10u : 11u); ++i) {
                    if (ini_equal(input + a, key_end - a, keys[i])) break;
                }
                if (i < (section == 1 ? 10u : 11u)) {
                    APPEND(values[i], lengths[i]); seen |= 1u << i;
                    pos = end < len ? end + 1 : end;
                    continue;
                }
            }
        }
        APPEND(input + pos, end - pos + (end < len));
        pos = end < len ? end + 1 : end;
    }
    if (section) MISSING(section);
    for (section = 1; section <= 2; ++section) if (!(sections & (1u << section))) {
        if (used && output[used - 1] != '\n') APPEND("\n", 1);
        if (section == 1) APPEND("[video]\n", 8); else APPEND("[locale]\n", 9);
        MISSING(section);
    }
#undef MISSING
#undef APPEND
    ok = gog_write_file_atomic(path, output, used);
done:
    if (f) fclose(f);
    free(input);
    free(output);
    return ok;
}

static bool write_native_config(const char *prefix, const char *data_dir, const char *secondary_dir,
                                const GogLauncherConfig *cfg, char *err, size_t err_cap)
{
    static const char *const styles[] = { "hd", "xbr", "linear", "sharp", "integer", "crt", "crt-curved", "xbr-curved" };
    static const char *const borders[] = { "art", "touch", "off" };
    static const char *const modes[] = { "fullscreen", "1280x720", "1024x768", "800x600" };
    const char *style = choice(cfg, "display_style", "hd", styles, 8);
    const char *border = choice(cfg, "borders", "art", borders, 3);
    const char *mode = choice(cfg, "window_mode", "fullscreen", modes, 4);
    const char *filter = style;
    bool scanlines = false, curved = false, fullscreen = strcmp(mode, "fullscreen") == 0;
    unsigned int width = 800, height = 600;
    char path[GOG_MAX_PATH], buf[2048];
    int n;
    (void)secondary_dir;
    if (strcmp(style, "crt") == 0 || strcmp(style, "crt-curved") == 0) {
        filter = "sharp"; scanlines = true; curved = strcmp(style, "crt-curved") == 0;
    } else if (strcmp(style, "xbr-curved") == 0) {
        filter = "xbr"; scanlines = true; curved = true;
    }
    if (strcmp(mode, "1280x720") == 0) { width = 1280; height = 720; }
    else if (strcmp(mode, "1024x768") == 0) { width = 1024; height = 768; }
    n = snprintf(buf, sizeof buf,
        "[video]\nwidth=%u\nheight=%u\nfullscreen=%s\nvsync=%s\nsmooth_camera=%s\n"
        "renderer=auto\nbrightness=100\ndisplay_filter=%s\nenhanced_gfx=%s\n"
        "crt_scanlines=%s\ncurved_screen=%s\nstretch_fill=false\nborders=%s\n"
        "[qol]\ncamera_lookahead=false\nfloating_combat_text=true\ncombat_feedback_fx=true\n"
        "loot_labels=false\ncorner_minimap=false\n[locale]\nlanguage=%s\n"
        "[audio]\nmaster_volume=80\nmusic_volume=70\nsfx_volume=80\nambient_volume=100\n"
        "ambient_ogg_volume=100\nplayer_volume=100\nnpc_volume=100\nother_volume=100\nui_volume=100\n",
        width, height, bool_text(fullscreen), bool_text(gog_cfg_get_bool(cfg, "vsync", true)),
        bool_text(gog_cfg_get_bool(cfg, "smooth_camera", true)), filter,
        bool_text(gog_cfg_get_bool(cfg, "enhanced_gfx", true)), bool_text(scanlines),
        bool_text(curved), border, resolve_lang(data_dir, gog_cfg_get(cfg, "lang")));
    if (n < 0 || (size_t)n >= sizeof buf || !gog_path_join(path, sizeof path, prefix, "settings.ini") ||
        !merge_settings(path, buf)) {
        if (err && err_cap) (void)snprintf(err, err_cap, "Could not write settings.ini");
        return false;
    }
    return true;
}

static size_t build_launch_argv(const char *prefix, const char *engine_exe, const char *data_dir,
                                const char *secondary_dir, const GogLauncherConfig *cfg,
                                char *argv_buf, size_t argv_buf_cap, const char **argv_out, size_t argv_max)
{
    char settings[GOG_MAX_PATH];
    const char *args[11];
    size_t count = 0, used = 0, i;
    (void)secondary_dir;
    if (!argv_buf || !argv_out || !engine_exe || !data_dir ||
        !gog_path_join(settings, sizeof settings, prefix, "settings.ini")) return 0;
    args[count++] = engine_exe;
    args[count++] = "--interactive";
    args[count++] = "--gamedata";
    args[count++] = data_dir;
    args[count++] = "--menu";
    args[count++] = "--settings";
    args[count++] = settings;
    args[count++] = "--save-settings";
    args[count++] = "--lang";
    args[count++] = resolve_lang(data_dir, gog_cfg_get(cfg, "lang"));
    if (gog_cfg_get_bool(cfg, "eternal", false)) args[count++] = "--eternal";
    if (argv_max <= count) return 0;
    for (i = 0; i < count; ++i) {
        size_t len = strlen(args[i]) + 1;
        if (len > argv_buf_cap - used) { argv_out[0] = NULL; return 0; }
        memcpy(argv_buf + used, args[i], len);
        argv_out[i] = argv_buf + used;
        used += len;
    }
    argv_out[count] = NULL;
    return count;
}

static const GogPortSpec g_inquisitor_spec = {
    .port_id = "inquisitor-port",
    .display_name = "Inquisitor Native Port",
    .version = INQ_SETUP_VERSION,
    .engine_exe_name = "inquisitorport",
    .setup_exe_name = "inquisitor-setup-gui",
    .website_url = "https://goodoldgames.dev/en/page/inquisitor",
    .repo_url = "https://github.com/kolim4801/inquisitor-port",
    .disclaimer = "This clean-room port is licensed under GPL-3.0-or-later and includes no copyrighted game assets. It requires your own GOG Inquisitor v1.10.18. Not affiliated with Cinemax s.r.o., Wooden Dragon, or GOG.com. See LEGAL.md.",
    .credits_fallback = "See CREDITS.md and THIRD_PARTY.md for credits and third-party notices.",
    .default_win_dir = "Inquisitor-Port",
    .default_unix_dir = "inquisitor-port",
    .source_label = "Inquisitor GameData / GOG .exe:",
    .source_hint = "Contains 01_data.dat, 01_levels.dat, 01_img_ui.dat",
    .gog_ids = gog_ids,
    .folder_hints = folder_hints,
    .gog_exe_prefixes = gog_exe_prefixes,
    .options = options,
    .option_count = sizeof options / sizeof options[0],
    .resolve_data_dir = resolve_data_dir,
    .write_native_config = write_native_config,
    .build_launch_argv = build_launch_argv
};

int main(int argc, char **argv) { return gogsetup_run_main(&g_inquisitor_spec, argc, argv); }
