#ifndef TAK_FONT_H
#define TAK_FONT_H

#include "tak_types.h"
#include <SDL.h>

/*
 * TAK font rendering.
 *
 * Fonts are GAFs with a single entry containing 256 frames — one per ASCII
 * code point. The matching .pcx supplies the palette; transparency index is
 * the GAF transparency (usually 9, same as sprites). A matching .tdf can
 * define a kerning/tracking table — not yet parsed.
 *
 * Load once; draw strings anywhere. No kerning yet, just per-character width.
 */

typedef struct Font Font;

/* Load a font from its GAF + PCX pair under the data dir (e.g.
 * "data/fonts/b_times new roman (100b)"). Returns NULL on failure. */
Font *Font_Load(const char *base_path, SDL_PixelFormat *rgba_format);

/* Free a font. */
void Font_Free(Font *f);

/* Draw a null-terminated ASCII string onto `dst` with its top-left at (x, y).
 * The top of tall glyphs lines up with `y`. */
void Font_DrawString(Font *f, SDL_Surface *dst, int x, int y, const char *s);

/* Measure a string's on-screen width in pixels (for centering / alignment). */
int Font_MeasureString(Font *f, const char *s);

/* Rough "line height" for the font — tallest glyph among printable ASCII. */
int Font_LineHeight(Font *f);

/* How many bytes of the line at `s`, up to its end or a newline, fit in
 * `w` px: glyphs are taken while the run stays inside, the way the
 * original cuts a static's line at its cell (legacy:335603-335622). */
int Font_FitCount(Font *f, const char *s, int w);

/* One line of `s` in `box` with its pen at `y`, centred or from the
 * left edge. A line wider than the box starts at the left edge and stops
 * at the last whole glyph inside, as the original's do (legacy:335603-
 * 335631). Returns the bytes drawn. A NULL `dst` only measures. */
int Font_DrawLineInBox(Font *f, SDL_Surface *dst, SDL_Rect box, int y, int centre,
                       const char *s);

/* `s` broken at spaces into lines no wider than `w`, a newline between
 * them in `out`. A word wider than `w` breaks between glyphs. Returns the
 * number of lines. */
int Font_WrapText(Font *f, const char *s, int w, char *out, int cap);

/* The pen Y that centres one line in a cell `cell_h` tall. It takes no
 * string on purpose: a help strip shows a different caption per button,
 * and centring each on its own ink makes the line jump. */
int Font_CenterY(Font *f, int cell_y, int cell_h);

/* How far below the y handed to Font_DrawString the baseline sits. The
 * original takes it from the height of the one glyph 'I' as it loads the
 * sheet (legacy:335147) and adds it to the y of every glyph it draws
 * (legacy:335439), which is how a sheet of oversized decorative capitals
 * shares a baseline with the small glyphs beside it. */
int Font_Baseline(Font *f);

/* Where a string's ink lands relative to the y passed to Font_DrawString:
 * *out_top is the first painted row, *out_bottom one past the last.
 * Returns 0, or -1 when nothing would be painted. */
int Font_InkExtent(Font *f, const char *s, int *out_top, int *out_bottom);

#endif /* TAK_FONT_H */
