/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GOGSETUP_UI_H
#define GOGSETUP_UI_H

#include "gogsetup_core.h"
#ifdef GOGSETUP_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#define GOGUI_BG {22,26,24,255}
#define GOGUI_CARD {31,38,34,255}
#define GOGUI_GOLD {212,168,79,255}
#define GOGUI_GREEN {79,168,104,255}
#define GOGUI_RED {188,68,62,255}
#define GOGUI_DIM {102,112,106,255}
#define GOGUI_INK {224,231,222,255}
#define GOGUI_MUTED {168,178,170,255}
#define GOGUI_BLUE {56,92,118,255}

void gogui_fill_rect(SDL_Renderer *r, int x, int y, int w, int h, SDL_Color c);
void gogui_draw_rect(SDL_Renderer *r, int x, int y, int w, int h, SDL_Color c);
void gogui_draw_text(SDL_Renderer *r, int x, int y, const char *s, int scale, SDL_Color c);
void gogui_draw_text_clip(SDL_Renderer *r, int x, int y, const char *s, int scale, SDL_Color c, int max_chars);
bool gogui_hit_box(int mx, int my, int x, int y, int w, int h);
void gogui_draw_button(SDL_Renderer *r, int x, int y, int w, int h, const char *label, bool primary, bool enabled, bool hovered);
void gogui_draw_checkbox(SDL_Renderer *r, int x, int y, const char *label, bool checked, bool hovered);
void gogui_draw_progress_bar(SDL_Renderer *r, int x, int y, int w, int h, int pct);
bool gogui_save_screenshot_bmp(SDL_Renderer *r, int w, int h, const char *path);

typedef struct {
    bool active;
    char title[96];
    const char *const *lines; /* Borrowed until close. */
    size_t count;
    int scroll;
} GogCreditsModal;

void gogui_credits_open(GogCreditsModal *m, const char *title, const char *const *lines, size_t count);
void gogui_credits_close(GogCreditsModal *m);
void gogui_credits_event(GogCreditsModal *m, const SDL_Event *ev, int win_w, int win_h);
void gogui_credits_render(SDL_Renderer *r, const GogCreditsModal *m, int win_w, int win_h);

typedef struct {
    char name[GOG_MAX_PATH];
    bool is_dir;
} GogBrowserEntry;

typedef struct {
    bool active, pick_dir;
    int target_field;
    char cur_dir[GOG_MAX_PATH];
    GogBrowserEntry *entries;
    size_t count, cap;
    int scroll, selected;
    char chosen[GOG_MAX_PATH];
    bool confirmed;
} GogFileBrowser;

/* Initialize the structure to zero before its first open. */
bool gogui_browser_open(GogFileBrowser *b, const char *start_dir, bool pick_dir, int target_field);
void gogui_browser_close(GogFileBrowser *b);
void gogui_browser_event(GogFileBrowser *b, const SDL_Event *ev, int win_w, int win_h);
void gogui_browser_render(SDL_Renderer *r, const GogFileBrowser *b, int win_w, int win_h);
#endif
