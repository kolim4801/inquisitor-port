/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_ETERNAL_HUB_H
#define INQ_ETERNAL_HUB_H
#include <stdbool.h>
#include <stdint.h>
struct inq_scene;
struct inq_world;
struct inq_eternal_state;
struct inq_eternal_vault;
struct inq_eternal_runtime;
enum inq_hub_key {
    INQ_HUB_KEY_LEFT = 0, INQ_HUB_KEY_RIGHT, INQ_HUB_KEY_UP,
    INQ_HUB_KEY_DOWN, INQ_HUB_KEY_CONFIRM, INQ_HUB_KEY_CLOSE
};
struct inq_eternal_hub_ui {
    int32_t tab, stash_page, selected_slot, selected_seal, catacomb_depth;
    int32_t selected_trial, bestiary_scroll, selected_equip;
    bool respec_confirm;
    char status[96];
};
void inq_eternal_hub_init(struct inq_eternal_hub_ui *ui);
void inq_eternal_hub_render(struct inq_scene *, const struct inq_world *, uint32_t, uint32_t, const struct inq_eternal_hub_ui *, const struct inq_eternal_state *, const struct inq_eternal_vault *);
void inq_bestiary_respec_render(struct inq_scene *, const struct inq_world *, uint32_t, uint32_t, const struct inq_eternal_hub_ui *, const struct inq_eternal_state *);
bool inq_eternal_hub_click(struct inq_eternal_hub_ui *, struct inq_world *, struct inq_eternal_state *, struct inq_eternal_vault *, struct inq_eternal_runtime *, uint32_t, uint32_t, int32_t, int32_t, bool *out_close, bool *out_vault_dirty);
bool inq_eternal_hub_key(struct inq_eternal_hub_ui *, struct inq_world *, struct inq_eternal_state *, struct inq_eternal_vault *, struct inq_eternal_runtime *, enum inq_hub_key key, bool *out_close, bool *out_vault_dirty);
bool inq_bestiary_respec_click(struct inq_eternal_hub_ui *, struct inq_world *, struct inq_eternal_state *, uint32_t, uint32_t, int32_t, int32_t, bool *out_close);
#endif
