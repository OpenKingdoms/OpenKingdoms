/*
 * rules_dialog.c -- the Enhancements dialog (docs/ENHANCEMENTS.md).
 *
 * See tak_rules_dialog.h. The panel, its seven ruled rows, Ok, Cancel and
 * the help strip are data/guis/diplomacy.gui as shipped, with the
 * diplomacy widgets hidden, as the key binds dialog uses it. The dots, the
 * boxes and the scroll nubs are frames of the shipped sheets, and the rows
 * are drawn here from the registry in tak_rules.h. A row shows its name,
 * and the parchment under the list shows the focused row's description
 * in full. Every string is set inside a box and never leaves it.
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

enum { RD_ROWS = 7, RD_ITEMS_MAX = 64, RD_DRAWN_MAX = 48 };
/* RD_PAD is the clear margin text keeps from a box's edge, and
 * RD_LIST_FOOT how far the list's art and its curls run under the last
 * row. */
enum { RD_BOX_X = 4, RD_NAME_X = 23, RD_HEAD_X = 6, RD_PAD = 8, RD_BAR_W = 26,
       RD_LIST_FOOT = 14 };

/* The shipped sheet draws the two ends of a bracket over the diplomacy
 * sharing columns, off the dialog's corner: a rule and a foot each, one
 * under Custom and one past it. Each is covered by the parchment a few
 * pixels above or beside it. */
enum { RD_BRACKET_PARTS = 4 };
static const struct { SDL_Rect at; int dx, dy; } RD_BRACKET[RD_BRACKET_PARTS] = {
    { { 300, 44, 23, 3 }, 0, -3 },
    { { 300, 47, 5, 8 }, 5, 0 },
    { { 390, 44, 22, 3 }, 0, -3 },
    { { 407, 47, 5, 8 }, 5, 0 },
};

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
    SDL_Rect    about;          /* the focused row's description, ours */

    RdSprite    radio[2], box[2], inc[2], dec[2], bar;

    RdItem      item[RD_ITEMS_MAX];
    int         items;
    int         scroll;
    int         focus;          /* the item whose description shows */

    RulesDialogText drawn[RD_DRAWN_MAX];
    int         drawn_count;

    uint32_t    mask;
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

/* One line set in `box`, centred or from its left, cut at the box when
 * it is wider. Kept for RulesDialog_DrawnText. */
static void rd_put(int part, Font *f, SDL_Rect box, int y, int centre, const char *s) {
    SDL_Surface *off = UI_Offscreen();
    if (!off || !f || !s || !s[0]) return;
    int n = Font_DrawLineInBox(f, off, box, y, centre, s);
    if (rd.drawn_count >= RD_DRAWN_MAX) return;
    RulesDialogText *t = &rd.drawn[rd.drawn_count++];
    t->part = part;
    snprintf(t->text, sizeof t->text, "%.*s", n, s);
    int tw = Font_MeasureString(f, t->text);
    t->ink = (SDL_Rect){ centre && s[n] == '\0' ? box.x + (box.w - tw) / 2 : box.x, y,
                         tw, Font_LineHeight(f) };
    t->box = box;
    t->cut = s[n] != '\0';
}

/* A box's inside, RD_PAD in from its left and right. */
static SDL_Rect rd_inset(SDL_Rect r) {
    r.x += RD_PAD;
    r.w -= 2 * RD_PAD;
    return r;
}

static int rd_in(SDL_Rect r, int x, int y) {
    SDL_Point p = { x, y };
    return SDL_PointInRect(&p, &r);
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

static int rd_first_enhancement(void) {
    for (int i = 0; i < rd.items; i++)
        if (rd.item[i].info) return i;
    return -1;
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

    /* The parchment under the list, between Cancel and Ok and over the
     * help strip. */
    if (rd.row_count > 0) {
        SDL_Rect last = rd.row[rd.row_count - 1];
        const GUIWidget *no = GUIDialog_FindByName(&rd.dialog, "Cancel");
        const GUIWidget *ok = GUIDialog_FindByName(&rd.dialog, "Ok");
        int left = no ? no->rect.x + no->rect.w + RD_PAD : last.x + RD_PAD;
        int right = ok ? ok->rect.x - RD_PAD : last.x + last.w - RD_PAD;
        int top = last.y + last.h + RD_LIST_FOOT;
        rd.about = (SDL_Rect){ left, top, right - left, rd.help.y - 6 - top };
    }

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
        if (it->info && rd_in(rd_row_rect(i), mx, my)) {
            rd.focus = rd.scroll + i;
            rd_toggle(it->info);
            return;
        }
    }
}

/* ── drawing ─────────────────────────────────────────────────────── */

/* The help strip: a line at a time, each centred, the block centred. */
static void rd_help_line(const char *text) {
    if (!rd.font_bold || !text || !text[0]) return;
    char buf[200];
    snprintf(buf, sizeof(buf), "%s", text);
    int lines = 1;
    for (const char *c = buf; *c; c++) lines += *c == '\n';
    int lh = Font_LineHeight(rd.font_bold);
    SDL_Rect strip = { rd.help.x + rd.off_x, rd.help.y + rd.off_y, rd.help.w, rd.help.h };
    int y = Font_CenterY(rd.font_bold, strip.y, strip.h) - (lines - 1) * lh / 2;
    for (char *line = buf; line; ) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        rd_put(RULES_TEXT_HELP, rd.font_bold, rd_inset(strip), y, 1, line);
        y += lh;
        line = next;
    }
}

/* The focused row's name, then its description wrapped to the box, each
 * line centred and the block centred in the box. Ours: the original's
 * Diplomacy panel leaves this parchment bare. */
static void rd_about(void) {
    if (rd.focus < 0 || rd.focus >= rd.items || !rd.item[rd.focus].info) return;
    const TAK_EnhInfo *e = rd.item[rd.focus].info;
    SDL_Rect box = { rd.about.x + rd.off_x, rd.about.y + rd.off_y, rd.about.w, rd.about.h };
    char text[512];
    int lines = Font_WrapText(rd.font_row, e->description, box.w, text, (int)sizeof text);
    int lh = Font_LineHeight(rd.font_row);
    int most = lh > 0 ? box.h / lh : 0;
    if (most < 1) return;
    if (lines + 1 > most) lines = most - 1;
    int y = box.y + (box.h - (lines + 1) * lh) / 2;
    rd_put(RULES_TEXT_ABOUT, rd.font_bold, box, y, 1, e->name);
    char *line = text;
    for (int i = 0; i < lines && line; i++) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        y += lh;
        rd_put(RULES_TEXT_ABOUT, rd.font_row, box, y, 1, line);
        line = next;
    }
}

/* Cover the bracket the shipped sheet draws over its sharing columns
 * with the parchment beside it. */
static void rd_cover_bracket(void) {
    SDL_Surface *off = UI_Offscreen();
    if (!off || off->format->BytesPerPixel != 4) return;
    if (SDL_MUSTLOCK(off) && SDL_LockSurface(off) != 0) return;
    for (int k = 0; k < RD_BRACKET_PARTS; k++) {
        SDL_Rect r = RD_BRACKET[k].at;
        int dx = RD_BRACKET[k].dx, dy = RD_BRACKET[k].dy;
        r.x += rd.dialog.root.rect.x + rd.off_x;
        r.y += rd.dialog.root.rect.y + rd.off_y;
        if (r.x + (dx < 0 ? dx : 0) < 0 || r.x + r.w + (dx > 0 ? dx : 0) > off->w ||
            r.y + (dy < 0 ? dy : 0) < 0 || r.y + r.h + (dy > 0 ? dy : 0) > off->h) continue;
        for (int y = r.y; y < r.y + r.h; y++) {
            Uint32 *to = (Uint32 *)((Uint8 *)off->pixels + y * off->pitch) + r.x;
            const Uint32 *from = (const Uint32 *)((const Uint8 *)off->pixels +
                                                  (y + dy) * off->pitch) + r.x + dx;
            memmove(to, from, (size_t)r.w * sizeof(Uint32));
        }
    }
    if (SDL_MUSTLOCK(off)) SDL_UnlockSurface(off);
}

static void rd_render(int mx, int my, int left) {
    GUIRuntime_Render(rd.rt);
    rd_cover_bracket();
    rd.drawn_count = 0;
    char help[200] = "";

    /* The presets, Custom lit but not pickable when no preset names
     * the boxes. */
    TAK_PresetId shown = TAK_Rules_PresetOf(rd.mask, TAK_Rules_KnownMask());
    SDL_Rect dots[TAK_PRESET_COUNT + 1];
    rd_preset_rects(dots);
    for (int p = 0; p <= TAK_PRESET_COUNT; p++) {
        rd_blit(&rd.radio[p == (int)shown], dots[p].x, dots[p].y);
        SDL_Rect cell = { dots[p].x + 17, dots[p].y, dots[p].w - 17, dots[p].h };
        rd_put(RULES_TEXT_PRESET, rd.font_head, cell, dots[p].y, 0,
               TAK_Rules_PresetName((TAK_PresetId)p));
        if (rd_in(dots[p], mx, my))
            snprintf(help, sizeof help, "%s", TAK_Rules_PresetDescription((TAK_PresetId)p));
    }
    if (rd.row_count > 0) {
        SDL_Rect first = rd_row_rect(0);
        SDL_Rect line = { first.x + 2, rd.sub_y + rd.off_y, first.w - 2 - RD_PAD, first.h };
        rd_put(RULES_TEXT_PRESET, rd.font_row, line, line.y, 0,
               TAK_Rules_PresetDescription(shown));
    }

    /* A row is its box and its name, a heading its group's name, each
     * kept RD_PAD in from the row's right end. */
    int scrolls = rd_scrolls();
    for (int i = 0; i < rd.row_count && rd.scroll + i < rd.items; i++) {
        const RdItem *it = &rd.item[rd.scroll + i];
        SDL_Rect r = rd_row_rect(i);
        int band = scrolls ? r.w - RD_BAR_W : r.w;
        if (!it->info) {
            rd_fill((SDL_Rect){ r.x, r.y + 1, band, r.h - 2 }, 33, 28, 18);
            SDL_Rect cell = { r.x + RD_HEAD_X, r.y, band - RD_HEAD_X - RD_PAD, r.h };
            rd_put(RULES_TEXT_ROW, rd.font_bold, cell, Font_CenterY(rd.font_bold, r.y, r.h), 0,
                   it->group);
            continue;
        }
        const TAK_EnhInfo *e = it->info;
        int hot = rd_in((SDL_Rect){ r.x, r.y, band, r.h }, mx, my);
        if (hot) {
            rd_fill((SDL_Rect){ r.x, r.y, band, r.h }, 60, 50, 35);
            rd.focus = rd.scroll + i;
        }
        SDL_Rect b = rd_box_rect(i);
        rd_blit(&rd.box[(rd.mask >> (unsigned)e->id) & 1u], b.x, b.y);
        SDL_Rect cell = { r.x + RD_NAME_X, r.y, band - RD_NAME_X - RD_PAD, r.h };
        rd_put(RULES_TEXT_ROW, rd.font_bold, cell, Font_CenterY(rd.font_bold, r.y, r.h), 0,
               e->name);
        if (hot) snprintf(help, sizeof help, "Every player in the battle plays it");
    }
    rd_about();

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
    rd.focus = rd_first_enhancement();
    rd.mask = mask & TAK_Rules_KnownMask();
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
    if (!e) return;
    for (int i = 0; i < rd.items; i++)
        if (rd.item[i].info == e) rd.focus = i;
    rd_toggle(e);
}

int RulesDialog_DrawnText(RulesDialogText *out, int cap) {
    if (!rd.open) return 0;
    int n = rd.drawn_count < cap ? rd.drawn_count : cap;
    if (out && n > 0) memcpy(out, rd.drawn, (size_t)n * sizeof(*out));
    return rd.drawn_count;
}

/* The row takes the cell of the caption over it, Crusades Balance's, and
 * "Enhancements: Enhanced" runs past it, so the Enhanced preset reads All. */
void RulesDialog_RowCaption(uint32_t mask, char *out, int cap) {
    if (!out || cap <= 0) return;
    TAK_PresetId p = TAK_Rules_PresetOf(mask, TAK_Rules_KnownMask());
    snprintf(out, (size_t)cap, "Enhancements: %s",
             p == TAK_PRESET_ENHANCED ? "All" : TAK_Rules_PresetName(p));
}
