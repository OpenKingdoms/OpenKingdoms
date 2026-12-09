/*
 * font.c -- GAF-based ASCII font rendering.
 *
 * A TAK font GAF has exactly one entry whose 256 frames correspond to
 * ASCII code points (frame index == character value). Each frame is a
 * small paletted sprite with its own width/height/hotspot. We decode
 * every glyph from 32 up front into RGBA and draw strings by blitting
 * them in sequence. The text files are Windows-1252, so the upper half
 * carries the bullet (149) the mission briefings start their lines
 * with, and the sheets draw it.
 */

#include "tak_font.h"
#include "tak_gaf.h"
#include "tak_palette.h"
#include "tak_blit.h"
#include "tak_memory.h"
#include "tak_tdf.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define FONT_ASCII_FIRST 32
#define FONT_ASCII_LAST  255
#define FONT_ASCII_COUNT (FONT_ASCII_LAST - FONT_ASCII_FIRST + 1)

struct Font {
    GAFFile *gaf;
    uint32_t rgba_table[256];

    uint32_t *glyph_pixels[FONT_ASCII_COUNT];
    int glyph_w[FONT_ASCII_COUNT];
    int glyph_h[FONT_ASCII_COUNT];
    int glyph_oy[FONT_ASCII_COUNT];  /* hotspot Y — vertical baseline offset */
    /* How far the pen moves past a glyph: its width, its hotspot x as a
     * gap, and the sheet's tracking. */
    int glyph_adv[FONT_ASCII_COUNT];
    /* Letter pair adjustments, A to Z then a to z, from the sheet's
     * kerning table. */
    signed char kern[52][52];

    int max_h;
    int max_oy;
    int baseline;
};

static int letter_index(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + c - 'a';
    return -1;
}

static int font_kern(const Font *f, int a, int b) {
    int ia = letter_index(a), ib = letter_index(b);
    return (ia < 0 || ib < 0) ? 0 : f->kern[ia][ib];
}

/* The sheet's own <name>.tdf: Tracking and NumeralTracking widen every
 * glyph, digits by the second, and four sections of letter pairs move
 * the next glyph closer or further. Each section fixes the case of both
 * letters, whatever the key's own case (legacy:345998-346016,
 * legacy:335136-335146, legacy:335443-335451). A sheet without the file
 * keeps plain widths. */
static void font_load_kerning(Font *f, const char *base_path,
                              int *tracking, int *numeral_tracking) {
    static const struct { const char *name; int first_lower, second_lower; } kSections[] = {
        { "Uppercase Lowercase Pairs", 0, 1 },
        { "Lowercase Uppercase Pairs", 1, 0 },
        { "Lowercase Lowercase Pairs", 1, 1 },
        { "Uppercase Uppercase Pairs", 0, 0 },
    };
    char path[256];
    snprintf(path, sizeof(path), "%s.tdf", base_path);
    TDFFile *tdf = TDF_Open(path);
    if (!tdf) return;
    if (TDF_Load(tdf) == 0 && TDF_PushSection(tdf, "Kerning Table") == 0) {
        *tracking = TDF_ReadInt(tdf, "Tracking", 0);
        *numeral_tracking = TDF_ReadInt(tdf, "NumeralTracking", 0);
        for (size_t s = 0; s < sizeof(kSections) / sizeof(kSections[0]); s++) {
            if (TDF_PushSection(tdf, kSections[s].name) != 0) continue;
            for (const char *key = TDF_GetFirstKey(tdf); key; key = TDF_GetNextKey(tdf)) {
                if (!key[0] || !key[1] || key[2]) continue;
                int a = kSections[s].first_lower ? tolower((unsigned char)key[0])
                                                 : toupper((unsigned char)key[0]);
                int b = kSections[s].second_lower ? tolower((unsigned char)key[1])
                                                  : toupper((unsigned char)key[1]);
                int ia = letter_index(a), ib = letter_index(b);
                if (ia < 0 || ib < 0) continue;
                f->kern[ia][ib] = (signed char)TDF_ReadInt(tdf, key, 0);
            }
            TDF_PopSection(tdf);
        }
        TDF_PopSection(tdf);
    }
    TDF_Close(tdf);
}

Font *Font_Load(const char *base_path, SDL_PixelFormat *rgba_format) {
    char gaf_path[256], pcx_path[256];
    snprintf(gaf_path, sizeof(gaf_path), "%s.gaf", base_path);
    snprintf(pcx_path, sizeof(pcx_path), "%s.pcx", base_path);

    Font *f = (Font *)tak_malloc(sizeof(Font));
    if (!f) return NULL;
    memset(f, 0, sizeof(*f));

    if (GAF_Open(&f->gaf, gaf_path) != 0) {
        fprintf(stderr, "Font_Load: GAF open failed: %s\n", gaf_path);
        tak_free(f);
        return NULL;
    }

    Palette pal;
    if (Palette_LoadPCX(&pal, pcx_path) != 0) {
        fprintf(stderr, "Font_Load: PCX open failed: %s\n", pcx_path);
        /* Fall back to greyscale ramp so something still renders. */
        for (int i = 0; i < 256; i++) {
            pal.entries[i].r = pal.entries[i].g = pal.entries[i].b = (uint8_t)i;
            pal.entries[i].pad = 0;
        }
    }
    Palette_BuildRGBATable(&pal, rgba_format, f->rgba_table, 9);

    /* Font GAF has exactly one entry; its frames are indexed by ASCII. */
    if (f->gaf->num_entries < 1) {
        fprintf(stderr, "Font_Load: empty GAF %s\n", gaf_path);
        Font_Free(f);
        return NULL;
    }
    uint32_t entry_off = *(uint32_t *)(f->gaf->data + 12);

    int tracking = 0, numeral_tracking = 0;
    font_load_kerning(f, base_path, &tracking, &numeral_tracking);

    for (int c = FONT_ASCII_FIRST; c <= FONT_ASCII_LAST; c++) {
        int i = c - FONT_ASCII_FIRST;
        FrameHeader *fh = NULL;
        if (GAF_GetFrameInfo(f->gaf, entry_off, c, &fh) != 0 || !fh) continue;
        if (fh->width == 0 || fh->height == 0) continue;
        f->glyph_adv[i] = fh->width + (fh->offset_x < 0 ? -fh->offset_x : fh->offset_x)
                        + ((c >= '0' && c <= '9') ? numeral_tracking : tracking);

        f->glyph_pixels[i] = GAF_DecodeFrameRGBA(f->gaf, fh, f->rgba_table);
        if (!f->glyph_pixels[i]) continue;
        f->glyph_w[i] = fh->width;
        f->glyph_h[i] = fh->height;
        f->glyph_oy[i] = fh->offset_y;

        if (fh->height > f->max_h)    f->max_h = fh->height;
        if (fh->offset_y > f->max_oy) f->max_oy = fh->offset_y;
    }

    /* The baseline sits one 'I' below the y a string is drawn at: the
     * original takes the sheet's height from that one glyph as it loads
     * (legacy:335147) and adds it to the y of every glyph it blits
     * (legacy:335439). The tallest hotspot is the same number for the
     * roman sheets and a larger one for a sheet like bodfontdecor, whose
     * capitals are drawn many times the size of the rest of it. */
    int i_index = 'I' - FONT_ASCII_FIRST;
    f->baseline = (f->glyph_h[i_index] > 0) ? f->glyph_h[i_index] : f->max_oy;

    return f;
}

void Font_Free(Font *f) {
    if (!f) return;
    for (int i = 0; i < FONT_ASCII_COUNT; i++) {
        if (f->glyph_pixels[i]) tak_free(f->glyph_pixels[i]);
    }
    if (f->gaf) GAF_Close(f->gaf);
    tak_free(f);
}

static int glyph_index(int c) {
    if (c < FONT_ASCII_FIRST || c > FONT_ASCII_LAST) return -1;
    return c - FONT_ASCII_FIRST;
}

int Font_MeasureString(Font *f, const char *s) {
    if (!f || !s) return 0;
    int w = 0, widest = 0;
    for (; *s; s++) {
        /* A newline starts a fresh line: report the widest one. */
        if (*s == '\n') { if (w > widest) widest = w; w = 0; continue; }
        int i = glyph_index((unsigned char)*s);
        if (i < 0) { w += 4; continue; }    /* unknown char → small gap */
        int gw = f->glyph_w[i];
        if (gw <= 0) { w += 4; continue; }  /* non-printable (e.g. space) */
        w += f->glyph_adv[i] + font_kern(f, (unsigned char)s[0], (unsigned char)s[1]);
    }
    return w > widest ? w : widest;
}

int Font_LineHeight(Font *f) { return f ? f->max_h : 0; }

int Font_FitCount(Font *f, const char *s, int w) {
    if (!f || !s) return 0;
    int run = 0, n = 0;
    for (const char *p = s; *p && *p != '\n'; p++, n++) {
        int i = glyph_index((unsigned char)*p);
        int step = (i < 0 || f->glyph_w[i] <= 0) ? 4 : f->glyph_adv[i];
        if (run + step > w) break;
        run += step;
        if (i >= 0 && f->glyph_w[i] > 0) run += font_kern(f, (unsigned char)p[0], (unsigned char)p[1]);
    }
    return n;
}

int Font_DrawLineInBox(Font *f, SDL_Surface *dst, SDL_Rect box, int y, int centre,
                       const char *s) {
    if (!f || !s) return 0;
    char line[256];
    int n = Font_FitCount(f, s, box.w);
    if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
    memcpy(line, s, (size_t)n);
    line[n] = '\0';
    size_t whole = strcspn(s, "\n");
    int tw = Font_MeasureString(f, line);
    int x = (centre && (size_t)n == whole) ? box.x + (box.w - tw) / 2 : box.x;
    if (dst) Font_DrawString(f, dst, x, y, line);
    return n;
}

int Font_WrapText(Font *f, const char *s, int w, char *out, int cap) {
    if (!out || cap <= 0) return 0;
    out[0] = '\0';
    if (!f || !s || !s[0] || w <= 0) {
        snprintf(out, (size_t)cap, "%s", s ? s : "");
        return out[0] ? 1 : 0;
    }
    size_t size = (size_t)cap, n = 0;
    char word[256];
    int line = 0, lines = 1;
    int space_w = Font_MeasureString(f, " ");
    const char *p = s;
    while (*p && n + 1 < size) {
        while (*p == ' ') p++;
        size_t wl = 0;
        while (*p && *p != ' ' && wl + 1 < sizeof(word)) word[wl++] = *p++;
        word[wl] = '\0';
        if (!wl) break;
        int ww = Font_MeasureString(f, word);
        if (line > 0 && line + space_w + ww > w) {
            out[n++] = '\n';
            lines++;
            line = 0;
        } else if (line > 0) {
            out[n++] = ' ';
            line += space_w;
        }
        if (ww <= w) {
            for (size_t i = 0; i < wl && n + 1 < size; i++) out[n++] = word[i];
            line += ww;
            continue;
        }
        for (size_t i = 0; i < wl && n + 1 < size; i++) {
            char ch[2] = { word[i], '\0' };
            int cw = Font_MeasureString(f, ch);
            if (line > 0 && line + cw > w) {
                if (n + 2 >= size) break;
                out[n++] = '\n';
                lines++;
                line = 0;
            }
            out[n++] = word[i];
            line += cw;
        }
    }
    out[n] = '\0';
    return lines;
}

int Font_CenterY(Font *f, int cell_y, int cell_h) {
    if (!f) return cell_y;
    /* One line is one 'I' tall, the height the original measures as it
     * loads the sheet (legacy:335147). */
    int line = (f->baseline > 0) ? f->baseline : f->max_h;
    return cell_y + (cell_h - line) / 2;
}

int Font_Baseline(Font *f) { return f ? f->baseline : 0; }

int Font_InkExtent(Font *f, const char *s, int *out_top, int *out_bottom) {
    if (!f || !s) return -1;
    int top = 0, bottom = 0, any = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        int i = glyph_index(c);
        if (i < 0 || !f->glyph_pixels[i] || f->glyph_w[i] == 0 || c == ' ') continue;
        int t = f->baseline - f->glyph_oy[i];
        int b = t + f->glyph_h[i];
        if (!any || t < top) top = t;
        if (!any || b > bottom) bottom = b;
        any = 1;
    }
    if (!any) return -1;
    if (out_top) *out_top = top;
    if (out_bottom) *out_bottom = bottom;
    return 0;
}

void Font_DrawString(Font *f, SDL_Surface *dst, int x, int y, const char *s) {
    if (!f || !dst || !s) return;
    int pen_x = x, pen_y = y;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '\n') { pen_x = x; pen_y += f->max_h; continue; }
        int i = glyph_index(c);
        if (i < 0 || !f->glyph_pixels[i] || f->glyph_w[i] == 0) {
            pen_x += 4;  /* unknown */
            continue;
        }
        /* The space-character frame in this font still has non-empty
         * subframes (a baseline underline/shadow used for kerning/layout).
         * Don't render it — just advance by its nominal width. */
        if (c == ' ') {
            pen_x += f->glyph_adv[i];
            continue;
        }
        int draw_y = pen_y + (f->baseline - f->glyph_oy[i]);
        Blit_RGBA(dst, pen_x, draw_y,
                  f->glyph_pixels[i], f->glyph_w[i], f->glyph_h[i]);
        pen_x += f->glyph_adv[i] + font_kern(f, c, (unsigned char)s[1]);
    }
}
