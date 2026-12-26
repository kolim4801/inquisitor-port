/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui/side_borders.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *left_bg_rgba;
static int bg_panel_w, bg_panel_h;
static uint64_t bg_hash;
static uint64_t rendered_static_hash;

/* Five columns, least significant bit at the top. */
static const uint8_t font[][5] = {
 {126,17,17,17,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},
 {127,73,73,73,65},{127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},
 {65,65,127,65,65},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},
 {127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},{127,9,9,9,6},
 {62,65,81,33,94},{127,9,25,41,70},{70,73,73,73,49},{1,1,127,1,1},
 {63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},
 {7,8,112,8,7},{97,81,73,69,67},
 {62,81,73,69,62},{0,66,127,64,0},{66,97,81,73,70},{33,65,69,75,49},
 {24,20,18,127,16},{39,69,69,69,57},{60,74,73,73,48},{1,113,9,5,3},
 {54,73,73,73,54},{6,73,73,41,30}
};
static const uint8_t *glyph(char c) {
    static const uint8_t blank[5]={0}, dash[5]={8,8,8,8,8}, plus[5]={8,8,62,8,8},
        colon[5]={0,54,54,0,0}, slash[5]={32,16,8,4,2}, dot[5]={0,96,96,0,0},
        lp[5]={0,28,34,65,0}, rp[5]={0,65,34,28,0}, pct[5]={35,19,8,100,98};
    if(c>='A'&&c<='Z') return font[c-'A'];
    if(c>='0'&&c<='9') return font[26+c-'0'];
    switch(c){case '-':return dash;case '+':return plus;case ':':return colon;case '/':return slash;case '.':return dot;case '(':return lp;case ')':return rp;case '%':return pct;default:return blank;}
}
static void pixel(uint8_t *p,int w,int h,int x,int y,int r,int g,int b) {
    size_t i; if(x<0||y<0||x>=w||y>=h)return; i=((size_t)y*(size_t)w+(size_t)x)*4; p[i]=(uint8_t)r;p[i+1]=(uint8_t)g;p[i+2]=(uint8_t)b;p[i+3]=255;
}
static void rect(uint8_t *p,int w,int h,int x,int y,int rw,int rh,int r,int g,int b) {
    int a, v; for(v=y;v<y+rh;v++)for(a=x;a<x+rw;a++)pixel(p,w,h,a,v,r,g,b);
}
static void line(uint8_t *p,int w,int h,int x0,int y0,int x1,int y1,int r,int g,int b) {
    int dx=abs(x1-x0),sx=x0<x1?1:-1,dy=-abs(y1-y0),sy=y0<y1?1:-1,e=dx+dy;
    for(;;){int e2;pixel(p,w,h,x0,y0,r,g,b);if(x0==x1&&y0==y1)break;e2=2*e;if(e2>=dy){e+=dy;x0+=sx;}if(e2<=dx){e+=dx;y0+=sy;}}
}
static void text(uint8_t *p,int w,int h,int cx,int y,const char *s,int scale,int r,int g,int b) {
    size_t n=strlen(s),i; int x=cx-(int)(n*6u*(unsigned)scale-scale)/2, a,v,k;
    for(k=1;k>=0;k--)for(i=0;i<n;i++){const uint8_t *f=glyph(s[i]);for(a=0;a<5;a++)for(v=0;v<7;v++)if(f[a]&(1u<<v))rect(p,w,h,x+(int)i*6*scale+a*scale+k,y+v*scale+k,scale,scale,k?0:r,k?0:g,k?0:b);}
}
static void circle(uint8_t *p,int w,int h,int cx,int cy,int radius,int r,int g,int b) {
    int x,y; for(y=-radius;y<=radius;y++)for(x=-radius;x<=radius;x++){int d=x*x+y*y;if(d<=radius*radius&&d>=(radius-2)*(radius-2))pixel(p,w,h,cx+x,cy+y,r,g,b);}
}
static void background(uint8_t *p,int w,int h,bool enhanced) {
    if (!enhanced) {
        int x,y; for(y=0;y<h;y++)for(x=0;x<w;x++){int v=17+(y*9/h)+((x%37)<3?5:0)+((x*13+y*7)%29==0?2:0);pixel(p,w,h,x,y,v,v+1,v+2);}
        rect(p,w,h,4,4,w-8,2,113,82,39);rect(p,w,h,4,h-6,w-8,2,76,55,31);
        rect(p,w,h,4,4,2,h-8,107,77,39);rect(p,w,h,w-6,4,2,h-8,67,48,29);
        rect(p,w,h,10,10,1,h-20,58,50,37);rect(p,w,h,w-11,10,1,h-20,58,50,37);
        for(y=14;y<h;y+=h-29)for(x=14;x<w;x+=w-29){circle(p,w,h,x,y,3,155,117,57);pixel(p,w,h,x,y,205,158,76);}
        line(p,w,h,16,63,w/2,16,111,80,40);line(p,w,h,w/2,16,w-16,63,111,80,40);
        line(p,w,h,19,65,w/2,21,62,54,39);line(p,w,h,w/2,21,w-19,65,62,54,39);
        return;
    }
    for (int y = 0; y < h; ++y) {
        int depth = (h - y) * 32 / h;
        int torch = depth * depth / 64;
        for (int x = 0; x < w; ++x) {
            uint32_t grain = (uint32_t)(x + y / 3) * UINT32_C(0x9e3779b9) ^
                             (uint32_t)y * UINT32_C(0x85ebca6b);
            grain ^= grain >> 15;
            int cut = (x + y / 4 + (int)(grain & 3u)) % 23;
            int edge = x < w - 1 - x ? x : w - 1 - x;
            int bevel = edge < 14 ? (14 - edge) / 2 : 0;
            int stone = 23 - bevel + (int)((grain >> 5) & 3u);
            stone += cut == 0 ? -4 : cut == 1 ? 2 : 0;
            pixel(p, w, h, x, y, stone + torch,
                  stone + torch * 2 / 3, stone + 2 + torch / 4);
        }
    }
    rect(p,w,h,4,4,w-8,2,126,91,49);rect(p,w,h,4,h-6,w-8,2,78,54,34);
    rect(p,w,h,4,4,2,h-8,112,79,44);rect(p,w,h,w-6,4,2,h-8,74,51,32);
    rect(p,w,h,10,10,1,h-20,58,50,37);rect(p,w,h,w-11,10,1,h-20,58,50,37);
    for (int side = 0; side < 2; ++side) {
        int x = side ? w - 6 : 5;
        int dx = side ? -1 : 1;
        for (int end = 0; end < 2; ++end) {
            int y = end ? h - 6 : 5;
            int dy = end ? -1 : 1;
            line(p,w,h,x,y,x+19*dx,y,163,116,65);
            line(p,w,h,x,y,x,y+19*dy,139,92,50);
            line(p,w,h,x+dx,y+8*dy,x+8*dx,y+dy,184,137,77);
            line(p,w,h,x+2*dx,y+9*dy,x+9*dx,y+2*dy,89,58,36);
            circle(p,w,h,x+9*dx,y+9*dy,3,155,117,57);
            pixel(p,w,h,x+9*dx,y+9*dy,205,158,76);
        }
    }
    line(p,w,h,16,63,w/2,16,111,80,40);line(p,w,h,w/2,16,w-16,63,111,80,40);
    line(p,w,h,19,65,w/2,21,62,54,39);line(p,w,h,w/2,21,w-19,65,62,54,39);
}
static void add(struct inq_side_borders *s,int side,int x,int y,int w,int h,enum inq_border_action a,const char *label,const char *sub,bool lit) {
    struct inq_border_button *b; if(s->button_counts[side]>=INQ_BORDER_MAX_BTNS)return;
    b=&s->buttons[side][s->button_counts[side]++];b->x=x;b->y=y;b->w=w;b->h=h;b->action=a;
    snprintf(b->label,sizeof b->label,"%s",label);snprintf(b->sub,sizeof b->sub,"%s",sub?sub:"");b->lit=lit;
}
static void button_draw(struct inq_side_borders *s,int side,size_t i) {
    struct inq_border_button *b=&s->buttons[side][i];uint8_t *p=side?s->right_rgba:s->left_rgba;int y,pressed=s->pressed_side==side&&s->pressed_idx==(int)i;
    rect(p,s->panel_w,600,b->x,b->y,b->w,b->h,b->lit?205:123,b->lit?155:90,b->lit?62:46);
    rect(p,s->panel_w,600,b->x+1,b->y+1,b->w-2,b->h-2,15,14,13);
    for(y=2;y<b->h-2;y++){int v=pressed?27:45-y*14/b->h;rect(p,s->panel_w,600,b->x+2,b->y+y,b->w-4,1,v,v+2,v+3);}
    text(p,s->panel_w,600,b->x+b->w/2,b->y+(b->sub[0]?7:(b->h-7)/2)+pressed,b->label,1,220,200,153);
    if(b->sub[0])text(p,s->panel_w,600,b->x+b->w/2,b->y+20+pressed,b->sub,1,168,143,96);
}
static void stick_draw(struct inq_side_borders *s) {
    uint8_t *p=s->left_rgba;int w=s->panel_w,cx=s->stick_cx,cy=s->stick_cy,r=s->stick_radius,x,y,kx,ky;
    for(y=-r;y<=r;y++)for(x=-r;x<=r;x++)if(x*x+y*y<r*r)pixel(p,w,600,cx+x,cy+y,20+(y+r)*8/(2*r),21,22);
    circle(p,w,600,cx,cy,r,167,122,56);circle(p,w,600,cx,cy,r-4,85,66,40);
    line(p,w,600,cx-r+8,cy,cx+r-8,cy,71,63,46);line(p,w,600,cx,cy-r+8,cx,cy+r-8,71,63,46);
    for(y=-1;y<=1;y++)for(x=-1;x<=1;x++)if(x||y){int ax=cx+x*(r-8)*((x&&y)?7:10)/10,ay=cy+y*(r-8)*((x&&y)?7:10)/10;rect(p,w,600,ax-2,ay-2,5,5,155,114,55);}
    kx=cx+(int)(s->stick_nx*(r-17));ky=cy+(int)(s->stick_ny*(r-17));
    for(y=-12;y<=12;y++)for(x=-12;x<=12;x++)if(x*x+y*y<=144)pixel(p,w,600,kx+x,ky+y,151-y*2,106-y,48);
    circle(p,w,600,kx,ky,12,210,165,83);
}
void inq_side_borders_init(struct inq_side_borders *s){if(s){memset(s,0,sizeof *s);s->pressed_side=s->pressed_idx=-1;}}
void inq_side_borders_destroy(struct inq_side_borders *s){if(s){free(s->left_rgba);free(s->right_rgba);free(left_bg_rgba);left_bg_rgba=NULL;bg_panel_w=bg_panel_h=0;bg_hash=rendered_static_hash=0;inq_side_borders_init(s);}}
size_t inq_side_borders_button_count(const struct inq_side_borders *s,enum inq_display_region r){return s&&(r==INQ_REGION_LEFT||r==INQ_REGION_RIGHT)?s->button_counts[r==INQ_REGION_RIGHT]:0;}
const struct inq_border_button *inq_side_borders_button_at(const struct inq_side_borders *s,enum inq_display_region r,size_t i){return i<inq_side_borders_button_count(s,r)?&s->buttons[r==INQ_REGION_RIGHT][i]:NULL;}
bool inq_side_borders_update(struct inq_side_borders *s,const struct inq_border_state *st) {
    struct inq_hash64 hash;uint64_t hv;int w,half,side;size_t i;char a[16],b[16];const char *styles[]={"LIN","SHP","INT","XBR"};const char *classes[]={"PALADIN","PRIEST","THIEF"};
    const char *titles[]={"UI","INVENTORY","JOURNAL","MAP","CHARACTER","SPELLS","DIALOG","SHOP","LOOT","OPTIONS"};
    if(!s||!st)return false;
    if(st->mode==INQ_BORDERS_OFF){s->button_counts[0]=s->button_counts[1]=0;s->stick_radius=0;inq_side_borders_cancel(s,NULL,NULL,NULL);s->state_hash=0;return true;}
    {double d=(double)st->border_px_w*600.0/(st->game_h>0?st->game_h:1);w=d<96?96:d>180?180:(int)(d+0.5);}
    inq_hash64_init(&hash);
#define H(v) inq_hash64_i64_le(&hash,(int64_t)(v))
    H(st->context);H(st->mode);H(st->display_opts.filter);H(st->display_opts.crt_scanlines);H(st->display_opts.curved_screen);H(st->display_opts.stretch_fill);H(st->display_opts.borders);H(st->display_opts.enhanced_gfx);
    H(st->paused);H(st->running);H(st->stealth);H(st->tap_rmb);H(st->video_paused);H(st->fe_can_back);H(st->eternal_mode);H(st->player_class);H(st->combat_stance);H(st->party_stance);H(st->active_source);
    H(st->hp);H(st->hp_max);H(st->mp);H(st->mp_max);H(st->ui_screen);H(st->fe_screen);H(st->game_w);H(st->game_h);H(st->border_px_w);H(st->border_px_h);H(w);H(s->pressed_side);H(s->pressed_idx);
#undef H
    hv=inq_hash64_finish(&hash);
    { struct inq_hash64 full_hash = hash; uint64_t full_hv;
      inq_hash64_i64_le(&full_hash, (int64_t)(s->stick_nx * 64));
      inq_hash64_i64_le(&full_hash, (int64_t)(s->stick_ny * 64));
      full_hv = inq_hash64_finish(&full_hash);
      if(s->panel_w==w&&s->panel_h==600&&s->left_rgba&&s->right_rgba&&s->state_hash==full_hv)return true;
      if (s->panel_w == w && s->panel_h == 600 && s->left_rgba && s->right_rgba &&
          left_bg_rgba && s->stick_radius > 0 && st->mode == INQ_BORDERS_TOUCH &&
          st->context == INQ_BORDER_CTX_GAMEPLAY && rendered_static_hash == hv && s->state_hash != 0 &&
          s->stick_radius == (w - 28 < 128 ? w - 28 : 128) / 2) {
          int r = s->stick_radius + 16;
          int x0 = s->stick_cx - r, y0 = s->stick_cy - r;
          int x1 = s->stick_cx + r, y1 = s->stick_cy + r;
          int x, y;
          for (y = y0; y <= y1; ++y) {
              if (y < 0 || y >= s->panel_h) continue;
              for (x = x0; x <= x1; ++x) {
                  if (x >= 0 && x < s->panel_w) {
                      size_t off = ((size_t)y * (size_t)s->panel_w + (size_t)x) * 4;
                      memcpy(s->left_rgba + off, left_bg_rgba + off, 4);
                  }
              }
          }
          stick_draw(s);
          s->state_hash = full_hv;
          s->generation++;
          return true;
      }
    }
    if(s->panel_w!=w||s->panel_h!=600||!s->left_rgba||!s->right_rgba){size_t n=(size_t)w*600*4;uint8_t *l=malloc(n),*r=malloc(n);if(!l||!r){free(l);free(r);return false;}free(s->left_rgba);free(s->right_rgba);s->left_rgba=l;s->right_rgba=r;s->panel_w=w;s->panel_h=600;}
    if (!left_bg_rgba || bg_panel_w != w || bg_panel_h != 600 ||
        bg_hash != (uint64_t)st->display_opts.enhanced_gfx) {
        uint8_t *new_bg = malloc((size_t)w * 600 * 4);
        if (!new_bg) return false;
        background(new_bg, w, 600, st->display_opts.enhanced_gfx);
        free(left_bg_rgba);
        left_bg_rgba = new_bg;
        bg_panel_w = w;
        bg_panel_h = 600;
        bg_hash = (uint64_t)st->display_opts.enhanced_gfx;
    }
    s->button_counts[0]=s->button_counts[1]=0;s->stick_radius=0;half=(w-30)/2;
#define FULL(side,y,h,act,label,sub,lit) add(s,side,12,y,w-24,h,act,label,sub,lit)
#define PAIR(side,col,y,act,label,sub,lit) add(s,side,12+(col)*(half+6),y,half,34,act,label,sub,lit)
    memcpy(s->left_rgba,left_bg_rgba,(size_t)w*600*4);background(s->right_rgba,w,600,st->display_opts.enhanced_gfx);
    if(st->mode==INQ_BORDERS_ART){FULL(0,548,30,INQ_BORDER_ACT_CYCLE_STYLE,"STYLE","",false);for(side=0;side<2;side++){uint8_t *p=side?s->right_rgba:s->left_rgba;line(p,w,600,22,510,22,180,83,68,46);line(p,w,600,22,180,w/2,115,83,68,46);line(p,w,600,w/2,115,w-22,180,83,68,46);line(p,w,600,w-22,180,w-22,510,83,68,46);}}
    else if(st->context==INQ_BORDER_CTX_GAMEPLAY){
        FULL(0,82,34,INQ_BORDER_ACT_TOGGLE_PAUSE,"PAUSE","",st->paused);
        snprintf(a,sizeof a,"S%u",(unsigned)st->combat_stance);snprintf(b,sizeof b,"P%u",(unsigned)st->party_stance);
        PAIR(0,0,124,INQ_BORDER_ACT_TOGGLE_RUN,"RUN","",st->running);PAIR(0,1,124,INQ_BORDER_ACT_CYCLE_STANCE,"STANCE",a,false);
        PAIR(0,0,166,INQ_BORDER_ACT_CYCLE_PARTY_STANCE,"PARTY",b,false);PAIR(0,1,166,INQ_BORDER_ACT_TOGGLE_STEALTH,"HIDE","",st->stealth);
        s->stick_cx=w/2;s->stick_cy=404;s->stick_radius=(w-28<128?w-28:128)/2;
        PAIR(0,0,548,INQ_BORDER_ACT_CYCLE_STYLE,"STYLE",styles[(unsigned)st->display_opts.filter<4?(unsigned)st->display_opts.filter:0],false);PAIR(0,1,548,INQ_BORDER_ACT_TOGGLE_CRT_CURVE,"CRT",st->display_opts.curved_screen?"CRV":"",st->display_opts.crt_scanlines||st->display_opts.curved_screen);
        PAIR(1,0,124,INQ_BORDER_ACT_TOGGLE_MAP,"MAP","",st->ui_screen==3);PAIR(1,1,124,INQ_BORDER_ACT_TOGGLE_SPELLS,"SPELLS","",st->ui_screen==5);
        PAIR(1,0,166,INQ_BORDER_ACT_DEFEND,"DEF","",false);PAIR(1,1,166,INQ_BORDER_ACT_STRIKE_OR_STEAL,st->player_class==2?"STEAL":"STRK","",false);
        PAIR(1,0,208,INQ_BORDER_ACT_QUICKSAVE,"QSAVE","",false);PAIR(1,1,208,INQ_BORDER_ACT_TOGGLE_TAP_RMB,st->tap_rmb?"TAP:R":"TAP:L","",st->tap_rmb);
        FULL(1,270,80,INQ_BORDER_ACT_QUICK_CAST,"CAST","",false);PAIR(1,0,548,INQ_BORDER_ACT_OPEN_SAVE,"SAVE","",false);PAIR(1,1,548,INQ_BORDER_ACT_OPEN_MENU,"MENU","",false);
        PAIR(1,0,370,INQ_BORDER_ACT_LOOT_NEARBY,"LOOT","",false);PAIR(1,1,370,INQ_BORDER_ACT_TOGGLE_MINIMAP,"MMAP","",false);
        PAIR(1,0,412,INQ_BORDER_ACT_TOGGLE_RADIAL,"RADL","",false);PAIR(1,1,412,INQ_BORDER_ACT_OPEN_ETERNAL_HUB,st->eternal_mode?"ETRN":"CODX","",false);
    }else if(st->context==INQ_BORDER_CTX_MODAL){FULL(0,100,34,INQ_BORDER_ACT_CYCLE_STYLE,"STYLE","",false);FULL(0,148,34,INQ_BORDER_ACT_CLOSE_MODAL,"CLOSE","",false);FULL(1,100,34,INQ_BORDER_ACT_NEXT_TAB,"NEXT TAB","",false);PAIR(1,0,148,INQ_BORDER_ACT_SCROLL_UP,"UP","",false);PAIR(1,1,148,INQ_BORDER_ACT_SCROLL_DOWN,"DOWN","",false);}
    else if(st->context==INQ_BORDER_CTX_CUTSCENE){FULL(0,100,34,INQ_BORDER_ACT_CYCLE_STYLE,"STYLE","",false);FULL(1,100,34,INQ_BORDER_ACT_TOGGLE_PAUSE,st->video_paused?"PLAY":"PAUSE","",st->video_paused);FULL(1,148,34,INQ_BORDER_ACT_SKIP_CUTSCENE,"SKIP","",false);}
    else {FULL(0,130,34,INQ_BORDER_ACT_CYCLE_STYLE,"STYLE","",false);FULL(0,172,34,INQ_BORDER_ACT_TOGGLE_CRT_CURVE,"CRT+CRV","",st->display_opts.crt_scanlines||st->display_opts.curved_screen);FULL(0,214,34,INQ_BORDER_ACT_CYCLE_BORDERS,"BORDERS","",false);if(st->fe_can_back)FULL(1,548,34,INQ_BORDER_ACT_BACK,"BACK","",false);}
#undef FULL
#undef PAIR
    text(s->left_rgba,w,600,w/2,48,st->context==INQ_BORDER_CTX_MODAL&&st->mode!=INQ_BORDERS_ART?titles[st->ui_screen>=0&&st->ui_screen<10?st->ui_screen:0]:st->context==INQ_BORDER_CTX_CUTSCENE&&st->mode!=INQ_BORDERS_ART?"CUTSCENE":"INQUISITOR",1,211,179,112);
    text(s->right_rgba,w,600,w/2,48,st->mode==INQ_BORDERS_ART||st->context==INQ_BORDER_CTX_GAMEPLAY?classes[st->player_class<3?st->player_class:0]:st->context==INQ_BORDER_CTX_MODAL?"MODAL":st->context==INQ_BORDER_CTX_CUTSCENE?"VIDEO":"DISPLAY",1,211,179,112);
    if(st->mode==INQ_BORDERS_TOUCH&&st->context==INQ_BORDER_CTX_GAMEPLAY){int bar=w-36;int hp=st->hp_max>0?(int)((double)st->hp/st->hp_max*bar):0,mp=st->mp_max>0?(int)((double)st->mp/st->mp_max*bar):0;if(hp<0)hp=0;if(hp>bar)hp=bar;if(mp<0)mp=0;if(mp>bar)mp=bar;rect(s->right_rgba,w,600,18,70,bar,5,45,20,20);rect(s->right_rgba,w,600,18,70,hp,5,160,29,30);rect(s->right_rgba,w,600,18,79,bar,5,20,20,45);rect(s->right_rgba,w,600,18,79,mp,5,37,74,164);stick_draw(s);}
    if(st->mode==INQ_BORDERS_TOUCH&&st->context==INQ_BORDER_CTX_FRONTEND){const char *legend[]={"S+F11 STYLE","C+F11 FILL","A+F11 BRDR","F11 FULL","F12 SHOT"};text(s->left_rgba,w,600,w/2,88,st->active_source==1?"TOUCH":st->active_source==2?"PAD":"KBM",1,183,157,101);snprintf(a,sizeof a,"%dX%d",st->game_w,st->game_h);text(s->right_rgba,w,600,w/2,88,a,1,183,157,101);for(i=0;i<5;i++)text(s->right_rgba,w,600,w/2,130+(int)i*22,legend[i],1,183,157,101);}
    for(side=0;side<2;side++)for(i=0;i<s->button_counts[side];i++)button_draw(s,side,i);
    { struct inq_hash64 full_hash = hash;
      inq_hash64_i64_le(&full_hash, (int64_t)(s->stick_nx * 64));
      inq_hash64_i64_le(&full_hash, (int64_t)(s->stick_ny * 64));
      s->state_hash = inq_hash64_finish(&full_hash); }
    rendered_static_hash=hv;s->generation++;return true;
}

static bool button_contains(const struct inq_border_button *b, double x, double y)
{
    return x >= b->x && y >= b->y && x < (double)b->x + b->w &&
           y < (double)b->y + b->h;
}

static void stick_set(struct inq_side_borders *s, double x, double y, bool release,
                      bool *changed, int8_t *dx, int8_t *dy)
{
    int8_t old_dx = s->stick_dx, old_dy = s->stick_dy;
    double rx = 0.0, ry = 0.0, mag = 0.0;

    if (!release) {
        double radius = s->stick_radius > 12 ? s->stick_radius - 12 : 1;
        rx = (x - s->stick_cx) / radius;
        ry = (y - s->stick_cy) / radius;
        mag = hypot(rx, ry);
        if (mag > 1.0) {
            rx /= mag;
            ry /= mag;
            mag = 1.0;
        }
    }
    s->stick_nx = (float)rx;
    s->stick_ny = (float)ry;
    {
        double deadzone = (old_dx || old_dy) ? 0.16 : 0.22;
        double ax = fabs(rx), ay = fabs(ry), major = ax > ay ? ax : ay;
        double minor = ax > ay ? ay : ax;
        bool was_diagonal = old_dx != 0 && old_dy != 0;
        double diagonal_threshold = was_diagonal ? 0.35 : 0.41;

        s->stick_dx = 0;
        s->stick_dy = 0;
        if (mag >= deadzone) {
            if (major > 0.0 && minor / major >= diagonal_threshold) {
                s->stick_dx = rx < 0.0 ? -1 : 1;
                s->stick_dy = ry < 0.0 ? -1 : 1;
            } else if (ax >= ay) {
                s->stick_dx = rx < 0.0 ? -1 : 1;
            } else {
                s->stick_dy = ry < 0.0 ? -1 : 1;
            }
        }
    }
    if (changed) *changed = s->stick_dx != old_dx || s->stick_dy != old_dy;
    if (dx) *dx = s->stick_dx;
    if (dy) *dy = s->stick_dy;
}

static bool pointer_event(struct inq_side_borders *s, enum inq_display_region region,
                          double x, double y, bool down, bool up, bool mouse,
                          int64_t tid, int64_t fid, enum inq_border_action *action,
                          bool *changed, int8_t *dx, int8_t *dy)
{
    bool panel = region == INQ_REGION_LEFT || region == INQ_REGION_RIGHT;
    int side = region == INQ_REGION_LEFT ? 0 : 1;
    size_t i;

    if (!s) return false;
    if (action) *action = INQ_BORDER_ACT_NONE;
    if (changed) *changed = false;
    if (dx) *dx = s->stick_dx;
    if (dy) *dy = s->stick_dy;

    if (s->stick_active && s->stick_is_mouse == mouse &&
        (mouse || (s->stick_touch_id == tid && s->stick_finger_id == fid))) {
        if (up) s->stick_active = false;
        stick_set(s, x, y, up, changed, dx, dy);
        return true;
    }
    if (s->pressed_side >= 0 && s->pressed_is_mouse == mouse &&
        (mouse || (s->pressed_tid == tid && s->pressed_fid == fid))) {
        if (up) {
            int pressed_side = s->pressed_side, idx = s->pressed_idx;
            if (panel && side == pressed_side && idx >= 0 &&
                (size_t)idx < s->button_counts[pressed_side] &&
                button_contains(&s->buttons[pressed_side][idx], x, y) && action)
                *action = s->buttons[pressed_side][idx].action;
            s->pressed_side = s->pressed_idx = -1;
        }
        return true;
    }
    if (down && panel) {
        if (side == 0 && !s->stick_active && s->stick_radius > 0 &&
            hypot(x - s->stick_cx, y - s->stick_cy) <= (double)s->stick_radius + 8.0) {
            s->stick_active = true;
            s->stick_is_mouse = mouse;
            s->stick_touch_id = tid;
            s->stick_finger_id = fid;
            stick_set(s, x, y, false, changed, dx, dy);
        } else if (s->pressed_side < 0) {
            for (i = 0; i < s->button_counts[side]; i++) {
                if (button_contains(&s->buttons[side][i], x, y)) {
                    s->pressed_side = (int8_t)side;
                    s->pressed_idx = (int8_t)i;
                    s->pressed_is_mouse = mouse;
                    s->pressed_tid = tid;
                    s->pressed_fid = fid;
                    break;
                }
            }
        }
    }
    return panel;
}

bool inq_side_borders_pointer_mouse(struct inq_side_borders *s,
                                    enum inq_display_region region,
                                    double x, double y, bool down, bool up,
                                    enum inq_border_action *action, bool *changed,
                                    int8_t *dx, int8_t *dy)
{
    return pointer_event(s, region, x, y, down, up, true, 0, 0,
                         action, changed, dx, dy);
}

bool inq_side_borders_pointer_touch(struct inq_side_borders *s,
                                    int64_t tid, int64_t fid,
                                    enum inq_display_region region,
                                    double x, double y, enum inq_border_touch_phase phase,
                                    enum inq_border_action *action, bool *changed,
                                    int8_t *dx, int8_t *dy)
{
    return pointer_event(s, region, x, y, phase == INQ_BORDER_TOUCH_DOWN,
                         phase == INQ_BORDER_TOUCH_UP, false, tid, fid,
                         action, changed, dx, dy);
}

void inq_side_borders_cancel(struct inq_side_borders *s, bool *changed,
                             int8_t *dx, int8_t *dy)
{
    if (!s) return;
    s->pressed_side = s->pressed_idx = -1;
    if (changed) *changed = false;
    if (dx) *dx = s->stick_dx;
    if (dy) *dy = s->stick_dy;
    if (s->stick_active) {
        s->stick_active = false;
        stick_set(s, 0, 0, true, changed, dx, dy);
    }
}
