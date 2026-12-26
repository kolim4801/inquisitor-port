/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui/hud_qol.h"
#include "ui/world_render.h"
#include "endgame/endgame.h"
#include "render/render.h"
#include <math.h>
#include <stdlib.h>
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
static uint8_t font_atlas_rgba[40u * 5u * 7u * 4u];
static bool font_atlas_ready;

static struct inq_surface_view font_atlas(void)
{
    if (!font_atlas_ready) {
        memset(font_atlas_rgba, 0, sizeof font_atlas_rgba);
        for (size_t glyph = 0; glyph < sizeof font / sizeof font[0]; ++glyph) {
            for (size_t col = 0; col < 5u; ++col) {
                for (size_t row = 0; row < 7u; ++row) {
                    if ((font[glyph][col] & (1u << row)) != 0u) {
                        size_t off = (row * 200u + glyph * 5u + col) * 4u;
                        font_atlas_rgba[off] = 255u;
                        font_atlas_rgba[off + 1u] = 255u;
                        font_atlas_rgba[off + 2u] = 255u;
                        font_atlas_rgba[off + 3u] = 255u;
                    }
                }
            }
        }
        font_atlas_ready = true;
    }
    return (struct inq_surface_view){font_atlas_rgba, 200u, 7u, 200u * 4u, 0u};
}
static void rect(struct inq_scene *s, int z, int x, int y, unsigned w, unsigned h, struct inq_rgba8 c)
{ if (w && h) (void)inq_scene_push_rect(s, 3u, z, (struct inq_rect_i32){x,y,w,h}, c); }
static bool eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char x=(unsigned char)*a++, y=(unsigned char)*b++;
        if (x>='A' && x<='Z') x=(unsigned char)(x-'A'+'a');
        if (y>='A' && y<='Z') y=(unsigned char)(y-'A'+'a');
        if (x!=y) return false;
    }
    return *a==*b;
}
/* Return one ASCII glyph at a time, expanding ligatures into two glyphs. */
static char next_glyph(const char **p, char *pending)
{
    if (*pending) { char ch=*pending; *pending=0; return ch; }
    const unsigned char *s=(const unsigned char *)*p;
    uint32_t cp=*s++;
    if (cp>=0xc2 && cp<=0xdf && (*s & 0xc0)==0x80) {
        cp=((cp & 0x1f)<<6)|(*s++ & 0x3f);
    }
    *p=(const char *)s;
    if (cp>='a' && cp<='z') return (char)(cp-'a'+'A');
    switch(cp) {
    case 0xc0: case 0xc1: case 0xc2: case 0xc3: case 0xc4: case 0xc5:
    case 0xe0: case 0xe1: case 0xe2: case 0xe3: case 0xe4: case 0xe5: return 'A';
    case 0xc7: case 0xe7: case 0x10c: case 0x10d: return 'C';
    case 0x10e: case 0x10f: return 'D';
    case 0xc8: case 0xc9: case 0xca: case 0xcb: case 0xe8: case 0xe9:
    case 0xea: case 0xeb: case 0x11a: case 0x11b: return 'E';
    case 0xcc: case 0xcd: case 0xce: case 0xcf: case 0xec: case 0xed: case 0xee: case 0xef: return 'I';
    case 0xd1: case 0xf1: case 0x147: case 0x148: return 'N';
    case 0xd2: case 0xd3: case 0xd4: case 0xd5: case 0xd6:
    case 0xf2: case 0xf3: case 0xf4: case 0xf5: case 0xf6: return 'O';
    case 0x158: case 0x159: return 'R';
    case 0x160: case 0x161: return 'S';
    case 0x164: case 0x165: return 'T';
    case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xf9: case 0xfa:
    case 0xfb: case 0xfc: case 0x16e: case 0x16f: return 'U';
    case 0xdd: case 0xfd: case 0xff: case 0x178: return 'Y';
    case 0x17d: case 0x17e: return 'Z';
    case 0x152: case 0x153: *pending='E'; return 'O';
    case 0xc6: case 0xe6: *pending='E'; return 'A';
    case 0xdf: *pending='S'; return 'S';
    default: return cp<128 ? (char)cp : '?';
    }
}
static void text(struct inq_scene *s, int x, int y, const char *p, struct inq_rgba8 c)
{
    struct inq_surface_view atlas = font_atlas();
    char pending=0;
    for (unsigned n=0; (*p || pending) && n<38; ++n, x+=6) {
        unsigned char ch=(unsigned char)next_glyph(&p,&pending); int k=-1;
        if (ch>='0' && ch<='9') k=ch-'0'; else if (ch>='A' && ch<='Z') k=10+ch-'A';
        else if(ch=='+') k=36; else if(ch=='-') k=37; else if(ch=='.') k=38; else if(ch!=' ') k=39;
        if(k<0) continue;
        struct inq_rect_i32 src = {k * 5, 0, 5u, 7u};
        struct inq_rect_i32 dst = {x, y, 5u, 7u};
        (void)inq_scene_push_sprite(s, 3u, 62, atlas, src, dst, c, false);
    }
}
static bool hit(struct inq_rect_i32 r,int x,int y)
{ return x>=r.x && y>=r.y && (int64_t)x<(int64_t)r.x+r.w && (int64_t)y<(int64_t)r.y+r.h; }
static struct inq_rect_i32 belt_rect(uint32_t vh,int i)
{ return (struct inq_rect_i32){10+i*28,(int32_t)(vh?vh:600)-134,26,22}; }
static struct inq_rect_i32 weapon_rect(uint32_t vh,int i)
{ return (struct inq_rect_i32){150+i*24,(int32_t)(vh?vh:600)-134,22,22}; }
int32_t inq_hud_qol_hit_quick_belt(uint32_t vw,uint32_t vh,int32_t x,int32_t y)
{ (void)vw; for(int i=0;i<5;++i) if(hit(belt_rect(vh,i),x,y)) return i; return -1; }
int32_t inq_hud_qol_hit_weapon_set(uint32_t vw,uint32_t vh,int32_t x,int32_t y)
{ (void)vw; for(int i=0;i<3;++i) if(hit(weapon_rect(vh,i),x,y)) return i; return -1; }
static void belt_strip(struct inq_scene *s,const struct inq_world *w,uint32_t vh,bool weapons)
{
    static const char *const fallback[3] = {"LektvarZivota", "LektvarMany", "LektvarStaminy"};
    const struct inq_rgba8 gold={210,175,90,240}, dark={20,17,22,220}, white={245,245,240,255};
    for(int i=0;i<5;++i) {
        struct inq_rect_i32 r=belt_rect(vh,i); char label[16];
        rect(s,60,r.x,r.y,r.w,r.h,gold); rect(s,61,r.x+1,r.y+1,r.w-2,r.h-2,dark);
        snprintf(label,sizeof label,"%d",i+1); text(s,r.x+2,r.y+2,label,gold);
        const char *item_id=w->quick_belt[i][0]?w->quick_belt[i]:(i<3?fallback[i]:"");
        if(item_id[0]) {
            uint64_t count=0;
            for(size_t j=0;j<w->inventory_count && j<INQ_WORLD_MAX_INVENTORY;++j)
                if(eq_ci(w->inventory[j].item_id,item_id)) count+=w->inventory[j].count;
            const struct inq_item_def *def=w->has_itm_db?inq_itm_find(&w->itm_db,item_id):NULL;
            if(def && def->type==3) {
                int p=def->potion_type; label[0]=p==1?'B':p==2?'G':'R'; label[1]='\0';
                text(s,r.x+10,r.y+2,label,p==1?(struct inq_rgba8){80,140,255,255}:p==2?(struct inq_rgba8){80,220,100,255}:(struct inq_rgba8){240,75,75,255});
            } else { snprintf(label,sizeof label,"%.2s",item_id); text(s,r.x+10,r.y+2,label,white); }
            snprintf(label,sizeof label,"%llu",(unsigned long long)(count>999?999:count));
            text(s,r.x+2,r.y+12,label,white);
        }
    }
    if(weapons) for(int i=0;i<3;++i) {
        struct inq_rect_i32 r=weapon_rect(vh,i); char label[3]={'W',(char)('1'+i),'\0'};
        rect(s,60,r.x,r.y,r.w,r.h,i==w->active_weapon_set?gold:white);
        rect(s,61,r.x+1,r.y+1,r.w-2,r.h-2,dark); text(s,r.x+5,r.y+7,label,i==w->active_weapon_set?gold:white);
    }
}
static struct inq_rect_i32 sort_rect(uint32_t vw,uint32_t vh)
{ (void)vh; return (struct inq_rect_i32){(int32_t)vw/2+40,30,44,16}; }
bool inq_hud_qol_hit_inv_sort(uint32_t vw,uint32_t vh,int32_t x,int32_t y)
{ return hit(sort_rect(vw?vw:800,vh),x,y); }
int32_t inq_hud_qol_hit_radial(uint32_t vw,uint32_t vh,int32_t x,int32_t y)
{
    double dx=x-(int32_t)(vw?vw:800)/2, dy=y-(int32_t)(vh?vh:600)/2;
    double d=dx*dx+dy*dy; if(d<32*32 || d>100*100) return -1;
    int n=(int)floor((atan2(dx,-dy)+0.3926990817)/0.7853981634); return (n+8)%8;
}
struct loot_label { struct inq_rect_i32 rect; size_t item; };
static void hud_shake(const struct inq_world *w, int *sx, int *sy)
{
    *sx=*sy=0;
    if (!w->combat_feedback_enabled || w->cam_shake_s<=0.0f) return;
    float magnitude=fminf(fmaxf(w->cam_shake_mag,0.0f),8.0f);
    float decay=fminf(w->cam_shake_s/0.12f,1.0f), env=decay*decay;
    float phase=w->cam_shake_s*75.0f+(float)w->cam_shake_seq*1.618f;
    *sx=(int)(sinf(phase)*magnitude*env);
    *sy=(int)(sinf(phase+1.570796327f)*magnitude*env);
}
static size_t compute_loot_rects(const struct inq_world *w,uint32_t vw,uint32_t vh,
                                 int cx,int cy,struct loot_label placed[32])
{
    int sx,sy; hud_shake(w,&sx,&sy);
    size_t count=0;
    for(size_t i=0;i<w->ground_item_count && i<1024u && count<32u;++i) {
        const struct inq_world_item *it=&w->ground_items[i];
        if(it->collected) continue;
        int64_t px=(int64_t)it->x-cx-sx, py=(int64_t)it->y-cy-sy;
        if(px < -120 || py < -120 || px >= (int64_t)vw+120 || py >= (int64_t)vh+120) continue;
        const char *name=it->vis_name[0]?it->vis_name:(it->item_id[0]?it->item_id:"GOLD");
        size_t len=0; char pending=0;
        while ((*name || pending) && len<38) { (void)next_glyph(&name,&pending); ++len; }
        int64_t x=px-(int64_t)(len*6+8)/2, y=py-20;
        struct inq_rect_i32 r={(int32_t)(x<INT32_MIN?INT32_MIN:x>INT32_MAX?INT32_MAX:x),
                               (int32_t)(y<INT32_MIN?INT32_MIN:y>INT32_MAX?INT32_MAX:y),(uint32_t)(len*6+8),14};
        for(size_t j=0,bumps=0;j<count && bumps<32u;) {
            const struct inq_rect_i32 p=placed[j].rect;
            if((int64_t)r.x<(int64_t)p.x+p.w &&
               (int64_t)p.x<(int64_t)r.x+r.w && (int64_t)r.y<(int64_t)p.y+p.h &&
               (int64_t)p.y<(int64_t)r.y+r.h) { y=(int64_t)p.y-14; r.y=(int32_t)(y<INT32_MIN?INT32_MIN:y); ++bumps; j=0; }
            else ++j;
        }
        placed[count++]=(struct loot_label){r,i};
    }
    return count;
}
int32_t inq_hud_qol_hit_loot_label(const struct inq_world *w,uint32_t vw,uint32_t vh,int32_t x,int32_t y,bool active)
{
    if(!w || !active || !w->ground_items) return -1;
    if(!vw) vw=800;
    if(!vh) vh=600;
    int cx,cy; inq_world_render_cam(w,&cx,&cy);
    struct loot_label placed[32]; size_t count=compute_loot_rects(w,vw,vh,cx,cy,placed);
    for(size_t i=0;i<count;++i) if(hit(placed[i].rect,x,y)) return (int32_t)placed[i].item;
    return -1;
}
static void marker(struct inq_scene *s,const struct inq_world *w,int x,int y,int wx,int wy,struct inq_rgba8 c,bool player)
{
    int u,v; inq_world_automap_world_to_uv(w,wx,wy,&u,&v);
    if(u>=0 && u<1024 && v>=0 && v<768 &&
       (player || inq_world_automap_cell_revealed(w,(uint32_t)(u*INQ_AUTOMAP_FOG_W/1024),(uint32_t)(v*INQ_AUTOMAP_FOG_H/768))))
        rect(s,61,x+u*150/1024,y+v*110/768,3,3,c);
}
void inq_hud_qol_render(struct inq_scene *s,const struct inq_world *w,uint32_t vw,uint32_t vh,int32_t screen,int32_t mx,int32_t my,const struct inq_hud_qol_opts *o,const struct inq_eternal_state *eternal)
{
    if (!s || !w || !o) return;
    if (!vw) vw=800;
    if (!vh) vh=600;
    const struct inq_rgba8 gold={210,175,90,240}, dark={20,17,22,220}, white={245,245,240,255};
    int cx,cy; inq_world_render_cam(w,&cx,&cy);
    if(screen==1) {
        belt_strip(s,w,vh,false);
        struct inq_rect_i32 r=sort_rect(vw,vh); rect(s,60,r.x,r.y,r.w,r.h,gold); rect(s,61,r.x+1,r.y+1,r.w-2,r.h-2,dark); text(s,r.x+10,r.y+4,"SORT",white);
        int32_t i=inq_world_inv_row_at(w,vw,vh,0,mx,my);
        if(w->has_itm_db && w->itm_db.items && i>=0 && (size_t)i<w->inventory_count && (size_t)i<INQ_WORLD_MAX_INVENTORY) {
            const struct inq_item_def *item=inq_itm_find(&w->itm_db,w->inventory[i].item_id);
            /* Equipment types follow slot_for_type in src/sim/world_combat.c. */
            if(item && (item->type==0 || item->type==7 || item->type==8 || item->type==9 || item->type==10 || item->type==11 || item->type==12 || item->type==1 || item->type==2)) {
                bool weapon=item->type==2;
                enum inq_equip_slot slot=weapon?INQ_EQUIP_WEAPON:item->type==1?INQ_EQUIP_SHIELD:
                    item->type==7?INQ_EQUIP_HELM:item->type==8?INQ_EQUIP_BOOTS:
                    item->type==9?INQ_EQUIP_GLOVES:item->type==10?INQ_EQUIP_AMULET:
                    item->type==11?(!w->equip[INQ_EQUIP_RING][0]?INQ_EQUIP_RING:
                        (!w->equip[INQ_EQUIP_RING2][0]?INQ_EQUIP_RING2:INQ_EQUIP_RING)):
                    item->type==12?INQ_EQUIP_BELT:INQ_EQUIP_ARMOR;
                const char *id=w->equip[slot];
                const struct inq_item_def *equipped=id[0]?inq_itm_find(&w->itm_db,id):NULL;
                int64_t value=weapon?((int64_t)item->hit_min+item->hit_max)/2:item->quality;
                int64_t old=equipped?(weapon?((int64_t)equipped->hit_min+equipped->hit_max)/2:equipped->quality):0;
                int64_t delta=value-old; char b[48];
                snprintf(b,sizeof b,"%+lld %s",(long long)delta,weapon?"DMG":"DEF");
                rect(s,60,r.x,r.y+19,110,15,dark);
                text(s,r.x+4,r.y+23,b,delta>=0?(struct inq_rgba8){80,225,110,255}:(struct inq_rgba8){235,70,70,255});
            }
        }
        return;
    }
    if(screen!=0) return;
    if(o->floating_combat_text || o->combat_feedback_fx) belt_strip(s,w,vh,true);
    if(o->floating_combat_text) for(size_t i=0;i<INQ_FLOAT_TEXT_MAX;++i) {
        const struct inq_float_text *t=&w->float_texts[i]; if(!t->active||t->max_s<=0||t->age_s>=t->max_s) continue;
        static const struct inq_rgba8 colors[]={{255,255,255,255},{255,215,55,255},{235,55,65,255},{160,160,160,255},{40,230,130,255},{80,225,255,255},{255,185,55,255},{165,245,130,255}};
        unsigned k=(unsigned)t->kind; if(k>=8) k=0; struct inq_rgba8 c=colors[k]; c.a=(uint8_t)(255.0f*fmaxf(0,1-t->age_s/t->max_s));
        char buf[64]; if(t->label[0]) snprintf(buf,sizeof buf,"%s",t->label); else if(k==3) snprintf(buf,sizeof buf,"MISS"); else snprintf(buf,sizeof buf,k==5?"+%d XP":k==6?"+%d G":"%d",t->value);
        int sx,sy; hud_shake(w,&sx,&sy);
        float u=fminf(fmaxf(t->age_s/t->max_s,0.0f),1.0f);
        float rise=24.0f*(1.0f-(1.0f-u)*(1.0f-u));
        float draw_y=(float)t->wy-(float)cy-(float)sy-rise;
        uint32_t first=s->count;
        text(s,(int)t->wx-cx-sx,(int)floorf(draw_y),buf,c);
        inq_scene_apply_subpixel_range(s,first,0.0f,draw_y-floorf(draw_y));
    }
    int ni=w->hover_npc_idx; if(ni<0 || (size_t)ni>=w->npc_count) { ni=-1; for(size_t i=0;i<w->npc_count;++i) {
        int64_t dx=(int64_t)w->npcs[i].x-cx-mx, dy=(int64_t)w->npcs[i].y-cy-my;
        if(!w->npcs[i].dead && dx>-24 && dx<24 && dy>-40 && dy<40) {ni=(int)i;break;}
    } }
    if(ni>=0 && (size_t)ni<w->npc_count) { const struct inq_world_npc *n=&w->npcs[ni]; int x=(int)vw/2-130; char b[96];
        unsigned h=n->eternal_affix_mask?46:38;
        rect(s,60,x,8,260,h,gold); rect(s,61,x+1,9,258,h-2,dark); snprintf(b,sizeof b,"%.26s  LV %d",n->vis_name[0]?n->vis_name:n->id,n->level); text(s,x+8,13,b,white);
        rect(s,61,x+8,27,244,10,(struct inq_rgba8){45,30,30,255}); if(n->max_hp>0 && n->hp>0) { int hp=n->hp<n->max_hp?n->hp:n->max_hp; rect(s,62,x+9,28,(unsigned)((int64_t)hp*242/n->max_hp),8,n->hostile?(struct inq_rgba8){190,40,45,255}:(struct inq_rgba8){75,180,90,255}); }
        if(n->eternal_affix_mask) {
            snprintf(b,sizeof b,"%s%s%s%s%s",n->eternal_affix_mask&INQ_MUT_BLOOD_MOON?"BLOOD ":"",n->eternal_affix_mask&INQ_MUT_UNHOLY_AURA?"UNHOLY ":"",n->eternal_affix_mask&INQ_MUT_CURSED_GROUND?"CURSED ":"",n->eternal_affix_mask&INQ_MUT_HERETIC_SWARM?"SWARM ":"",n->eternal_affix_mask&INQ_MUT_ARCANE_SURGE?"ARCANE":"");
            text(s,x+8,40,b,gold);
        }
    }
    if((o->loot_labels||w->loot_labels_toggle) && w->ground_items) {
        struct loot_label placed[32]; size_t count=compute_loot_rects(w,vw,vh,cx,cy,placed);
        for(size_t i=0;i<count;++i) { const struct inq_world_item *it=&w->ground_items[placed[i].item]; struct inq_rect_i32 r=placed[i].rect; if((int64_t)r.x+r.w<0||(int64_t)r.y+r.h<0||(int64_t)r.x>=vw||(int64_t)r.y>=vh) continue; const char *label=it->vis_name[0]?it->vis_name:(it->item_id[0]?it->item_id:"GOLD"); rect(s,60,r.x,r.y,r.w,r.h,dark); text(s,r.x+4,r.y+3,label,it->kind==0?gold:white); }
    }
    if(o->corner_minimap||w->corner_minimap_open) { int x=(int)vw-168,y=(eternal||o->eternal_heresy_active)?54:12; rect(s,58,x,y,156,116,o->eternal_heresy_active?(struct inq_rgba8){190,40,55,220}:gold); rect(s,59,x+2,y+2,152,112,dark);
        for(unsigned gy=0;gy<INQ_AUTOMAP_FOG_H;gy+=2) for(unsigned gx=0;gx<INQ_AUTOMAP_FOG_W;gx+=2) if(inq_world_automap_cell_revealed(w,gx,gy)) rect(s,60,x+3+(int)(gx*150/INQ_AUTOMAP_FOG_W),y+3+(int)(gy*110/INQ_AUTOMAP_FOG_H),2,2,(struct inq_rgba8){125,110,90,130});
        for(size_t i=0;i<w->object_count;++i) if(w->objects[i].kind==INQ_OBJ_PORTAL) marker(s,w,x+3,y+3,w->objects[i].x,w->objects[i].y,(struct inq_rgba8){40,220,235,255},false);
        for(size_t i=0;i<w->npc_count;++i) if(!w->npcs[i].dead) marker(s,w,x+3,y+3,w->npcs[i].x,w->npcs[i].y,w->npcs[i].hostile?(struct inq_rgba8){240,60,55,255}:gold,false);
        marker(s,w,x+3,y+3,w->player_x,w->player_y,(struct inq_rgba8){190,255,255,255},true);
    }
    if(w->radial_wheel_open) { static const char *labels[]={"SPELL 1","SPELL 2","SPELL 3","SPELL 4","HP POT","MP POT","ANTIDOTE","LOOT"}; for(int i=0;i<8;++i) { double a=i*0.7853981634; int x=(int)vw/2+(int)(sin(a)*68)-23,y=(int)vh/2-(int)(cos(a)*68)-7; rect(s,60,x,y,48,15,i==w->radial_selected?gold:dark); text(s,x+3,y+4,labels[i],white); } }
}
