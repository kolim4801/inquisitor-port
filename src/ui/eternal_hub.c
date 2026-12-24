/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui/eternal_hub.h"
#include "endgame/endgame.h"
#include "render/render.h"
#include "sim/world.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
static const uint8_t font[][5] = {
 {0x3e,0x51,0x49,0x45,0x3e},{0,0x42,0x7f,0x40,0},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4b,0x31},{0x18,0x14,0x12,0x7f,0x10},
 {0x27,0x45,0x45,0x45,0x39},{0x3c,0x4a,0x49,0x49,0x30},{1,0x71,9,5,3},{0x36,0x49,0x49,0x49,0x36},{6,0x49,0x49,0x29,0x1e},
 {0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},{0x3e,0x41,0x41,0x41,0x22},{0x7f,0x41,0x41,0x22,0x1c},{0x7f,0x49,0x49,0x49,0x41},
 {0x7f,9,9,9,1},{0x3e,0x41,0x49,0x49,0x7a},{0x7f,8,8,8,0x7f},{0,0x41,0x7f,0x41,0},{0x20,0x40,0x41,0x3f,1},
 {0x7f,8,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},{0x7f,2,0x0c,2,0x7f},{0x7f,4,8,0x10,0x7f},{0x3e,0x41,0x41,0x41,0x3e},
 {0x7f,9,9,9,6},{0x3e,0x41,0x51,0x21,0x5e},{0x7f,9,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},{1,1,0x7f,1,1},
 {0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},{0x3f,0x40,0x38,0x40,0x3f},{0x63,0x14,8,0x14,0x63},{7,8,0x70,8,7},{0x61,0x51,0x49,0x45,0x43},
 {8,8,0x3e,8,8},{8,8,8,8,8},{0,0x60,0x60,0,0},{2,1,0x51,9,6}
};

static const struct inq_rgba8 gold={210,175,90,255}, dark={20,17,22,245}, white={245,245,240,255};
static struct inq_rect_i32 box(uint32_t vw,uint32_t vh,int x,int y,int w,int h)
{
    if(vw<760 || vh<520) {
        uint32_t pw=vw<760?(vw>16?vw-16:vw):760, ph=vh<520?(vh>16?vh-16:vh):520;
        int rw=w>0?(int)((int64_t)w*pw/760):0, rh=h>0?(int)((int64_t)h*ph/520):0;
        if(w>0 && rw<1) rw=1;
        if(h>0 && rh<1) rh=1;
        return (struct inq_rect_i32){((int)vw-(int)pw)/2+(int)((int64_t)x*pw/760),
            ((int)vh-(int)ph)/2+(int)((int64_t)y*ph/520),(uint32_t)rw,(uint32_t)rh};
    }
    return (struct inq_rect_i32){(int32_t)vw/2-380+x,(int32_t)vh/2-260+y,(uint32_t)w,(uint32_t)h};
}
static bool hit(struct inq_rect_i32 r,int x,int y)
{ return x>=r.x && y>=r.y && (int64_t)x<((int64_t)r.x+r.w) && (int64_t)y<((int64_t)r.y+r.h); }
static void fill(struct inq_scene *s,struct inq_rect_i32 r,int z,struct inq_rgba8 c)
{ (void)inq_scene_push_rect(s,3u,z,r,c); }
static void text(struct inq_scene *s,int x,int y,const char *p,int64_t right,int64_t bottom)
{
    for (;*p;++p,x+=6) {
        unsigned char ch=(unsigned char)*p; int k=-1;
        if(ch>='a'&&ch<='z') ch=(unsigned char)(ch-'a'+'A');
        if(ch>='0'&&ch<='9') k=ch-'0'; else if(ch>='A'&&ch<='Z') k=10+ch-'A';
        else if(ch=='+') k=36; else if(ch=='-') k=37; else if(ch=='.') k=38; else if(ch!=' ') k=39;
        if(k<0) continue;
        for(int a=0;a<5;++a) for(int b=0;b<7;++b) if(x+a>=0 && y+b>=0 && (int64_t)x+a<right && (int64_t)y+b<bottom && (font[k][a]&(1u<<b)))
            fill(s,(struct inq_rect_i32){x+a,y+b,1,1},202,white);
    }
}
static void line(struct inq_scene *s,uint32_t vw,uint32_t vh,int x,int y,const char *p)
{ struct inq_rect_i32 r=box(vw,vh,x,y,1,1); text(s,r.x,r.y,p,vw,vh); }
static void button(struct inq_scene *s,struct inq_rect_i32 r,const char *label,bool selected)
{
    fill(s,r,200,gold); if(r.w>2 && r.h>2) fill(s,(struct inq_rect_i32){r.x+1,r.y+1,r.w-2,r.h-2},201,selected?(struct inq_rgba8){85,58,35,255}:dark);
    text(s,r.x+4,r.y+5,label,(int64_t)r.x+r.w,(int64_t)r.y+r.h);
}
static struct inq_rect_i32 tab_rect(uint32_t w,uint32_t h,int i) { return box(w,h,10+i*106,35,103,20); }
static struct inq_rect_i32 action_rect(uint32_t w,uint32_t h,int i) { return box(w,h,20+(i%3)*235,390+(i/3)*25,225,20); }
static struct inq_rect_i32 seal_rect(uint32_t w,uint32_t h,int i) { return box(w,h,20+(i%4)*175,95+(i/4)*24,165,20); }
static struct inq_rect_i32 slot_rect(uint32_t w,uint32_t h,int i) { return box(w,h,365+(i%8)*45,135+(i/8)*35,41,30); }
static struct inq_rect_i32 cube_slot_rect(uint32_t w,uint32_t h,int i) { return box(w,h,365+(i%8)*45,220+(i/8)*35,41,30); }
static struct inq_rect_i32 equip_rect(uint32_t w,uint32_t h,int i) { return box(w,h,20,105+i*25,300,20); }
static struct inq_rect_i32 page_rect(uint32_t w,uint32_t h,int i) { return box(w,h,365+i*55,100,50,20); }
static struct inq_rect_i32 trial_rect(uint32_t w,uint32_t h,int i) { return box(w,h,390,110+i*34,310,25); }
static const char *const tabs[]={"WARRANTS","CATACOMBS","CUBE SEALS","STASH GEAR","GRAIL MARTYRS","PRESTIGE UBERS","CRUCIBLE NG+"};
static const char *const equip_names[]={"WEAPON","ARMOR","HELM","SHIELD","CHARM"};
static const char *const trials[]={"ARCH JUDGE","SEVEN SCOURGES","ASHEN THRONE"};
static const char *const acts[7][9]={
 {"NEW WARRANT","CLAIM REWARD"}, {"- DEPTH","+ DEPTH","ENTER FLOOR","NEXT FLOOR","EXIT TO TOWN"},
 {"SOCKET SEAL","FUSE 3 SEALS","UPGRADE EXCEP","UPGRADE SACRED","REROLL RARE","ADD SOCKET","OPEN UBER"},
 {"UNEQUIP","EQUIP SELECTED","DEP 100","WD 100"}, {0},
 {"+ MIGHT","+ WARDING","+ FORTUNE","+ VITALITY","UNLOCK","ENTER TRIAL"},
 {"START CRUCIBLE","HEAL","MIGHT","WARDING","LOOT","BEGIN NG+","- PLAYERS","+ PLAYERS"}};
static int clampi(int v,int lo,int hi) { return v<lo?lo:v>hi?hi:v; }
static size_t selected(const struct inq_eternal_hub_ui *u)
{ return (size_t)clampi(u->stash_page,0,3)*32u+(size_t)clampi(u->selected_slot,0,31); }
void inq_eternal_hub_init(struct inq_eternal_hub_ui *u)
{ if(u) { memset(u,0,sizeof *u); u->catacomb_depth=1; } }
static void frame(struct inq_scene *s,uint32_t w,uint32_t h,const char *title)
{ fill(s,box(w,h,0,0,760,520),200,gold); fill(s,box(w,h,2,2,756,516),201,dark); line(s,w,h,15,12,title); button(s,box(w,h,700,7,48,20),"CLOSE",false); }
void inq_eternal_hub_render(struct inq_scene *s,const struct inq_world *world,uint32_t w,uint32_t h,const struct inq_eternal_hub_ui *u,const struct inq_eternal_state *st,const struct inq_eternal_vault *v)
{
    (void)world; if(!s||!u||!st||!v) return; int tab=clampi(u->tab,0,6); char b[160];
    frame(s,w,h,"ETERNAL INQUISITION HUB");
    for(int i=0;i<7;++i) button(s,tab_rect(w,h,i),tabs[i],i==tab);
    if(tab==0) {
        struct inq_heresy_zone z; if(inq_eternal_active_heresy_zone(st->seed,st->rotation_epoch,st->tier,&z)) { snprintf(b,sizeof b,"HERESY ZONE %.31s ACT %u XP +%u MF +%u",z.level_name,z.act,z.bonus_xp_pct,z.bonus_mf_pct); line(s,w,h,20,90,b); }
        if(st->has_active_warrant) { snprintf(b,sizeof b,"WARRANT %.31s BOSS %.40s",st->active_warrant.zone,st->active_warrant.boss_name); line(s,w,h,20,120,b); snprintf(b,sizeof b,"KILLS %u / %u %s",st->active_warrant.kills_done,st->active_warrant.kills_required,st->active_warrant.completed?"COMPLETE":"ACTIVE"); line(s,w,h,20,140,b); } else line(s,w,h,20,120,"NO ACTIVE WARRANT");
    } else if(tab==1) { snprintf(b,sizeof b,"DEEPEST %u  SELECTED %d  ACTIVE %u  KILLS %u / %u",st->deepest_catacomb,u->catacomb_depth,st->catacomb_active?st->catacomb_depth:0,st->catacomb_kills_done,st->catacomb_kills_req); line(s,w,h,20,95,b);
    } else if(tab==2) {
        for(int i=0;i<12;++i) { snprintf(b,sizeof b,"%s %u",inq_eternal_seal_name((enum inq_seal_id)i),st->seal_counts[i]); button(s,seal_rect(w,h,i),b,i==u->selected_seal); }
        size_t n=selected(u); snprintf(b,sizeof b,"SELECTED ITEM %.63s",v->stash_occupied[n]?v->stash[n].display_name:"EMPTY"); line(s,w,h,20,190,b);
        for(int i=0;i<4;++i) { snprintf(b,sizeof b,"P%d",i+1); button(s,box(w,h,365+i*55,195,50,20),b,i==u->stash_page); }
        for(int i=0;i<32;++i) { size_t slot=(size_t)clampi(u->stash_page,0,3)*32u+(size_t)i; snprintf(b,sizeof b,"%02d%s",i+1,v->stash_occupied[slot]?" *":""); button(s,cube_slot_rect(w,h,i),b,i==u->selected_slot); }
        for(int i=0;i<3;++i) { snprintf(b,sizeof b,"%d",i+1); button(s,box(w,h,20+i*55,220,50,20),b,i==u->selected_trial); }
    } else if(tab==3) {
        for(int i=0;i<5;++i) { snprintf(b,sizeof b,"%s  %.32s",equip_names[i],st->equipped_valid[i]?st->equipped[i].display_name:"EMPTY"); button(s,equip_rect(w,h,i),b,u->selected_equip==i); }
        int32_t power,mf,hp,res[INQ_SCHOOL_COUNT]; struct inq_set_bonus_summary sets; inq_eternal_calc_gear_bonuses(st,&power,&mf,&hp,res,&sets);
        snprintf(b,sizeof b,"SETS %u %u %u  POWER %d MF %d HP %d",sets.pieces_worn[0],sets.pieces_worn[1],sets.pieces_worn[2],power,mf,hp); line(s,w,h,20,250,b);
        snprintf(b,sizeof b,"SET POWER %d MF %d RESIST %d",sets.bonus_power,sets.bonus_mf_pct,sets.bonus_all_resist); line(s,w,h,20,267,b);
        snprintf(b,sizeof b,"GOLD %llu SHARED %llu",(unsigned long long)st->gold,(unsigned long long)v->shared_gold); line(s,w,h,20,285,b);
        for(int i=0;i<4;++i) { snprintf(b,sizeof b,"P%d",i+1); button(s,page_rect(w,h,i),b,i==u->stash_page); }
        for(int i=0;i<32;++i) { size_t n=(size_t)clampi(u->stash_page,0,3)*32u+(size_t)i; snprintf(b,sizeof b,"%02d%s",i+1,v->stash_occupied[n]?" *":""); button(s,slot_rect(w,h,i),b,i==u->selected_slot); }
        size_t n=selected(u); snprintf(b,sizeof b,"%.55s",v->stash_occupied[n]?v->stash[n].display_name:"EMPTY SLOT"); line(s,w,h,365,290,b);
    } else if(tab==4) {
        snprintf(b,sizeof b,"GRAIL %u / 31",inq_eternal_grail_count(v)); line(s,w,h,20,85,b);
        for(int i=0;i<31;++i) { snprintf(b,sizeof b,"%02d %s",i+1,(v->grail_mask&(UINT64_C(1)<<i))?"YES":"NO"); line(s,w,h,20+(i%8)*85,105+(i/8)*18,b); }
        line(s,w,h,20,190,"HALL OF MARTYRS");
        for(uint32_t i=(uint32_t)clampi(u->bestiary_scroll,0,31);i<v->martyr_count && i<INQ_ETERNAL_MARTYR_CAP && i<(uint32_t)clampi(u->bestiary_scroll,0,31)+10u;++i) { snprintf(b,sizeof b,"%.31s LV %d DEPTH %u %.35s",v->martyrs[i].char_name,v->martyrs[i].char_level,v->martyrs[i].deepest_catacomb,v->martyrs[i].cause); line(s,w,h,20,210+(int)(i-(uint32_t)clampi(u->bestiary_scroll,0,31))*15,b); }
        button(s,action_rect(w,h,0),"PREVIOUS",false); button(s,action_rect(w,h,1),"NEXT",false);
    } else if(tab==5) {
        snprintf(b,sizeof b,"RANK %u XP %llu POINTS %u",st->prestige_rank,(unsigned long long)st->prestige_xp,st->prestige_points); line(s,w,h,20,90,b);
        snprintf(b,sizeof b,"MIGHT %u WARDING %u FORTUNE %u VITALITY %u",st->prestige_alloc[0],st->prestige_alloc[1],st->prestige_alloc[2],st->prestige_alloc[3]); line(s,w,h,20,115,b);
        snprintf(b,sizeof b,"KEYS %u %u %u",st->uber_keys[0],st->uber_keys[1],st->uber_keys[2]); line(s,w,h,390,90,b);
        for(int i=0;i<3;++i) { snprintf(b,sizeof b,"SELECT %s %s",trials[i],(st->uber_trials_unlocked&(1u<<i))?"OPEN":"LOCKED"); button(s,trial_rect(w,h,i),b,i==u->selected_trial); }
    } else { snprintf(b,sizeof b,"BEST WAVE %u  ACTIVE WAVE %u  REMAINING %u",st->crucible_best_wave[st->player_class%INQ_ETERNAL_CLASS_COUNT],st->crucible_active?st->crucible_wave:0,st->crucible_wave_kills_left); line(s,w,h,20,95,b); snprintf(b,sizeof b,"NG+ %u  PLAYERS %u",st->ng_plus_cycle,st->players); line(s,w,h,20,120,b); }
    for(int i=0;i<9 && acts[tab][i];++i) button(s,action_rect(w,h,i),acts[tab][i],false);
    line(s,w,h,20,490,u->status);
}

void inq_bestiary_respec_render(struct inq_scene *s, const struct inq_world *world,
                                uint32_t w, uint32_t h, const struct inq_eternal_hub_ui *u,
                                const struct inq_eternal_state *st)
{
    (void)world;
    if (!s || !u) return;
    frame(s, w, h, "BESTIARY AND RESPEC");
    if (st) {
        char b[96];
        uint32_t start = (uint32_t)clampi(u->bestiary_scroll, 0, 63);
        for (uint32_t i = start; i < st->bestiary_count && i < 64 && i < start + 18; ++i) {
            snprintf(b, sizeof b, "%.39s  KILLS %u%s", st->bestiary[i].name,
                     st->bestiary[i].kills, st->bestiary[i].is_boss ? " BOSS" : "");
            line(s, w, h, 20, 70 + (int)(i - start) * 17, b);
        }
        button(s, action_rect(w, h, 1), "PREVIOUS", false);
        button(s, action_rect(w, h, 2), "NEXT", false);
    } else line(s, w, h, 20, 70, "BESTIARY AVAILABLE IN ETERNAL MODE");
    button(s, action_rect(w, h, 0), u->respec_confirm ? "CONFIRM RESPEC" : "RESPEC", false);
}

bool inq_eternal_hub_click(struct inq_eternal_hub_ui *u, struct inq_world *w,
                           struct inq_eternal_state *st, struct inq_eternal_vault *v,
                           struct inq_eternal_runtime *rt, uint32_t vw, uint32_t vh,
                           int32_t x, int32_t y, bool *close, bool *dirty)
{
    if (!u || !w || !st || !v || !rt) return false;
    if (close) *close = false;
    if (dirty) *dirty = false;
    if (hit(box(vw,vh,700,7,48,20),x,y)) { if (close) *close = true; return true; }
    for (int i=0;i<7;++i) if (hit(tab_rect(vw,vh,i),x,y)) { u->tab=i; return true; }
    if (u->tab==4) for (int i=0;i<2;++i) if (hit(action_rect(vw,vh,i),x,y)) {
        u->bestiary_scroll=clampi(clampi(u->bestiary_scroll,0,31)+(i?1:-1),0,31); return true;
    }
    if (u->tab == 2) {
        for (int i=0;i<12;++i) if (hit(seal_rect(vw,vh,i),x,y)) { u->selected_seal=i; return true; }
        for (int i=0;i<4;++i) if (hit(box(vw,vh,365+i*55,195,50,20),x,y)) { u->stash_page=i; return true; }
        for (int i=0;i<32;++i) if (hit(cube_slot_rect(vw,vh,i),x,y)) { u->selected_slot=i; return true; }
        for (int i=0;i<3;++i) if (hit(box(vw,vh,20+i*55,220,50,20),x,y)) { u->selected_trial=i; return true; }
    }
    if (u->tab == 3) {
        for (int i=0;i<5;++i) if (hit(equip_rect(vw,vh,i),x,y)) { u->selected_equip=i; return true; }
        for (int i=0;i<4;++i) if (hit(page_rect(vw,vh,i),x,y)) { u->stash_page=i; return true; }
        for (int i=0;i<32;++i) if (hit(slot_rect(vw,vh,i),x,y)) { u->selected_slot=i; return true; }
    }
    if (u->tab == 5) for (int i=0;i<3;++i) if (hit(trial_rect(vw,vh,i),x,y)) { u->selected_trial=i; return true; }
    for (int i=0;i<9 && acts[clampi(u->tab,0,6)][i];++i) if (hit(action_rect(vw,vh,i),x,y)) {
        bool ok=false, changed_vault=false;
        switch (u->tab) {
        case 0: ok=i==0 ? inq_eternal_generate_warrant(st) : inq_eternal_warrant_claim(st); break;
        case 1:
            if (i==0 || i==1) { u->catacomb_depth=clampi(u->catacomb_depth,1,INT_MAX-1); if (!(i && u->catacomb_depth>=INT_MAX-1)) u->catacomb_depth=clampi(u->catacomb_depth+(i?1:-1),1,INT_MAX-1); ok=true; }
            else if (i==2) ok=inq_eternal_enter_catacomb(w,st,rt,(uint32_t)u->catacomb_depth);
            else if (i==3) {
                if (!st->catacomb_active || st->catacomb_kills_req==0 ||
                    st->catacomb_kills_done<st->catacomb_kills_req || st->catacomb_depth==UINT32_MAX) {
                    snprintf(u->status,sizeof u->status,"FLOOR NOT CLEARED");
                    return false;
                }
                ok=inq_eternal_enter_catacomb(w,st,rt,st->catacomb_depth+1u);
            }
            else if (i==4) ok=inq_eternal_exit_catacomb(w,st,rt);
            break;
        case 2: {
            size_t n=selected(u);
            unsigned seal=(unsigned)clampi(u->selected_seal,0,INQ_SEAL_COUNT-1);
            uint8_t inputs[3]={(uint8_t)seal,(uint8_t)seal,(uint8_t)seal}, output=0;
            if (i==0 && !st->fallen && v->stash_occupied[n] && st->seal_counts[seal] &&
                inq_eternal_socket_seal(&v->stash[n],(enum inq_seal_id)seal)) {
                --st->seal_counts[seal]; ok=true; changed_vault=true;
            } else if (i==1 && seal+1u<INQ_SEAL_COUNT && st->seal_counts[seal]>=3 &&
                       st->seal_counts[seal+1u]<UINT16_MAX &&
                       inq_eternal_cube_transmute(st,INQ_CUBE_UPGRADE_SEAL,NULL,inputs,&output)) {
                st->seal_counts[seal]-=3; ++st->seal_counts[output]; ok=true;
            } else if (i>=2 && i<=5 && v->stash_occupied[n]) {
                ok=inq_eternal_cube_transmute(st,(enum inq_cube_recipe)(i-1),&v->stash[n],NULL,NULL);
                changed_vault=ok;
            } else if (i==6) {
                inputs[0]=(uint8_t)clampi(u->selected_trial,0,INQ_UBER_TRIAL_COUNT-1);
                ok=inq_eternal_cube_transmute(st,INQ_CUBE_OPEN_UBER_TRIAL,NULL,inputs,NULL);
            }
            break;
        }
        case 3:
            if (i==0) ok=inq_eternal_unequip_to_stash(st,v,(enum inq_eternal_slot)clampi(u->selected_equip,0,4));
            else if (i==1) ok=inq_eternal_equip_from_stash(st,v,selected(u));
            else if (i==2 && !st->fallen && st->gold>=100 && w->gold>=100 && v->shared_gold<=UINT64_MAX-100) { w->gold-=100; st->gold-=100; v->shared_gold+=100; ok=true; }
            else if (i==3 && !st->fallen && v->shared_gold>=100 && st->gold<=UINT64_MAX-100 && w->gold<=INT32_MAX-100) { v->shared_gold-=100; st->gold+=100; w->gold+=100; ok=true; }
            changed_vault=ok; break;
        case 5:
            if (i<4) ok=inq_eternal_spend_prestige_point(st,(enum inq_prestige_stat)i);
            else if (i==4) ok=inq_eternal_open_uber_trial(st,(enum inq_uber_trial_id)clampi(u->selected_trial,0,2));
            else if (i==5) ok=inq_eternal_enter_uber_trial(w,st,rt,(enum inq_uber_trial_id)clampi(u->selected_trial,0,2));
            break;
        case 6:
            if (i==0) ok=inq_eternal_start_crucible(w,st,rt);
            else if (i>=1 && i<=4) ok=inq_eternal_crucible_next_wave(w,st,rt,(uint8_t)(i-1));
            else if (i==5) ok=inq_eternal_start_ng_plus(w,st,rt);
            else if (i>=6) ok=inq_eternal_set_players(st,(uint8_t)clampi((int)st->players+(i==6?-1:1),1,8));
            break;
        }
        if (ok && !changed_vault && !(u->tab==1 && (i==0 || i==1))) { (void)inq_eternal_world_store(w,st); if (u->tab==1 || (u->tab==2 && i==6) || u->tab==5 || u->tab==6) (void)inq_eternal_world_apply_scaling(w,st,rt); }
        snprintf(u->status,sizeof u->status,"%s",ok?"DONE":"ACTION UNAVAILABLE");
        if (changed_vault && dirty) *dirty=true;
        return true;
    }
    return false;
}

bool inq_eternal_hub_key(struct inq_eternal_hub_ui *u, struct inq_world *w,
                         struct inq_eternal_state *st, struct inq_eternal_vault *v,
                         struct inq_eternal_runtime *rt, enum inq_hub_key key, bool *close, bool *dirty)
{
    if (!u) return false;
    if (close) *close=false;
    if (dirty) *dirty=false;
    if (key == INQ_HUB_KEY_CLOSE) { if (close) *close=true; return true; }
    if (key==INQ_HUB_KEY_CONFIRM) {
        int action;
        if (!w || !st || !v || !rt) return false;
        switch (u->tab) {
        case 0: action=st->has_active_warrant && st->active_warrant.completed ? 1 : 0; break;
        case 1: action=2; break;
        case 2: action=0; break;
        case 3: action=1; break;
        case 5: action=(st->uber_trials_unlocked & (1u << clampi(u->selected_trial,0,2))) ? 5 : 4; break;
        case 6: action=st->crucible_active ? 1 : 0; break;
        default: return false;
        }
        struct inq_rect_i32 r=action_rect(800,600,action);
        return inq_eternal_hub_click(u,w,st,v,rt,800,600,r.x+1,r.y+1,close,dirty);
    }
    if (key==INQ_HUB_KEY_LEFT || key==INQ_HUB_KEY_RIGHT) { u->tab=(clampi(u->tab,0,6)+(key==INQ_HUB_KEY_LEFT?6:1))%7; return true; }
    if (key==INQ_HUB_KEY_UP || key==INQ_HUB_KEY_DOWN) {
        int delta=key==INQ_HUB_KEY_UP?-1:1;
        switch (u->tab) {
        case 1: u->catacomb_depth=clampi(u->catacomb_depth,1,INT_MAX-1); if (!(delta>0 && u->catacomb_depth>=INT_MAX-1)) u->catacomb_depth=clampi(u->catacomb_depth+delta,1,INT_MAX-1); break;
        case 2: u->selected_seal=clampi(clampi(u->selected_seal,0,11)+delta,0,11); break;
        case 3: u->selected_slot=clampi(clampi(u->selected_slot,0,31)+delta,0,31); break;
        case 4: u->bestiary_scroll=clampi(clampi(u->bestiary_scroll,0,63)+delta,0,63); break;
        case 5: u->selected_trial=clampi(clampi(u->selected_trial,0,2)+delta,0,2); break;
        default: break;
        }
        return true;
    }
    return false;
}

bool inq_bestiary_respec_click(struct inq_eternal_hub_ui *u, struct inq_world *w,
                              struct inq_eternal_state *st, uint32_t vw, uint32_t vh,
                              int32_t x, int32_t y, bool *close)
{
    if (!u || !w) return false;
    if (close) *close=false;
    if (hit(box(vw,vh,700,7,48,20),x,y)) { if (close) *close=true; return true; }
    if (st) for (int i=1;i<=2;++i) if (hit(action_rect(vw,vh,i),x,y)) {
        u->bestiary_scroll=clampi(clampi(u->bestiary_scroll,0,63)+(i==1?-1:1),0,63); return true;
    }
    if (hit(action_rect(vw,vh,0),x,y)) {
        if (u->respec_confirm) { (void)inq_world_respec_player(w,st); u->respec_confirm=false; }
        else u->respec_confirm=true;
        return true;
    }
    return false;
}
