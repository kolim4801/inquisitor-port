#ifndef INQ_UI_HUD_QOL_H
#define INQ_UI_HUD_QOL_H
#include <stdbool.h>
#include <stdint.h>
#include "sim/world.h"
struct inq_scene;
struct inq_eternal_state;
static inline bool inq_hud_qol_visible(const struct inq_world *w)
{
    return w && (w->floating_combat_text_enabled || w->combat_feedback_enabled ||
                 w->loot_labels_toggle || w->corner_minimap_open || w->radial_wheel_open);
}
struct inq_hud_qol_opts {
    bool floating_combat_text, combat_feedback_fx, loot_labels, corner_minimap;
    bool eternal_heresy_active;
};
void inq_hud_qol_render(struct inq_scene *scene, const struct inq_world *world,
                        uint32_t vw, uint32_t vh, int32_t ui_screen,
                        int32_t cursor_x, int32_t cursor_y,
                        const struct inq_hud_qol_opts *opts,
                        const struct inq_eternal_state *eternal);
int32_t inq_hud_qol_hit_loot_label(const struct inq_world *world, uint32_t vw, uint32_t vh,
                                    int32_t click_x, int32_t click_y, bool loot_labels_active);
bool inq_hud_qol_hit_inv_sort(uint32_t vw, uint32_t vh, int32_t click_x, int32_t click_y);
int32_t inq_hud_qol_hit_quick_belt(uint32_t vw, uint32_t vh, int32_t x, int32_t y);
int32_t inq_hud_qol_hit_weapon_set(uint32_t vw, uint32_t vh, int32_t x, int32_t y);
int32_t inq_hud_qol_hit_radial(uint32_t vw, uint32_t vh, int32_t click_x, int32_t click_y);
#endif
