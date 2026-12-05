/*
 * rules_dialog.c -- the Enhancements dialog (docs/ENHANCEMENTS.md).
 *
 * See tak_rules_dialog.h. The panel, its seven ruled rows, Ok, Cancel and
 * the help strip are data/guis/diplomacy.gui as shipped, with the
 * diplomacy widgets hidden, as the key binds dialog uses it. The dots, the
 * boxes and the scroll nubs are frames of the shipped sheets, and the rows
 * are drawn here from the registry in tak_rules.h.
 */

#include "tak_rules_dialog.h"
#include "tak_rules.h"
#include "tak_gui.h"
#include "tak_gui_render.h"
#include "tak_font.h"
#include "tak_blit.h"
#include "tak_hud.h"
#include "tak_ui.h"
#include "tak_memory.h"
#include "tak_util.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RD_GUI "data/guis/diplomacy.gui"

enum { RD_ROWS = 7, RD_ITEMS_MAX = 64 };
enum { RD_BOX_X = 4, RD_NAME_X = 23, RD_DESC_GAP = 10, RD_BAR_W = 26 };

typedef struct RdSprite {
    uint32_t *px;
    int w, h;
} RdSprite;

/* A line of the list: a group's heading, or an enhancement's row. */
typedef struct RdItem {
    const char        *group;
    const TAK_EnhInfo *info;   /* NULL for a heading */
} RdItem;

static struct {
    int         open;
    int         kept;
    uint32_t    kept_mask;
    GUIDialog   dialog;
    GUIRuntime *rt;
    int         off_x, off_y;
    Font       *font_row, *font_bold, *font_head;

    SDL_Rect    row[RD_ROWS];
    int         row_count;
    int         top_y, sub_y;   /* the preset line and the line under it */
    SDL_Rect    help;

    RdSprite    radio[2], box[2], inc[2], dec[2], bar;

    RdItem      item[RD_ITEMS_MAX];
    int         items;
    int         scroll;

    uint32_t    start, mask;
    int         editable;
    char        why_fixed[96];
    char        note[160];       /* a refused press, until the pointer moves */

    uint8_t     prev_keys[SDL_NUM_SCANCODES];
    int         prev_left;
    int         wait_up;
    int         last_mx, last_my;
} rd;

/* ── art ─────────────────────────────────────────────────────────── */

static void rd_sprite(GAFFile *gaf, const uint32_t *table, const char *seq,
                      int frame, RdSprite *out) {
    int entry = GAF_FindSequence(gaf, seq);
    if (entry < 0) return;
    out->px = UI_DecodeFrame(gaf, entry, frame, table, &out->w, &out->h);
    if (!out->px) { out->w = 0; out->h = 0; }
}

static void rd_free_sprite(RdSprite *s) {
    if (s->px) tak_free(s->px);
    memset(s, 0, sizeof(*s));
}

/* A box is 3 off and 4 on, as Options sets it. A dot is dark on 0 and
 * lit on 1. A nub runs greyed, pushed in, at rest. */
static void rd_load_art(void) {
    GAFFile *gaf = NULL;
    uint32_t table[256];
    if (UI_LoadGAFWithPalette("data/anims/scrollbars.gaf",
                              "data/anims/scrollbars.pcx", &gaf, table) != 0 || !gaf) return;
    rd_sprite(gaf, table, "RadioButton", 0, &rd.radio[0]);
    rd_sprite(gaf, table, "RadioButton", 1, &rd.radio[1]);
    rd_sprite(gaf, table, "CheckBox", 3, &rd.box[0]);
    rd_sprite(gaf, table, "CheckBox", 4, &rd.box[1]);
    rd_sprite(gaf, table, "ScrollInc", 2, &rd.inc[0]);
    rd_sprite(gaf, table, "ScrollInc", 1, &rd.inc[1]);
    rd_sprite(gaf, table, "ScrollDec", 2, &rd.dec[0]);
    rd_sprite(gaf, table, "ScrollDec", 1, &rd.dec[1]);
    rd_sprite(gaf, table, "LoadDBar", 2, &rd.bar);
    GAF_Close(gaf);
}

static void rd_free_art(void) {
    for (int i = 0; i < 2; i++) {
        rd_free_sprite(&rd.radio[i]);
        rd_free_sprite(&rd.box[i]);
        rd_free_sprite(&rd.inc[i]);
        rd_free_sprite(&rd.dec[i]);
    }
    rd_free_sprite(&rd.bar);
}

static void rd_blit(const RdSprite *s, int x, int y) {
    SDL_Surface *off = UI_Offscreen();
    if (off && s->px) Blit_RGBA(off, x, y, s->px, s->w, s->h);
}

static void rd_fill(SDL_Rect r, int cr, int cg, int cb) {
    SDL_Surface *off = UI_Offscreen();
    if (!off || r.w <= 0 || r.h <= 0) return;
    SDL_FillRect(off, &r, SDL_MapRGBA(off->format, (Uint8)cr, (Uint8)cg, (Uint8)cb, 255));
}

static void rd_text(Font *f, int x, int y, const char *s) {
    SDL_Surface *off = UI_Offscreen();
    if (off && f && s && s[0]) Font_DrawString(f, off, x, y, s);
}

static int rd_in(SDL_Rect r, int x, int y) {
    SDL_Point p = { x, y };
    return SDL_PointInRect(&p, &r);
}

/* `text` cut to `w` px with an ellipsis. */
static const char *rd_fit(Font *f, const char *text, int w, char *buf, int cap) {
    snprintf(buf, (size_t)cap, "%s", text ? text : "");
    if (!f || Font_MeasureString(f, buf) <= w) return buf;
    for (int n = (int)strlen(buf) - 1; n > 0; n--) {
        if (n + 4 > cap) continue;
        memcpy(buf + n, "...", 4);
        if (Font_MeasureString(f, buf) <= w) return buf;
    }
    buf[0] = '\0';
    return buf;
}

/* ── the list ────────────────────────────────────────────────────── */

/* Each group's heading, then its enhancements, groups in the order the
 * registry first names them. */
static void rd_build_items(void) {
    rd.items = 0;
    int n = TAK_Rules_Count();
    for (int i = 0; i < n; i++) {
        const TAK_EnhInfo *g = TAK_Rules_At(i);
        int seen = 0;
        for (int k = 0; k < i && !seen; k++) seen = strcmp(TAK_Rules_At(k)->group, g->group) == 0;
        if (seen) continue;
        if (rd.items < RD_ITEMS_MAX) rd.item[rd.items++] = (RdItem){ g->group, NULL };
        for (int k = i; k < n; k++) {
            const TAK_EnhInfo *e = TAK_Rules_At(k);
            if (strcmp(e->group, g->group) == 0 && rd.items < RD_ITEMS_MAX)
                rd.item[rd.items++] = (RdItem){ e->group, e };
        }
    }
}

static void rd_clamp(void) {
    int most = rd.items - rd.row_count;
    if (rd.scroll > most) rd.scroll = most;
    if (rd.scroll < 0) rd.scroll = 0;
}

static int rd_by_y(const void *a, const void *b) {
    return ((const SDL_Rect *)a)->y - ((const SDL_Rect *)b)->y;
}

/* The rows are the file's seven group boxes, and the two lines over them
 * its labels' places. Everything but Ok and Cancel is then hidden. */
static void rd_read_dialog(void) {
    SDL_Rect rows[16];
    int n = 0;
    for (int i = 0; i < rd.dialog.num_children; i++) {
        const GUIWidget *w = &rd.dialog.children[i];
        if (w->type == GUI_WT_PANEL && w->rect.w > 200 && n < 16) rows[n++] = w->rect;
    }
    qsort(rows, (size_t)n, sizeof(rows[0]), rd_by_y);
    rd.row_count = n < RD_ROWS ? n : RD_ROWS;
    for (int i = 0; i < rd.row_count; i++) rd.row[i] = rows[i];

    int top = rd.row_count ? rd.row[0].y : 0;
    rd.sub_y = top - 31;
    rd.top_y = top - 51;
    int lo = -1, hi = -1;
    for (int i = 0; i < rd.dialog.num_children; i++) {
        const GUIWidget *w = &rd.dialog.children[i];
        if (w->type != GUI_WT_LABEL || w->rect.y >= top || w->rect.h > 24) continue;
        if (lo < 0 || w->rect.y < lo) lo = w->rect.y;
        if (hi < 0 || w->rect.y > hi) hi = w->rect.y;
    }
    if (lo >= 0 && hi > lo) { rd.top_y = lo; rd.sub_y = hi; }

    const GUIWidget *help = GUIDialog_FindByName(&rd.dialog, "HelpText");
    if (help) rd.help = help->rect;
    else { SDL_Rect r = { rd.dialog.root.rect.x + 125, rd.dialog.root.rect.y + 310, 236, 31 }; rd.help = r; }

    for (int i = 0; i < rd.dialog.num_children; i++) {
        const char *name = rd.dialog.children[i].name;
        if (tak_stricmp(name, "Ok") == 0 || tak_stricmp(name, "Cancel") == 0) continue;
        GUIRuntime_SetWidgetVisibleAt(rd.rt, i, 0);
    }
}

static SDL_Rect rd_row_rect(int i) {
    SDL_Rect r = rd.row[i];
    r.x += rd.off_x;
    r.y += rd.off_y;
    return r;
}

static int rd_scrolls(void) { return rd.items > rd.row_count; }

static SDL_Rect rd_box_rect(int i) {
    SDL_Rect r = rd_row_rect(i);
    int bw = rd.box[0].w ? rd.box[0].w : 13, bh = rd.box[0].h ? rd.box[0].h : 13;
    SDL_Rect b = { r.x + RD_BOX_X, r.y + (r.h - bh) / 2, bw, bh };
    return b;
}

static void rd_nub_rects(SDL_Rect *inc, SDL_Rect *dec) {
    SDL_Rect first = rd_row_rect(0), last = rd_row_rect(rd.row_count - 1);
    int w = rd.inc[0].w ? rd.inc[0].w : 24;
    int ih = rd.inc[0].h ? rd.inc[0].h : 21, dh = rd.dec[0].h ? rd.dec[0].h : 21;
    int x = first.x + first.w - w;
    *inc = (SDL_Rect){ x, first.y, w, ih };
    *dec = (SDL_Rect){ x, last.y + last.h - dh, w, dh };
}

static void rd_preset_rects(SDL_Rect out[TAK_PRESET_COUNT + 1]) {
    SDL_Rect first = rd_row_rect(0);
    int x = first.x + 2;
    int y = rd.top_y + rd.off_y;
    for (int p = 0; p <= TAK_PRESET_COUNT; p++) {
        int w = 13 + 4 + (rd.font_head
                ? Font_MeasureString(rd.font_head, TAK_Rules_PresetName((TAK_PresetId)p)) : 60);
        out[p] = (SDL_Rect){ x, y, w, 14 };
        x += w + 16;
    }
}

/* ── what a press does ───────────────────────────────────────────── */

static void rd_toggle(const TAK_EnhInfo *e) {
    if (!rd.editable) {
        snprintf(rd.note, sizeof rd.note, "%s", rd.why_fixed);
        return;
    }
    rd.mask ^= 1u << (unsigned)e->id;
}

static void rd_pick(TAK_PresetId p) {
    if (p >= TAK_PRESET_COUNT) return;
    if (!rd.editable) {
        snprintf(rd.note, sizeof rd.note, "%s", rd.why_fixed);
        return;
    }
    rd.mask = TAK_Rules_PresetMask(p);
}

static void rd_leave(int keep) {
    uint32_t mask = rd.mask;
    RulesDialog_Close();
    rd.kept = keep;
    rd.kept_mask = keep ? mask : 0;
}

/* A left press that is not on Ok or Cancel. */
static void rd_press(int mx, int my) {
    SDL_Rect dots[TAK_PRESET_COUNT + 1];
    rd_preset_rects(dots);
    for (int p = 0; p < TAK_PRESET_COUNT; p++)
        if (rd_in(dots[p], mx, my)) { rd_pick((TAK_PresetId)p); return; }
    if (rd_scrolls()) {
        SDL_Rect inc, dec;
        rd_nub_rects(&inc, &dec);
        if (rd_in(inc, mx, my)) { rd.scroll--; rd_clamp(); return; }
        if (rd_in(dec, mx, my)) { rd.scroll++; rd_clamp(); return; }
    }
    for (int i = 0; i < rd.row_count && rd.scroll + i < rd.items; i++) {
        const RdItem *it = &rd.item[rd.scroll + i];
        if (it->info && rd_in(rd_row_rect(i), mx, my)) { rd_toggle(it->info); return; }
    }
}

/* ── drawing ─────────────────────────────────────────────────────── */

static void rd_help_line(const char *text) {
    if (!rd.font_bold || !text || !text[0]) return;
    char buf[200];
    snprintf(buf, sizeof(buf), "%s", text);
    int lines = 1;
    for (const char *c = buf; *c; c++) lines += *c == '\n';
    int lh = Font_LineHeight(rd.font_bold);
    int y = Font_CenterY(rd.font_bold, rd.help.y + rd.off_y, rd.help.h) - (lines - 1) * lh / 2;
    for (char *line = buf; line; ) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        int w = Font_MeasureString(rd.font_bold, line);
        rd_text(rd.font_bold, rd.help.x + rd.off_x + (rd.help.w - w) / 2, y, line);
        y += lh;
        line = next;
    }
}

static void rd_render(int mx, int my, int left) {
    GUIRuntime_Render(rd.rt);
    char help[200] = "";
    char buf[160];

    /* The presets, Custom lit but not pickable when no preset names
     * the boxes. */
    TAK_PresetId shown = TAK_Rules_PresetOf(rd.mask, TAK_Rules_KnownMask());
    SDL_Rect dots[TAK_PRESET_COUNT + 1];
    rd_preset_rects(dots);
    for (int p = 0; p <= TAK_PRESET_COUNT; p++) {
        rd_blit(&rd.radio[p == (int)shown], dots[p].x, dots[p].y);
        rd_text(rd.font_head, dots[p].x + 17, dots[p].y, TAK_Rules_PresetName((TAK_PresetId)p));
        if (rd_in(dots[p], mx, my))
            snprintf(help, sizeof help, "%s", TAK_Rules_PresetDescription((TAK_PresetId)p));
    }
    if (rd.row_count > 0) {
        SDL_Rect first = rd_row_rect(0);
        rd_text(rd.font_row, first.x + 2, rd.sub_y + rd.off_y,
                rd_fit(rd.font_row, TAK_Rules_PresetDescription(shown), first.w - 4,
                       buf, (int)sizeof buf));
    }

    int scrolls = rd_scrolls();
    for (int i = 0; i < rd.row_count && rd.scroll + i < rd.items; i++) {
        const RdItem *it = &rd.item[rd.scroll + i];
        SDL_Rect r = rd_row_rect(i);
        int band = scrolls ? r.w - RD_BAR_W : r.w;
        int ty = Font_CenterY(rd.font_row, r.y, r.h);
        if (!it->info) {
            rd_fill((SDL_Rect){ r.x, r.y + 1, band, r.h - 2 }, 33, 28, 18);
            rd_text(rd.font_bold, r.x + 6, Font_CenterY(rd.font_bold, r.y, r.h), it->group);
            continue;
        }
        const TAK_EnhInfo *e = it->info;
        int hot = rd_in((SDL_Rect){ r.x, r.y, band, r.h }, mx, my);
        if (hot) rd_fill((SDL_Rect){ r.x, r.y, band, r.h }, 60, 50, 35);
        SDL_Rect b = rd_box_rect(i);
        rd_blit(&rd.box[(rd.mask >> (unsigned)e->id) & 1u], b.x, b.y);
        rd_text(rd.font_bold, r.x + RD_NAME_X, Font_CenterY(rd.font_bold, r.y, r.h), e->name);
        int dx = r.x + RD_NAME_X + Font_MeasureString(rd.font_bold, e->name) + RD_DESC_GAP;
        rd_text(rd.font_row, dx, ty,
                rd_fit(rd.font_row, e->description, r.x + band - 4 - dx, buf, (int)sizeof buf));
        if (hot)
            snprintf(help, sizeof help, "%s\nEvery player in the battle plays it",
                     e->description);
    }

    if (scrolls) {
        SDL_Rect inc, dec;
        rd_nub_rects(&inc, &dec);
        SDL_Surface *off = UI_Offscreen();
        int th = dec.y - (inc.y + inc.h);
        if (rd.bar.px && off && th > 0)
            Blit_RGBA(off, inc.x + 1, inc.y + inc.h, rd.bar.px, rd.bar.w,
                      rd.bar.h < th ? rd.bar.h : th);
        rd_blit(&rd.inc[left && rd_in(inc, mx, my)], inc.x, inc.y);
        rd_blit(&rd.dec[left && rd_in(dec, mx, my)], dec.x, dec.y);
    }

    if (!help[0] && !rd.editable) snprintf(help, sizeof help, "%s", rd.why_fixed);
    if (rd.note[0]) snprintf(help, sizeof help, "%s", rd.note);
    if (!help[0]) {
        const GUIWidget *hw = GUIRuntime_HoveredWidget(rd.rt);
        if (hw && hw->tooltip[0]) snprintf(help, sizeof help, "%s", hw->tooltip);
    }
    rd_help_line(help);
}

/* ── the frame ───────────────────────────────────────────────────── */

#define RD_EDGE(sc) (keys[sc] && !rd.prev_keys[sc])

int RulesDialog_Tick(TAK_Platform *platform) {
    if (!rd.open) return 0;
    int focus = platform && platform->has_focus;
    uint8_t keys[SDL_NUM_SCANCODES];
    memset(keys, 0, sizeof(keys));
    if (focus) memcpy(keys, SDL_GetKeyboardState(NULL), sizeof(keys));
    int mx = -1, my = -1, left = 0;
    if (focus) left = TAK_Platform_MouseThisFrame(platform, &mx, &my);
    if (rd.wait_up) {
        if (!left) rd.wait_up = 0;
        left = 0;
    }
    if (mx != rd.last_mx || my != rd.last_my) rd.note[0] = '\0';
    rd.last_mx = mx;
    rd.last_my = my;

    int leave = -1;
    char clicked[64] = "";
    int got = GUIRuntime_Update(rd.rt, mx, my, left, clicked, sizeof(clicked));
    if (got && tak_stricmp(clicked, "Ok") == 0) leave = 1;
    else if (got && tak_stricmp(clicked, "Cancel") == 0) leave = 0;
    else if (left && !rd.prev_left) rd_press(mx, my);
    int wheel = focus ? platform->wheel_dy : 0;
    if (wheel) { rd.scroll -= wheel; rd_clamp(); }
    if (leave < 0) {
        if (RD_EDGE(SDL_SCANCODE_RETURN) || RD_EDGE(SDL_SCANCODE_KP_ENTER)) leave = 1;
        else if (RD_EDGE(SDL_SCANCODE_ESCAPE)) leave = 0;
    }
    if (leave < 0) rd_render(mx, my, left);

    memcpy(rd.prev_keys, keys, sizeof(rd.prev_keys));
    rd.prev_left = left;
    if (leave >= 0) { rd_leave(leave); return 0; }
    return 1;
}

/* ── open and close ──────────────────────────────────────────────── */

int RulesDialog_Open(uint32_t mask, int editable, const char *why_fixed) {
    RulesDialog_Close();
    if (GUIDialog_Load(&rd.dialog, RD_GUI) != 0) {
        fprintf(stderr, "RulesDialog: %s will not load\n", RD_GUI);
        return -1;
    }
    rd.rt = GUIRuntime_Create(&rd.dialog);
    if (!rd.rt) { GUIDialog_Free(&rd.dialog); return -1; }
    rd.open = 1;
    rd.kept = 0;

    SDL_Rect area;
    HUD_DialogArea(&area);
    GUI_CenterOffset(&rd.dialog, area, &rd.off_x, &rd.off_y);
    GUIRuntime_SetOffset(rd.rt, rd.off_x, rd.off_y);
    rd_read_dialog();
    rd_load_art();
    rd.font_row  = Font_Load("data/fonts/b_times new roman (100)", UI_RGBAFormat());
    rd.font_bold = Font_Load("data/fonts/b_times new roman (100b)", UI_RGBAFormat());
    rd.font_head = Font_Load("data/fonts/lombardic (cd)", UI_RGBAFormat());
    if (!rd.font_row || !rd.font_bold || !rd.font_head || rd.row_count < 1) {
        fprintf(stderr, "RulesDialog: a font or the rows of %s are missing\n", RD_GUI);
        RulesDialog_Close();
        return -1;
    }

    rd_build_items();
    rd.start = rd.mask = mask & TAK_Rules_KnownMask();
    rd.editable = editable != 0;
    snprintf(rd.why_fixed, sizeof rd.why_fixed, "%s", why_fixed ? why_fixed : "");
    /* A key or a button held from the press that opened it is spent. */
    memset(rd.prev_keys, 1, sizeof(rd.prev_keys));
    rd.wait_up = 1;
    rd.last_mx = rd.last_my = -1;
    return 0;
}

int RulesDialog_IsOpen(void) { return rd.open; }

int RulesDialog_Kept(uint32_t *mask) {
    if (mask && rd.kept) *mask = rd.kept_mask;
    return rd.kept;
}

void RulesDialog_Close(void) {
    if (!rd.open) return;
    if (rd.rt) GUIRuntime_Destroy(rd.rt);
    GUIDialog_Free(&rd.dialog);
    if (rd.font_row)  Font_Free(rd.font_row);
    if (rd.font_bold) Font_Free(rd.font_bold);
    if (rd.font_head) Font_Free(rd.font_head);
    rd_free_art();
    memset(&rd, 0, sizeof(rd));
}

uint32_t RulesDialog_Mask(void) { return rd.open ? rd.mask : 0; }

void RulesDialog_Press(const char *name) {
    if (!rd.open || !name) return;
    if (tak_stricmp(name, "Ok") == 0) { rd_leave(1); return; }
    if (tak_stricmp(name, "Cancel") == 0) { rd_leave(0); return; }
    for (int p = 0; p < TAK_PRESET_COUNT; p++)
        if (tak_stricmp(name, TAK_Rules_PresetName((TAK_PresetId)p)) == 0) {
            rd_pick((TAK_PresetId)p);
            return;
        }
    const TAK_EnhInfo *e = TAK_Rules_ByKey(name);
    if (e) rd_toggle(e);
}

void RulesDialog_RowCaption(uint32_t mask, char *out, int cap) {
    if (!out || cap <= 0) return;
    snprintf(out, (size_t)cap, "Enhancements: %s",
             TAK_Rules_PresetName(TAK_Rules_PresetOf(mask, TAK_Rules_KnownMask())));
}
