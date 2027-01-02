/*
 * minimap.c -- in-battle minimap widget (Phase B2 scope).
 *
 * Displays the TNT's pre-rendered overview image (ingame_minimap_bg,
 * 8-bit paletted, ~440×431 in shipped maps) in the top-right of the
 * window. Uses the world's terrain palette to expand the 8-bit indices
 * into RGBA, uploads once per world load, and SDL_RenderCopy-scales
 * to a fixed corner size on every draw.
 *
 * Over that image go the fog composite, one dot per visible unit in
 * its owner's colour, and the camera-viewport outline, in that order.
 * The original composites the same three layers and puts the view box
 * on top of the blips (legacy:208152-208344).
 *
 * Placement comes from the HUD: the minimap fills the sidebar column
 * above the sidebar panel art, the slot legacy leaves for it. The
 * in-game .gui authors no widget there, the engine owns the radar
 * surface (:207443-208600). Tab puts the same radar over the whole play
 * area, its blips shaped by the kind of unit (:207379-207425,
 * :208481-208500).
 */

#include "tak_minimap.h"
#include "tak_gaf.h"
#include "tak_gpu.h"
#include "tak_palette.h"
#include "tak_world.h"
#include "tak_memory.h"
#include "tak_fog.h"
#include "tak_hud.h"
#include "tak_ui.h"
#include "tak_unit.h"
#include "tak_terrain.h"
#include "tak_click_map.h"
#include <stdio.h>
#include <string.h>

static struct {
    GPU_Texture *tex;
    int          src_w;    /* native source dims, for aspect-preserving draw */
    int          src_h;
    /* The fog over the radar, a pixel per fog cell, drawn scaled. */
    SDL_Texture *fog_tex;
    int          fog_w, fog_h;
    uint8_t     *fog_px;
    uint8_t     *fog_cells;
    int          fog_valid, fog_los, fog_clear;
} mm;

/* Tab's full screen radar (legacy:208746-208770), which only Tab
 * puts away. */
static int g_mm_large;

void Minimap_SetLarge(int on) { g_mm_large = on ? 1 : 0; }
int  Minimap_IsLarge(void) { return g_mm_large; }

/* The large radar's blips from anims/blips.gaf, five shapes by the kind
 * of unit, each with a frame per player colour (legacy:207767-207826,
 * legacy:208481-208500). */
#define MM_BLIP_KINDS   5
#define MM_BLIP_COLOURS 10
static struct {
    GPU_Texture *tex[MM_BLIP_KINDS][MM_BLIP_COLOURS];
    int          w[MM_BLIP_KINDS], h[MM_BLIP_KINDS];
    int          ox[MM_BLIP_KINDS], oy[MM_BLIP_KINDS];
    uint32_t     gen;
    int          tried;
} mb;

static void blips_free(TAK_Platform *plat) {
    for (int k = 0; k < MM_BLIP_KINDS; k++)
        for (int c = 0; c < MM_BLIP_COLOURS; c++) {
            if (mb.tex[k][c] && plat) GPU_FreeTexture(plat, mb.tex[k][c]);
            mb.tex[k][c] = NULL;
        }
    mb.tried = 0;
}

static void blips_load(TAK_Platform *plat) {
    if (mb.tried && mb.gen == plat->renderer_gen) return;
    /* Textures of a renderer that is gone are dropped, not freed. */
    if (mb.gen != plat->renderer_gen) memset(mb.tex, 0, sizeof mb.tex);
    else blips_free(plat);
    mb.tried = 1;
    mb.gen = plat->renderer_gen;
    /* The blips' colours are the fx palette's, where frame c's fill is
     * player colour c. */
    Palette pal;
    if (Palette_LoadPCX(&pal, "data/palettes/fx.pcx") != 0) return;
    GAFFile *gaf = NULL;
    if (GAF_Open(&gaf, "data/anims/blips.gaf") != 0 || !gaf) return;
    uint32_t table[256];
    SDL_PixelFormat *fmt = SDL_AllocFormat(SDL_PIXELFORMAT_RGBA32);
    if (!fmt) { GAF_Close(gaf); return; }
    Palette_BuildRGBATable(&pal, fmt, table, 9);
    SDL_FreeFormat(fmt);
    for (int k = 0; k < MM_BLIP_KINDS; k++) {
        char name[16];
        snprintf(name, sizeof name, "radblips0%d", k + 1);
        int entry = GAF_FindSequence(gaf, name);
        if (entry < 0) continue;
        for (int c = 0; c < MM_BLIP_COLOURS; c++) {
            FrameHeader *fh = NULL;
            if (GAF_GetFrameInfo(gaf, (uint32_t)entry, c, &fh) != 0 || !fh) break;
            uint32_t *px = GAF_DecodeFrameRGBA(gaf, fh, table);
            if (!px) continue;
            mb.tex[k][c] = GPU_UploadRGBA(plat, px, fh->width, fh->height);
            tak_free(px);
            if (!mb.tex[k][c]) continue;
            GPU_SetTextureFilter(mb.tex[k][c], 0);
            GPU_SetTextureBlend(mb.tex[k][c], GPU_BLEND_ALPHA);
            mb.w[k] = fh->width;
            mb.h[k] = fh->height;
            mb.ox[k] = fh->offset_x;
            mb.oy[k] = fh->offset_y;
        }
    }
    GAF_Close(gaf);
}

/* The blip a unit takes on the large radar: a building that builds, a
 * building, a flyer, a floater, anything else (legacy:208481-208500). */
static int blip_kind(const UnitDef *d) {
    if (!d) return 0;
    if (!(d->max_velocity > 0.0f))
        return (d->cap_flags & UNIT_CAP_BUILDER) ? 3 : 1;
    if (d->can_fly) return 4;
    if (d->floater) return 2;
    return 0;
}

int Minimap_Init(TAK_Platform *plat) {
    if (!plat) return -1;
    if (mm.tex) return 0;  /* idempotent re-entry (ESC-to-menu-and-back) */

    const GameWorld *world = World_Get();
    if (!world || !world->tnt.ingame_minimap_bg ||
        world->tnt.minimap_bg_w <= 0 || world->tnt.minimap_bg_h <= 0) {
        fprintf(stderr, "Minimap_Init: no ingame_minimap_bg on loaded world\n");
        return -1;
    }

    int w = world->tnt.minimap_bg_w;
    int h = world->tnt.minimap_bg_h;

    /* Palette-expand: one RGBA lookup per source byte. The image is
     * small (~190K pixels), this is ~1 ms of work, not worth any
     * SIMD. */
    size_t n = (size_t)w * (size_t)h;
    uint32_t *rgba = (uint32_t *)tak_malloc(n * sizeof(uint32_t));
    if (!rgba) return -1;
    const uint8_t *src = world->tnt.ingame_minimap_bg;
    for (size_t i = 0; i < n; i++) {
        rgba[i] = world->terrain_rgba[src[i]];
    }

    mm.tex = GPU_UploadRGBA(plat, rgba, w, h);
    tak_free(rgba);
    if (!mm.tex) {
        fprintf(stderr, "Minimap_Init: GPU_UploadRGBA failed\n");
        return -1;
    }

    /* Minimap is nearly always drawn at a size smaller than its source
     * resolution, so prefer linear filtering over nearest. */
    GPU_SetTextureFilter(mm.tex, 1);

    mm.src_w = w;
    mm.src_h = h;
    fprintf(stderr, "Minimap_Init: %dx%d uploaded\n", w, h);
    return 0;
}

/* The minimap slot is the sidebar column above the sidebar panel art.
 * The HUD reads it off the dialog and returns it in window pixels.
 * Returns 0 when there's no minimap or no slot. */
static int minimap_slot_rect(TAK_Platform *plat, SDL_Rect *out) {
    if (!plat || !mm.tex) return 0;
    /* The large radar fills the play area, the screen less the sidebar
     * and the bottom strip (legacy:207379-207425). */
    if (g_mm_large) return HUD_GetViewportRect(plat, out);
    return HUD_GetMinimapRect(plat, out);
}

/* Unit blip size. The original loads five blip shapes from the blips
 * anim file and picks between them by unit kind, but only once the
 * expanded map view is up (legacy:208481). The corner radar always
 * takes the first shape (legacy:208480), a 4x4 frame whose hotspot
 * sits one pixel in from its top-left corner. */
#define MINIMAP_DOT_PX      4
#define MINIMAP_DOT_ORIGIN  1

/* Where the map image itself lands: aspect-preserving fit, centred in
 * the slot. Legacy fits the map into the radar surface the same way
 * (:208355-208400). Whatever the fit leaves over stays black. */
/* The radar is the play area. The picture shows the original's, so with
 * the border open (D-062) the radar grows by the border's share past it. */
static int minimap_compute_rect(TAK_Platform *plat, SDL_Rect *out) {
    SDL_Rect slot;
    if (mm.src_w <= 0 || mm.src_h <= 0) return 0;
    if (!minimap_slot_rect(plat, &slot)) return 0;
    if (slot.w <= 0 || slot.h <= 0) return 0;

    float aw = (float)mm.src_w, ah = (float)mm.src_h;
    const GameWorld *world = World_Get();
    if (world && World_BorderedW(world) > 0 && World_BorderedH(world) > 0) {
        aw *= (float)World_PlayW(world) / (float)World_BorderedW(world);
        ah *= (float)World_PlayH(world) / (float)World_BorderedH(world);
    }
    int dw = slot.w;
    int dh = (int)((float)slot.w * ah / aw + 0.5f);
    if (dh > slot.h) {
        dh = slot.h;
        dw = (int)((float)slot.h * aw / ah + 0.5f);
    }
    out->x = slot.x + (slot.w - dw) / 2;
    out->y = slot.y + (slot.h - dh) / 2;
    out->w = dw;
    out->h = dh;
    return 1;
}

/* Where the picture lies on the radar: all of it, or its top left with
 * the border open, the strip past it left dark. */
static SDL_Rect minimap_picture_rect(const GameWorld *world, const SDL_Rect *map) {
    SDL_Rect pic = *map;
    if (world && World_PlayW(world) > 0 && World_PlayH(world) > 0) {
        pic.w = (int)((int64_t)map->w * World_BorderedW(world) / World_PlayW(world));
        pic.h = (int)((int64_t)map->h * World_BorderedH(world) / World_PlayH(world));
    }
    return pic;
}

/* The radar picture is the play area as the screen shows it: a point
 * lands at its drawn row, lifted by half its height, scaled by the radar
 * over the play area (legacy:208475-208479). */
static int minimap_px_x(const GameWorld *world, const SDL_Rect *map, int32_t x) {
    return map->x + (int)((int64_t)x * map->w / World_PlayW(world));
}

static int minimap_px_y(const GameWorld *world, const SDL_Rect *map, int32_t drawn_y) {
    return map->y + (int)((int64_t)drawn_y * map->h / World_PlayH(world));
}

/* Dot rect for a point at x on drawn row drawn_y, clipped to the map
 * rect. Returns 0 when the dot falls outside it. */
static int minimap_dot_rect(const GameWorld *world, const SDL_Rect *map,
                            int32_t world_x, int32_t drawn_y,
                            SDL_Rect *out) {
    if (!world || world->map_pixels_w <= 0 || world->map_pixels_h <= 0)
        return 0;
    int mx = minimap_px_x(world, map, world_x);
    int my = minimap_px_y(world, map, drawn_y);
    SDL_Rect r = { mx - MINIMAP_DOT_ORIGIN, my - MINIMAP_DOT_ORIGIN,
                   MINIMAP_DOT_PX, MINIMAP_DOT_PX };
    if (!SDL_IntersectRect(&r, map, out)) return 0;
    return 1;
}

/* One dot per unit the local player may see, in that unit's owner
 * colour. The original walks the whole unit array on every radar
 * refresh and draws every unit carrying the minimap-visible bit
 * (legacy:208470-208524), colouring the blip from the owner's player
 * record rather than the viewer's (legacy:208505). Own units carry the
 * bit unconditionally, anyone else's while the local player's sight
 * covers the ground they stand on, or with Line of Sight off while that
 * ground is explored (legacy:208633-208707), which is the rule
 * Units_IsVisibleToLocalPlayer applies, or while the viewer's radar
 * reaches them (legacy:208642-208655). */
static int minimap_shows_unit(const GameWorld *world, const Unit *u) {
    /* +Radar shows every unit (legacy:208463-208465). */
    int me = Units_LocalPlayer();
    if (world && me >= 1 && me <= TAK_MAX_PLAYERS && world->console.radar[me]) return 1;
    return Units_IsVisibleToLocalPlayer(u) || Units_RadarShowsToLocalPlayer(u);
}

/* The large radar's blips, at the art's own size on the canvas. */
static void minimap_draw_unit_blips(TAK_Platform *plat, const GameWorld *world,
                                    const SDL_Rect *map) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (!units || count <= 0) return;
    blips_load(plat);
    SDL_Rect play_win, play_canvas;
    float scale = 1.0f;
    if (HUD_GetViewportRect(plat, &play_win) && HUD_GetViewportCanvasRect(&play_canvas) &&
        play_canvas.w > 0)
        scale = (float)play_win.w / (float)play_canvas.w;
    SDL_Rect clip_was;
    int clipped = SDL_RenderIsClipEnabled(plat->renderer);
    SDL_RenderGetClipRect(plat->renderer, &clip_was);
    SDL_RenderSetClipRect(plat->renderer, map);
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!minimap_shows_unit(world, u)) continue;
        int k = blip_kind(Units_GetDef(u->def_idx));
        int c = u->team_color_idx;
        if (c < 0 || c >= MM_BLIP_COLOURS || !mb.tex[k][c]) continue;
        int mx = minimap_px_x(world, map, u->world_x);
        int my = minimap_px_y(world, map, Units_DrawnY(world, u));
        SDL_Rect dst = { mx - (int)((float)mb.ox[k] * scale),
                         my - (int)((float)mb.oy[k] * scale),
                         (int)((float)mb.w[k] * scale + 0.5f),
                         (int)((float)mb.h[k] * scale + 0.5f) };
        GPU_DrawToWindow(plat, mb.tex[k][c], NULL, &dst);
    }
    SDL_RenderSetClipRect(plat->renderer, clipped ? &clip_was : NULL);
}

static void minimap_draw_unit_dots(TAK_Platform *plat, const GameWorld *world,
                                   const SDL_Rect *map) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (!units || count <= 0) return;

    SDL_BlendMode prev;
    SDL_GetRenderDrawBlendMode(plat->renderer, &prev);
    SDL_SetRenderDrawBlendMode(plat->renderer, SDL_BLENDMODE_NONE);
    /* Keep painter order where enemy and friendly dots overlap. Batch
     * only consecutive equal colours, with bounded stack use. */
    enum { DOT_BATCH = 128 };
    SDL_Rect dots[DOT_BATCH];
    int used = 0;
    uint32_t colour = 0;
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        /* Riders in a transport get no blip of their own
         * (legacy:208474), and TRANSPORTED is not ACTIVE here. */
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!minimap_shows_unit(world, u)) continue;
        SDL_Rect dot;
        if (!minimap_dot_rect(world, map, u->world_x, Units_DrawnY(world, u), &dot))
            continue;
        uint32_t rgba = Units_GetTeamColorRGBA(u->team_color_idx);
        if (used && (rgba != colour || used == DOT_BATCH)) {
            SDL_RenderFillRects(plat->renderer, dots, used);
            used = 0;
        }
        if (!used) {
            colour = rgba;
            SDL_SetRenderDrawColor(plat->renderer, (uint8_t)rgba,
                                   (uint8_t)(rgba >> 8), (uint8_t)(rgba >> 16), 255);
        }
        dots[used++] = dot;
    }
    if (used) SDL_RenderFillRects(plat->renderer, dots, used);
    SDL_SetRenderDrawBlendMode(plat->renderer, prev);
}

/* ── The picture, without a renderer ──────────────────────────────── */

static void thumb_put(uint8_t *out, int tw, int th, int x, int y,
                      uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= tw || y >= th) return;
    uint8_t *p = out + ((size_t)y * (size_t)tw + (size_t)x) * 3u;
    p[0] = r; p[1] = g; p[2] = b;
}

int Minimap_RenderThumbnail(uint8_t *out_rgb, int tw, int th) {
    const GameWorld *world = World_Get();
    if (!out_rgb || tw <= 0 || th <= 0) return -1;
    if (!world || !world->tnt.ingame_minimap_bg ||
        world->tnt.minimap_bg_w <= 0 || world->tnt.minimap_bg_h <= 0) {
        return -1;
    }
    SDL_PixelFormat *fmt = UI_RGBAFormat();
    if (!fmt) return -1;

    const int sw = world->tnt.minimap_bg_w;
    const int sh = world->tnt.minimap_bg_h;
    const uint8_t *src = world->tnt.ingame_minimap_bg;

    /* Nearest sample of the overview image. The sidebar radar fits the
     * image to its slot and leaves the margin black. Here the panel is
     * the play area, so the image is stretched over the original's part
     * of it, and the rest, with the border open, is left black. */
    SDL_Rect panel = { 0, 0, tw, th };
    SDL_Rect pic = minimap_picture_rect(world, &panel);
    if (pic.w < 1) pic.w = 1;
    if (pic.h < 1) pic.h = 1;
    for (int y = 0; y < th; y++) {
        int sy = (int)(((int64_t)y * sh) / pic.h);
        for (int x = 0; x < tw; x++) {
            int sx = (int)(((int64_t)x * sw) / pic.w);
            if (sx >= sw || sy >= sh) {
                thumb_put(out_rgb, tw, th, x, y, 0, 0, 0);
                continue;
            }
            uint8_t r, g, b;
            SDL_GetRGB(world->terrain_rgba[src[(size_t)sy * (size_t)sw + sx]],
                       fmt, &r, &g, &b);
            thumb_put(out_rgb, tw, th, x, y, r, g, b);
        }
    }

    /* Fog, the same three cases the radar composites: never seen is
     * black, seen and not currently visible is darkened, visible is
     * left alone. The middle case needs Line of Sight on
     * (legacy:208407-208418, legacy:167211-167219). */
    int viewer = Fog_Viewer();
    if (viewer >= 0 &&
        viewer <= TAK_MAX_PLAYERS && world->fog_layers[viewer] &&
        world->map_pixels_w > 0 && world->map_pixels_h > 0) {
        const uint8_t *fog = world->fog_layers[viewer];
        for (int y = 0; y < th; y++) {
            int wy = (int)(((int64_t)y * world->map_pixels_h) / th);
            int fy = wy / world->fog_cell_px;
            if (fy < 0) fy = 0;
            if (fy >= world->fog_h) fy = world->fog_h - 1;
            for (int x = 0; x < tw; x++) {
                int wx = (int)(((int64_t)x * world->map_pixels_w) / tw);
                int fx = wx / world->fog_cell_px;
                if (fx < 0) fx = 0;
                if (fx >= world->fog_w) fx = world->fog_w - 1;
                int st = fog[(size_t)fy * (size_t)world->fog_w + fx];
                if (st == TAK_FOG_VISIBLE) continue;
                if (st == TAK_FOG_EXPLORED && !world->cfg.line_of_sight)
                    continue;
                uint8_t *p = out_rgb + ((size_t)y * (size_t)tw + x) * 3u;
                if (st == TAK_FOG_EXPLORED) {
                    /* The radar's stand in for the shade table, which
                     * is a 120 of 255 black over what is there. */
                    p[0] = (uint8_t)((int)p[0] * 135 / 255);
                    p[1] = (uint8_t)((int)p[1] * 135 / 255);
                    p[2] = (uint8_t)((int)p[2] * 135 / 255);
                } else {
                    p[0] = p[1] = p[2] = 0;
                }
            }
        }
    }

    /* One dot per unit the viewer may see, in its owner's colour. Two
     * pixels at this scale, where the radar draws four. */
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (units && count > 0 && world->map_pixels_w > 0 && world->map_pixels_h > 0) {
        for (int i = 0; i < count; i++) {
            const Unit *u = &units[i];
            if (u->alive != UNIT_ALIVE_ACTIVE) continue;
            if (!minimap_shows_unit(world, u)) continue;
            int dx = (int)(((int64_t)u->world_x * tw) / World_PlayW(world));
            int dy = (int)(((int64_t)Units_DrawnY(world, u) * th) / World_PlayH(world));
            uint32_t rgba = Units_GetTeamColorRGBA(u->team_color_idx);
            uint8_t r = (uint8_t)(rgba & 0xFFu);
            uint8_t g = (uint8_t)((rgba >> 8) & 0xFFu);
            uint8_t b = (uint8_t)((rgba >> 16) & 0xFFu);
            for (int oy = 0; oy < 2; oy++) {
                for (int ox = 0; ox < 2; ox++) {
                    thumb_put(out_rgb, tw, th, dx + ox, dy + oy, r, g, b);
                }
            }
        }
    }
    return 0;
}

static uint32_t g_fog_draws;
uint32_t Minimap_DebugFogDraws(void) { return g_fog_draws; }
int Minimap_DebugMapRect(TAK_Platform *plat, SDL_Rect *out) {
    return plat && out && mm.tex ? minimap_compute_rect(plat, out) : 0;
}

int Minimap_DebugPictureRect(TAK_Platform *plat, SDL_Rect *out) {
    SDL_Rect map;
    if (!out || !Minimap_DebugMapRect(plat, &map)) return 0;
    *out = minimap_picture_rect(World_Get(), &map);
    return 1;
}

int Minimap_DebugDotRect(TAK_Platform *plat, int32_t world_x, int32_t world_y,
                         SDL_Rect *out) {
    SDL_Rect map;
    const GameWorld *world = World_Get();
    if (!out || !world) return 0;
    if (!minimap_compute_rect(plat, &map)) return 0;
    /* A walker's dot, drawn at the ground's lift there. */
    int32_t drawn = ClickMap_DrawnY(world_y, (float)Terrain_SampleHeight(world, world_x, world_y),
                                    Units_GetTanTilt());
    return minimap_dot_rect(world, &map, world_x, drawn, out);
}

/* Fog can change between ticks (viewer, reveal or LOS toggle). Compare
 * the actual cells so these changes appear immediately even on pause.
 * The terrain texture, blips and camera remain independent. */
static void minimap_update_fog(const uint8_t *layer, int los) {
    size_t n = (size_t)mm.fog_w * mm.fog_h;
    if (mm.fog_valid && mm.fog_los == los && !memcmp(mm.fog_cells, layer, n))
        return;

    mm.fog_clear = 1;
    for (size_t i = 0; i < n; i++) {
        uint8_t a = 255;
        if (layer[i] == TAK_FOG_VISIBLE) a = 0;
        else if (layer[i] == TAK_FOG_EXPLORED) a = los ? 120 : 0;
        if (a) mm.fog_clear = 0;
        uint8_t *p = &mm.fog_px[i * 4];
        p[0] = p[1] = p[2] = 0;
        p[3] = a;
    }
    mm.fog_valid = 0;
    if (!mm.fog_clear && SDL_UpdateTexture(mm.fog_tex, NULL, mm.fog_px, mm.fog_w * 4))
        return;
    if (mm.fog_cells) {
        memcpy(mm.fog_cells, layer, n);
        mm.fog_los = los;
        mm.fog_valid = 1;
    }
}

void Minimap_Draw(TAK_Platform *plat) {
    if (!plat || !mm.tex) return;
    SDL_Rect slot, dst;
    if (!minimap_slot_rect(plat, &slot)) return;
    if (!minimap_compute_rect(plat, &dst)) return;
    int dw = dst.w;
    int dh = dst.h;

    /* The slot is opaque black under the map image: unmapped ground and
     * the aspect-fit margin read the same as legacy's cleared radar
     * surface (:208407-208418). */
    SDL_BlendMode prev_blend;
    SDL_GetRenderDrawBlendMode(plat->renderer, &prev_blend);
    SDL_SetRenderDrawBlendMode(plat->renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(plat->renderer, 0, 0, 0, 255);
    SDL_RenderFillRect(plat->renderer, &slot);
    SDL_SetRenderDrawBlendMode(plat->renderer, prev_blend);

    const GameWorld *world = World_Get();
    if (!world) {
        fprintf(stderr, "Minimap_Draw: no GameWorld available\n");
        return;
    }
    SDL_Rect pic = minimap_picture_rect(world, &dst);
    GPU_DrawToWindow(plat, mm.tex, NULL, &pic);

    /* Per-cell composite, exactly legacy's three cases (:208407-208418):
     * never seen writes 0 (black), seen but not currently visible takes
     * the map byte through the fog shade table, visible takes it raw. */
    if (world->fog_layers[Fog_Viewer()] && world->fog_w > 0 && world->fog_h > 0) {
        /* A pixel per cell and one scaled draw, where a fill per cell
         * was thousands of draws a frame on a map nobody has seen. */
        if (!mm.fog_tex || !mm.fog_px || mm.fog_w != world->fog_w || mm.fog_h != world->fog_h) {
            if (mm.fog_tex) SDL_DestroyTexture(mm.fog_tex);
            tak_free(mm.fog_px);
            tak_free(mm.fog_cells);
            mm.fog_valid = 0;
            mm.fog_w = world->fog_w;
            mm.fog_h = world->fog_h;
            mm.fog_px = (uint8_t *)tak_malloc((size_t)mm.fog_w * (size_t)mm.fog_h * 4u);
            mm.fog_cells = tak_malloc((size_t)mm.fog_w * mm.fog_h);
            mm.fog_tex = SDL_CreateTexture(plat->renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STREAMING,
                                           mm.fog_w, mm.fog_h);
            if (mm.fog_tex) {
                SDL_SetTextureBlendMode(mm.fog_tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(mm.fog_tex, SDL_ScaleModeNearest);
            }
        }
        if (mm.fog_tex && mm.fog_px) {
            const uint8_t *layer = world->fog_layers[Fog_Viewer()];
            minimap_update_fog(layer, world->cfg.line_of_sight);
        }
        if (mm.fog_tex && mm.fog_px && !mm.fog_clear) {
            /* The cells' edges as the fills had them. */
            SDL_Rect rc = {
                dst.x, dst.y,
                mm.fog_w * world->fog_cell_px * dw / world->map_pixels_w,
                mm.fog_h * world->fog_cell_px * dh / world->map_pixels_h
            };
            /* A fog grid a little past the map's edge stays on the map. */
            SDL_Rect clip_was;
            int clipped = SDL_RenderIsClipEnabled(plat->renderer);
            SDL_RenderGetClipRect(plat->renderer, &clip_was);
            SDL_RenderSetClipRect(plat->renderer, &dst);
            SDL_RenderCopy(plat->renderer, mm.fog_tex, NULL, &rc);
            SDL_RenderSetClipRect(plat->renderer, clipped ? &clip_was : NULL);
            g_fog_draws++;
        }
    }

    if (g_mm_large) minimap_draw_unit_blips(plat, world, &dst);
    else minimap_draw_unit_dots(plat, world, &dst);

    /* Camera-viewport indicator, scaled over the play area as the
     * picture is (legacy:207415-207423), clipped to the minimap rect so a
     * very small viewport doesn't visually detach into a stray box. */
    int cx = dst.x + (world->cam_x * dw / World_PlayW(world));
    int cy = dst.y + (world->cam_y * dh / World_PlayH(world));
    int cw = world->viewport_w * dw / World_PlayW(world);
    int ch = world->viewport_h * dh / World_PlayH(world);
    /* Minimum 8×8 so the indicator stays visible on huge maps. */
    if (cw < 8) cw = 8;
    if (ch < 8) ch = 8;
    /* Clip to minimap bounds. */
    if (cx < dst.x) { cw -= (dst.x - cx); cx = dst.x; }
    if (cy < dst.y) { ch -= (dst.y - cy); cy = dst.y; }
    if (cx + cw > dst.x + dw) cw = dst.x + dw - cx;
    if (cy + ch > dst.y + dh) ch = dst.y + dh - cy;
    SDL_Rect camera_rect = { cx, cy, cw, ch };

    SDL_SetRenderDrawColor(plat->renderer, 230, 220, 120, 200);
    SDL_RenderDrawRect(plat->renderer, &camera_rect);
}

int Minimap_PointToWorld(TAK_Platform *plat, int win_x, int win_y, int clamp,
                         int32_t *out_x, int32_t *out_y) {
    if (!plat || !out_x || !out_y || !mm.tex) return 0;
    const GameWorld *world = World_Get();
    if (!world || !world->loaded) return 0;
    SDL_Rect dst, slot;
    if (!minimap_compute_rect(plat, &dst) || dst.w < 1 || dst.h < 1) return 0;
    /* The whole large radar reads as the map, its margins held to the
     * map's edge (legacy:243931-243965). */
    const SDL_Rect *area = (g_mm_large && minimap_slot_rect(plat, &slot)) ? &slot : &dst;
    int inside = win_x >= area->x && win_x < area->x + area->w &&
                 win_y >= area->y && win_y < area->y + area->h;
    if (!inside && !clamp) return 0;
    if (win_x < dst.x) win_x = dst.x;
    if (win_x > dst.x + dst.w - 1) win_x = dst.x + dst.w - 1;
    if (win_y < dst.y) win_y = dst.y;
    if (win_y > dst.y + dst.h - 1) win_y = dst.y + dst.h - 1;
    /* The radar's own scale over the play area, a flat point the
     * ground under it is taken from (legacy:208734-208740, :243952-243979). */
    *out_x = (int32_t)((int64_t)(win_x - dst.x) * World_PlayW(world) / dst.w);
    *out_y = (int32_t)((int64_t)(win_y - dst.y) * World_PlayH(world) / dst.h);
    return 1;
}

int Minimap_UnitAt(TAK_Platform *plat, int win_x, int win_y) {
    const GameWorld *world = World_Get();
    SDL_Rect map;
    if (!plat || !world || !world->loaded || !mm.tex ||
        world->map_pixels_w <= 0 || world->map_pixels_h <= 0 ||
        !minimap_compute_rect(plat, &map))
        return -1;
    /* The original keeps where it drew each blip and takes the nearest
     * under four in squared radar pixels (legacy:208518-208522,
     * legacy:238386-238401). */
    const float s = plat->scale > 0.0f ? plat->scale : 1.0f;
    float best = 4.0f * s * s;
    int pick = -1, count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; units && i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || !minimap_shows_unit(world, u)) continue;
        const float dx = (float)(win_x - minimap_px_x(world, &map, u->world_x));
        const float dy = (float)(win_y - minimap_px_y(world, &map, Units_DrawnY(world, u)));
        if (dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            pick = i;
        }
    }
    return pick;
}

void Minimap_Shutdown(TAK_Platform *plat) {
    g_mm_large = 0;
    if (mb.gen == (plat ? plat->renderer_gen : 0u)) blips_free(plat);
    memset(&mb, 0, sizeof mb);
    if (mm.fog_tex) SDL_DestroyTexture(mm.fog_tex);
    mm.fog_tex = NULL;
    tak_free(mm.fog_px);
    mm.fog_px = NULL;
    tak_free(mm.fog_cells);
    mm.fog_cells = NULL;
    mm.fog_valid = 0;
    mm.fog_w = mm.fog_h = 0;
    if (mm.tex) {
        GPU_FreeTexture(plat, mm.tex);
        mm.tex = NULL;
    }
    mm.src_w = 0;
    mm.src_h = 0;
}
