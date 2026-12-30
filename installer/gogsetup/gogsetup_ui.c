/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gogsetup_ui.h"
#include "gogsetup_font8x8.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

static const SDL_Color bg = GOGUI_BG, card = GOGUI_CARD, gold = GOGUI_GOLD;
static const SDL_Color green = GOGUI_GREEN, dim = GOGUI_DIM, ink = GOGUI_INK;
static const SDL_Color muted = GOGUI_MUTED, blue = GOGUI_BLUE;

void gogui_fill_rect(SDL_Renderer *r, int x, int y, int w, int h, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
#ifdef GOGSETUP_SDL3
    SDL_FRect fr = {(float)x, (float)y, (float)w, (float)h};
    SDL_RenderFillRect(r, &fr);
#else
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(r, &rc);
#endif
}
void gogui_draw_rect(SDL_Renderer *r, int x, int y, int w, int h, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
#ifdef GOGSETUP_SDL3
    SDL_FRect fr = {(float)x, (float)y, (float)w, (float)h};
    SDL_RenderRect(r, &fr);
#else
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderDrawRect(r, &rc);
#endif
}
void gogui_draw_text_clip(SDL_Renderer *r, int x, int y, const char *s, int scale, SDL_Color c, int max_chars)
{
    int n = 0;
    if (!s || scale <= 0 || max_chars <= 0) return;
    while (*s && n < max_chars) {
        unsigned char ch = (unsigned char)*s++;
        uint64_t bits = GOG_FONT8X8[(ch >= 32 && ch <= 126) ? ch - 32 : '?' - 32];
        int row, col;
        for (row = 0; row < 8; ++row)
            for (col = 0; col < 8; ++col)
                if ((bits >> (row * 8 + col)) & 1U)
                    gogui_fill_rect(r, x + col * scale, y + row * scale, scale, scale, c);
        x += 8 * scale;
        ++n;
    }
}
void gogui_draw_text(SDL_Renderer *r, int x, int y, const char *s, int scale, SDL_Color c)
{
    gogui_draw_text_clip(r, x, y, s, scale, c, INT_MAX);
}
bool gogui_hit_box(int mx, int my, int x, int y, int w, int h)
{
    return w > 0 && h > 0 && (long long)mx >= x && (long long)my >= y &&
           (long long)mx < (long long)x + w && (long long)my < (long long)y + h;
}
void gogui_draw_button(SDL_Renderer *r, int x, int y, int w, int h, const char *label, bool primary, bool enabled, bool hovered)
{
    SDL_Color fill = enabled ? (primary ? green : (hovered ? blue : card)) : bg;
    SDL_Color text = enabled ? ink : dim;
    int len = label ? (int)strlen(label) : 0;
    gogui_fill_rect(r, x, y, w, h, fill);
    gogui_draw_rect(r, x, y, w, h, enabled && hovered ? gold : dim);
    if (len > (w - 8) / 8) len = (w - 8) / 8;
    if (len > 0) gogui_draw_text_clip(r, x + (w - len * 8) / 2, y + (h - 8) / 2, label, 1, text, len);
}
void gogui_draw_checkbox(SDL_Renderer *r, int x, int y, const char *label, bool checked, bool hovered)
{
    gogui_fill_rect(r, x, y, 16, 16, card);
    gogui_draw_rect(r, x, y, 16, 16, hovered ? gold : dim);
    if (checked) gogui_fill_rect(r, x + 4, y + 4, 8, 8, green);
    gogui_draw_text(r, x + 22, y + 4, label, 1, ink);
}
void gogui_draw_progress_bar(SDL_Renderer *r, int x, int y, int w, int h, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    gogui_fill_rect(r, x, y, w, h, card);
    if (w > 2 && h > 2) gogui_fill_rect(r, x + 1, y + 1, (int)((long long)(w - 2) * pct / 100), h - 2, green);
    gogui_draw_rect(r, x, y, w, h, dim);
}
bool gogui_save_screenshot_bmp(SDL_Renderer *r, int w, int h, const char *path)
{
#ifdef GOGSETUP_SDL3
    SDL_Surface *surface;
    bool ok;
    (void)w; (void)h;
    surface = SDL_RenderReadPixels(r, NULL);
    if (!surface) return false;
    ok = SDL_SaveBMP(surface, path);
    SDL_DestroySurface(surface);
    return ok;
#else
    SDL_Surface *surface;
    void *pixels;
    bool ok;
    (void)w; (void)h;
    if (SDL_GetRendererOutputSize(r, &w, &h) != 0 || w <= 0 || h <= 0 || w > INT_MAX / 4 || (size_t)h > SIZE_MAX / ((size_t)w * 4)) return false;
    pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels) return false;
    if (SDL_RenderReadPixels(r, NULL, SDL_PIXELFORMAT_ARGB8888, pixels, w * 4) != 0) { free(pixels); return false; }
    surface = SDL_CreateRGBSurfaceWithFormatFrom(pixels, w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
    ok = surface && SDL_SaveBMP(surface, path) == 0;
    if (surface) SDL_FreeSurface(surface);
    free(pixels);
    return ok;
#endif
}

#ifdef GOGSETUP_SDL3
#define UI_KEYDOWN SDL_EVENT_KEY_DOWN
#define UI_MOUSEBUTTON SDL_EVENT_MOUSE_BUTTON_DOWN
#define UI_WHEEL SDL_EVENT_MOUSE_WHEEL
#define UI_KEY(e) ((e)->key.key)
#else
#define UI_KEYDOWN SDL_KEYDOWN
#define UI_MOUSEBUTTON SDL_MOUSEBUTTONDOWN
#define UI_WHEEL SDL_MOUSEWHEEL
#define UI_KEY(e) ((e)->key.keysym.sym)
#endif
static int rows_for(int h) { int n = (h - 150) / 20; return n > 0 ? n : 1; }
static int clamp_scroll(int scroll, size_t count, int rows)
{
    size_t max = count > (size_t)rows ? count - (size_t)rows : 0;
    if (scroll < 0) return 0;
    if ((size_t)scroll > max) return max > INT_MAX ? INT_MAX : (int)max;
    return scroll;
}
static void panel(int ww, int wh, int *x, int *y, int *w, int *h)
{
    *w = ww > 720 ? 720 : ww - 20; *h = wh > 560 ? 560 : wh - 20;
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
    *x = (ww - *w) / 2; *y = (wh - *h) / 2;
}
void gogui_credits_open(GogCreditsModal *m, const char *title, const char *const *lines, size_t count)
{
    if (!m) return;
    m->active = true; m->lines = lines; m->count = lines ? count : 0; m->scroll = 0;
    snprintf(m->title, sizeof m->title, "%s", title ? title : "Credits");
}
void gogui_credits_close(GogCreditsModal *m) { if (m) m->active = false; }
void gogui_credits_event(GogCreditsModal *m, const SDL_Event *ev, int win_w, int win_h)
{
    int x, y, w, h, rows;
    if (!m || !m->active || !ev) return;
    panel(win_w, win_h, &x, &y, &w, &h); rows = rows_for(h);
    if (ev->type == UI_KEYDOWN) {
        if (UI_KEY(ev) == SDLK_ESCAPE) gogui_credits_close(m);
        else if (UI_KEY(ev) == SDLK_UP) --m->scroll;
        else if (UI_KEY(ev) == SDLK_DOWN) ++m->scroll;
    } else if (ev->type == UI_WHEEL) m->scroll -= (int)ev->wheel.y;
    else if (ev->type == UI_MOUSEBUTTON && ev->button.button == SDL_BUTTON_LEFT &&
             gogui_hit_box((int)ev->button.x, (int)ev->button.y, x + w - 112, y + h - 40, 96, 28)) gogui_credits_close(m);
    m->scroll = clamp_scroll(m->scroll, m->count, rows);
}
void gogui_credits_render(SDL_Renderer *r, const GogCreditsModal *m, int win_w, int win_h)
{
    int x, y, w, h, i, rows;
    if (!m || !m->active) return;
    panel(win_w, win_h, &x, &y, &w, &h); rows = rows_for(h);
    gogui_fill_rect(r, x, y, w, h, bg); gogui_draw_rect(r, x, y, w, h, gold);
    gogui_draw_text_clip(r, x + 16, y + 16, m->title, 1, gold, (w - 32) / 8);
    for (i = 0; i < rows && (size_t)(m->scroll + i) < m->count; ++i)
        gogui_draw_text_clip(r, x + 16, y + 48 + i * 20, m->lines[m->scroll + i], 1, ink, (w - 32) / 8);
    gogui_draw_button(r, x + w - 112, y + h - 40, 96, 28, "Close", false, true, false);
}

static bool add_entry(GogFileBrowser *b, const char *name, bool is_dir)
{
    GogBrowserEntry *p;
    size_t cap;
    if (strlen(name) >= GOG_MAX_PATH || b->count >= INT_MAX) return false;
    if (b->count == b->cap) {
        cap = b->cap ? b->cap * 2 : 32;
        if (cap < b->cap || cap > SIZE_MAX / sizeof *p) return false;
        p = realloc(b->entries, cap * sizeof *p);
        if (!p) return false;
        b->entries = p; b->cap = cap;
    }
    strcpy(b->entries[b->count].name, name);
    b->entries[b->count++].is_dir = is_dir;
    return true;
}
static int compare_entry(const void *a, const void *b)
{
    const GogBrowserEntry *ea = a, *eb = b;
    int n;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    n = gog_strcasecmp(ea->name, eb->name);
    return n ? n : strcmp(ea->name, eb->name);
}
#ifdef _WIN32
static bool to_wide(const char *src, wchar_t *dst, int cap)
{
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, dst, cap) > 0;
}
static bool to_utf8(const wchar_t *src, char *dst, int cap)
{
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, -1, dst, cap, NULL, NULL) > 0;
}
#endif
static bool browser_load(GogFileBrowser *b, const char *dir)
{
    GogFileBrowser temp = {0};
    char path[GOG_MAX_PATH];
    bool ok = true;
#ifdef _WIN32
    if (strcmp(dir, "DRIVES:") == 0) {
        DWORD n = GetLogicalDriveStringsW(0, NULL);
        wchar_t *drives, *p;
        if (!n || (size_t)n + 1 > SIZE_MAX / sizeof *drives) return false;
        drives = malloc(((size_t)n + 1) * sizeof *drives);
        if (!drives) return false;
        if (!GetLogicalDriveStringsW(n + 1, drives)) { free(drives); return false; }
        for (p = drives; *p; p += wcslen(p) + 1) {
            if (to_utf8(p, path, (int)sizeof path) && !add_entry(&temp, path, true)) { ok = false; break; }
        }
        free(drives);
    } else {
        wchar_t pattern[GOG_MAX_PATH * 2];
        WIN32_FIND_DATAW data;
        HANDLE find;
        if (!gog_path_join(path, sizeof path, dir, "*") || !to_wide(path, pattern, (int)(sizeof pattern / sizeof pattern[0]))) return false;
        find = FindFirstFileW(pattern, &data);
        if (find == INVALID_HANDLE_VALUE) return false;
        do {
            if (!to_utf8(data.cFileName, path, (int)sizeof path)) continue;
            if (!strcmp(path, ".") || !strcmp(path, "..")) continue;
            if (!add_entry(&temp, path, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)) { ok = false; break; }
        } while (FindNextFileW(find, &data));
        if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = false;
        FindClose(find);
    }
#else
    DIR *d = opendir(dir);
    struct dirent *entry;
    if (!d) return false;
    while ((entry = readdir(d)) != NULL) {
        struct stat st;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (!gog_path_join(path, sizeof path, dir, entry->d_name) || stat(path, &st) != 0) continue;
        if (!add_entry(&temp, entry->d_name, S_ISDIR(st.st_mode))) { ok = false; break; }
    }
    closedir(d);
#endif
    if (!ok) { free(temp.entries); return false; }
    if (temp.count > 1) qsort(temp.entries, temp.count, sizeof *temp.entries, compare_entry);
    free(b->entries); b->entries = temp.entries; b->count = temp.count; b->cap = temp.cap;
    snprintf(b->cur_dir, sizeof b->cur_dir, "%s", dir);
    b->selected = -1; b->scroll = 0;
    return true;
}
bool gogui_browser_open(GogFileBrowser *b, const char *start_dir, bool pick_dir, int target_field)
{
    if (!b || !start_dir || strlen(start_dir) >= GOG_MAX_PATH) return false;
    b->active = false; b->confirmed = false; b->chosen[0] = '\0';
    b->pick_dir = pick_dir; b->target_field = target_field;
    if (!browser_load(b, start_dir)) return false;
    b->active = true;
    return true;
}
void gogui_browser_close(GogFileBrowser *b)
{
    if (!b) return;
    free(b->entries); b->entries = NULL; b->count = b->cap = 0; b->active = false;
}
static void browser_parent(GogFileBrowser *b)
{
    char parent[GOG_MAX_PATH];
#ifdef _WIN32
    if (!strcmp(b->cur_dir, "DRIVES:")) return;
    if (!gog_parent_dir(parent, sizeof parent, b->cur_dir) || !strcmp(parent, b->cur_dir)) {
        (void)browser_load(b, "DRIVES:"); return;
    }
#else
    if (!gog_parent_dir(parent, sizeof parent, b->cur_dir) || !strcmp(parent, b->cur_dir)) return;
#endif
    (void)browser_load(b, parent);
}
static void browser_activate(GogFileBrowser *b, bool button)
{
    char path[GOG_MAX_PATH];
    GogBrowserEntry *e;
    if (b->selected == 0 && !button) { browser_parent(b); return; }
    if (b->selected <= 0 || (size_t)b->selected > b->count) {
        if (button && b->pick_dir && strcmp(b->cur_dir, "DRIVES:")) {
            snprintf(b->chosen, sizeof b->chosen, "%s", b->cur_dir);
            b->confirmed = true; gogui_browser_close(b);
        }
        return;
    }
    e = &b->entries[b->selected - 1];
#ifdef _WIN32
    if (!strcmp(b->cur_dir, "DRIVES:")) {
        if (strlen(e->name) >= sizeof path) return;
        strcpy(path, e->name);
    } else
#endif
    if (!gog_path_join(path, sizeof path, b->cur_dir, e->name)) return;
    if (e->is_dir && (!button || !b->pick_dir)) { (void)browser_load(b, path); return; }
    if (e->is_dir != b->pick_dir) return;
    strcpy(b->chosen, path); b->confirmed = true; gogui_browser_close(b);
}
void gogui_browser_event(GogFileBrowser *b, const SDL_Event *ev, int win_w, int win_h)
{
    int x, y, w, h, rows, index;
    size_t total;
    if (!b || !b->active || !ev) return;
    panel(win_w, win_h, &x, &y, &w, &h); rows = rows_for(h); total = b->count + 1;
    if (ev->type == UI_KEYDOWN) {
        if (UI_KEY(ev) == SDLK_ESCAPE) { gogui_browser_close(b); return; }
        if (UI_KEY(ev) == SDLK_UP && b->selected > 0) --b->selected;
        else if (UI_KEY(ev) == SDLK_DOWN && (size_t)(b->selected + 1) < total) ++b->selected;
        else if (UI_KEY(ev) == SDLK_RETURN || UI_KEY(ev) == SDLK_KP_ENTER) { browser_activate(b, false); if (!b->active) return; }
        if (b->selected >= 0 && b->selected < b->scroll) b->scroll = b->selected;
        if (b->selected >= b->scroll + rows) b->scroll = b->selected - rows + 1;
    } else if (ev->type == UI_WHEEL) b->scroll -= (int)ev->wheel.y;
    else if (ev->type == UI_MOUSEBUTTON && ev->button.button == SDL_BUTTON_LEFT) {
        int mx = (int)ev->button.x, my = (int)ev->button.y;
        if (gogui_hit_box(mx, my, x + w - 112, y + h - 40, 96, 28)) { browser_activate(b, true); if (!b->active) return; }
        else if (gogui_hit_box(mx, my, x + 16, y + 70, w - 32, rows * 20)) {
            index = b->scroll + (my - (y + 70)) / 20;
            if ((size_t)index < total) { b->selected = index; if (ev->button.clicks >= 2) browser_activate(b, false); }
        }
    }
    if (b->active) b->scroll = clamp_scroll(b->scroll, b->count + 1, rows);
}
void gogui_browser_render(SDL_Renderer *r, const GogFileBrowser *b, int win_w, int win_h)
{
    int x, y, w, h, rows, i;
    if (!b || !b->active) return;
    panel(win_w, win_h, &x, &y, &w, &h); rows = rows_for(h);
    gogui_fill_rect(r, x, y, w, h, bg); gogui_draw_rect(r, x, y, w, h, gold);
    gogui_draw_text(r, x + 16, y + 14, b->pick_dir ? "Select folder" : "Open file", 1, gold);
    gogui_draw_text_clip(r, x + 16, y + 40, b->cur_dir, 1, muted, (w - 32) / 8);
    for (i = 0; i < rows && (size_t)(b->scroll + i) <= b->count; ++i) {
        int index = b->scroll + i, yy = y + 70 + i * 20;
        const char *name = index == 0 ? ".. (Parent Folder)" : b->entries[index - 1].name;
        if (index == b->selected) gogui_fill_rect(r, x + 16, yy, w - 32, 20, blue);
        gogui_draw_text_clip(r, x + 20, yy + 6, name, 1, index == 0 || b->entries[index - 1].is_dir ? gold : ink, (w - 40) / 8);
    }
    gogui_draw_button(r, x + w - 112, y + h - 40, 96, 28, b->pick_dir ? "Select" : "Open", true, true, false);
}
