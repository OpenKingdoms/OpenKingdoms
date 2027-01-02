/*
 * test_view3d.c -- the 3D view leaves the classic view untouched.
 *
 * A battle drawn once in the classic view, then in the 3D view, then
 * in the classic view again has to give the same classic pixels as if
 * the 3D view had never been up, the camera has to come back over the
 * same ground, and the selection has to survive. The 3D frame itself
 * has to be a real picture, and its pointer has to land where the
 * camera looks. The read only accessors the view depends on are
 * checked here too.
 *
 * It needs game data and a window with a GL context, so it carries
 * the needs-data label and runs under the shared test lock. Where the
 * opengl renderer cannot be made, every case skips.
 */

#include "test_framework.h"

#include "tak_battle_config.h"
#include "tak_crash.h"
#include "tak_features.h"
#include "tak_gameloop.h"
#include "tak_hpi.h"
#include "tak_economy.h"
#include "tak_hud.h"
#include "tak_ingame.h"
#include "tak_loading.h"
#include "tak_minimap.h"
#include "tak_platform.h"
#include "tak_terrain.h"
#include "tak_ui.h"
#include "tak_unit.h"
#include "tak_fog.h"
#include "tak_game_sound.h"
#include "tak_memory.h"
#include "tak_quake.h"
#include "tak_view.h"
#include "tak_view3d.h"
#include "tak_view_shake.h"
#include "tak_model_store.h"
#include "tak_tex_atlas.h"
#include "tak_sim_hash.h"
#include "tak_savegame.h"
#include "tak_gl3d.h"
#include "tak_world.h"
#include "tak_util.h"
#include "tak_palette.h"
#include "tak_paths.h"

#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif
#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

#define MAP_NAME  "two castles"
#define MAP_WORLD "aramon"
#define WIN_W 800
#define WIN_H 600

/* The classic renderer's frame counter steps once per render and picks
 * frame counter/4 of every animated feature sprite (and counter/2 of a
 * flyer's shadow strip), so two classic frames of a frozen world draw
 * the same picture only when they are a whole number of every one of
 * those cycles apart. This works that number out for the map. */
static int gcd_int(int a, int b) {
    while (b) { int t = a % b; a = b; b = t; }
    return a;
}

static int classic_phase(const GameWorld *world) {
    int phase = 4;
    for (int i = 0; i < world->feature_count; i++) {
        const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
        if (!fd || fd->object[0] || !fd->filename[0]) continue;
        const uint32_t *px = NULL;
        int w = 0, h = 0, ox = 0, oy = 0;
        int frames = Units_FeatureSpriteFrame(fd, world->features_rgba, 0,
                                              &px, &w, &h, &ox, &oy);
        if (frames <= 1) continue;
        int cycle = 4 * frames;
        phase = phase / gcd_int(phase, cycle) * cycle;
    }
    /* A flyer's shadow strip runs its frames every two renders. */
    phase = phase / gcd_int(phase, 20) * 20;
    return phase;
}

static int setup_platform(TAK_Platform *p) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        SKIP_MARK("SDL init failed: %s", SDL_GetError());
        return -1;
    }
    memset(p, 0, sizeof(*p));
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    p->window = SDL_CreateWindow("tak-view3d", SDL_WINDOWPOS_CENTERED,
                                 SDL_WINDOWPOS_CENTERED, WIN_W, WIN_H,
                                 SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
    if (!p->window) { SKIP_MARK("window failed"); return -1; }
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
    SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");
    p->renderer = SDL_CreateRenderer(p->window, -1, SDL_RENDERER_ACCELERATED);
    if (!p->renderer) { SKIP_MARK("no opengl renderer: %s", SDL_GetError()); return -1; }
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(p->renderer, &info) != 0 ||
        !info.name || strcmp(info.name, "opengl") != 0) {
        SKIP_MARK("renderer is not opengl");
        return -1;
    }
    p->renderer_gen = TAK_Platform_NewRendererGen();
    p->canvas_w = 640; p->canvas_h = 480;
    p->window_w = WIN_W; p->window_h = WIN_H;
    p->scale = 1.0f;
    /* No focus: no cursor animation and no scroll, so a frame is a
     * function of the world alone. */
    p->has_focus = 0;
    p->canvas_tex = SDL_CreateTexture(p->renderer, SDL_PIXELFORMAT_RGBA32,
                                      SDL_TEXTUREACCESS_STREAMING,
                                      p->canvas_w, p->canvas_h);
    if (!p->canvas_tex) { SKIP_MARK("canvas texture failed"); return -1; }
    return 0;
}

static void teardown_platform(TAK_Platform *p) {
    if (p->canvas_tex) SDL_DestroyTexture(p->canvas_tex);
    if (p->renderer) SDL_DestroyRenderer(p->renderer);
    if (p->window) SDL_DestroyWindow(p->window);
    SDL_Quit();
}

/* 0 on success, 1 when there is no data or no GL to run against.
 * `data_dir` is the loose file folder, the build's own by default. */
static int boot_with_data(TAK_Platform *plat, GameWorld **out, const char *data_dir);
static int boot(TAK_Platform *plat, GameWorld **out) {
    return boot_with_data(plat, out, TAK_DATA_DIR);
}
static int boot_with_data(TAK_Platform *plat, GameWorld **out, const char *data_dir) {
    if (VFS_IsInitialized()) VFS_Shutdown();
    if (VFS_Init(TAK_GAME_DIR, data_dir) != 0) {
        SKIP_MARK("no data dir");
        return 1;
    }
    if (setup_platform(plat) != 0) { VFS_Shutdown(); return 1; }
    if (UI_Init() != 0) return -1;
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, MAP_NAME, sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.line_of_sight = 0;
    if (World_BeginLoad(plat, &cfg, MAP_NAME, MAP_WORLD) != 0) return -1;
    if (Loading_Init(plat) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 4000 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(plat, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    *out = World_Get();
    if (!*out) return -1;
    if (InGame_Init(plat) != 0) return -1;
    return 0;
}

static void shutdown_all(TAK_Platform *plat) {
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(plat);
    UI_Shutdown();
    teardown_platform(plat);
    VFS_Shutdown();
}

/* One frame with no simulation time: the world stays where it is. */
static int frame(TAK_Platform *plat, Timer *timer) {
    timer->accumulator = 0.0;
    TAK_Platform_FrameBegin(plat);
    return InGame_Tick(plat, timer) == GAMESTATE_IN_GAME;
}

static int capture(TAK_Platform *plat, uint32_t *out) {
    return SDL_RenderReadPixels(plat->renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                                out, WIN_W * 4) == 0;
}

/* Counts the pixels that differ, and on a mismatch says where they are
 * and writes both frames beside the binary for a look. */
static int differing_pixels(const uint32_t *a, const uint32_t *b) {
    int n = 0, x0 = WIN_W, y0 = WIN_H, x1 = -1, y1 = -1;
    for (int i = 0; i < WIN_W * WIN_H; i++) {
        if (a[i] == b[i]) continue;
        n++;
        int x = i % WIN_W, y = i / WIN_W;
        if (x < x0) x0 = x;
        if (y < y0) y0 = y;
        if (x > x1) x1 = x;
        if (y > y1) y1 = y;
    }
    if (n > 0) {
        printf("(%d pixels differ in x %d..%d y %d..%d) ", n, x0, x1, y0, y1);
        SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom((void *)a, WIN_W, WIN_H, 32,
                                                           WIN_W * 4, SDL_PIXELFORMAT_RGBA32);
        if (s) { SDL_SaveBMP(s, "view3d-diff-a.bmp"); SDL_FreeSurface(s); }
        s = SDL_CreateRGBSurfaceWithFormatFrom((void *)b, WIN_W, WIN_H, 32,
                                               WIN_W * 4, SDL_PIXELFORMAT_RGBA32);
        if (s) { SDL_SaveBMP(s, "view3d-diff-b.bmp"); SDL_FreeSurface(s); }
    }
    return n;
}

/* Lit pixels and distinct colours, the same measure the screen suite
 * uses to tell a picture from a blank. */
static void signal_of(const uint32_t *px, int *out_lit, int *out_bins) {
    uint32_t bins[64];
    int nb = 0, lit = 0;
    for (int i = 0; i < WIN_W * WIN_H; i += 3) {
        uint32_t p = px[i];
        uint8_t r = (uint8_t)p, g = (uint8_t)(p >> 8), b = (uint8_t)(p >> 16);
        if (!(r || g || b)) continue;
        lit++;
        uint32_t bin = ((uint32_t)(r >> 4) << 8) | ((uint32_t)(g >> 4) << 4) | (b >> 4);
        int seen = 0;
        for (int k = 0; k < nb; k++) if (bins[k] == bin) { seen = 1; break; }
        if (!seen && nb < 64) bins[nb++] = bin;
    }
    *out_lit = lit;
    *out_bins = nb;
}

TEST(toggling_3d_on_and_off_leaves_the_classic_frame_byte_identical) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    uint32_t *a = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    uint32_t *b = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    uint32_t *c = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    ASSERT(a && b && c);

    /* Something on screen worth comparing: the monarch, selected. */
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    Units_SelectSingle(0);
    world->cam_x = units[0].world_x - world->viewport_w / 2;
    world->cam_y = units[0].world_y - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    const int32_t cam_x0 = world->cam_x, cam_y0 = world->cam_y;

    /* The control: with the world frozen, two classic frames a phase
     * apart draw the same bytes. This is what makes the comparison
     * below mean something. */
    const int phase = classic_phase(world);
    printf("(phase %d) ", phase);
    for (int i = 0; i < phase; i++) ASSERT(frame(&platform, &timer));
    ASSERT(capture(&platform, a));
    for (int i = 0; i < phase; i++) ASSERT(frame(&platform, &timer));
    ASSERT(capture(&platform, b));
    ASSERT_EQ_INT(0, differing_pixels(a, b));
    int lit = 0, bins = 0;
    signal_of(a, &lit, &bins);
    ASSERT(lit > 20000);
    ASSERT(bins >= 8);

    /* Into the 3D view, draw a few frames there, and back. */
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT_EQ_INT(1, InGame_IsView3D());
    for (int i = 0; i < 3; i++) ASSERT(frame(&platform, &timer));
    ASSERT(capture(&platform, c));
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    ASSERT_EQ_INT(0, InGame_IsView3D());
    for (int i = 0; i < phase; i++) ASSERT(frame(&platform, &timer));
    ASSERT(capture(&platform, b));
    ASSERT_EQ_INT(0, differing_pixels(a, b));

    /* The camera came back over the same ground and the selection
     * survived the trip. */
    ASSERT_EQ_INT((int)cam_x0, (int)world->cam_x);
    ASSERT_EQ_INT((int)cam_y0, (int)world->cam_y);
    int sel_n = 0;
    const int *sel = Units_GetSelection(&sel_n);
    ASSERT_EQ_INT(1, sel_n);
    ASSERT_EQ_INT(0, sel[0]);

    /* And the 3D frame was a different, real picture. */
    ASSERT(differing_pixels(a, c) > 20000);
    signal_of(c, &lit, &bins);
    ASSERT(lit > 20000);
    ASSERT(bins >= 8);

    free(a); free(b); free(c);
    shutdown_all(&platform);
}

/* Height of the ground at a point, for the pointer check. */
TEST(the_3d_pointer_lands_where_the_camera_looks) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    const Camera3D *cam = View3D_Camera();
    /* The play area's middle pixel looks at the target. */
    SDL_Rect play = { 0, 0, WIN_W, WIN_H };
    (void)HUD_GetViewportRect(&platform, &play);
    int mx = play.x + play.w / 2, my = play.y + play.h / 2;
    int32_t fx = 0, fy = 0;
    ASSERT_EQ_INT(1, View_3D()->pointer_to_world(world, &platform, mx, my, &fx, &fy));
    int h = Terrain_SampleHeight(world, (int32_t)cam->target_x, (int32_t)cam->target_z);
    int32_t want_y = (int32_t)cam->target_z - (int32_t)((float)h * Units_GetTanTilt());
    ASSERT(abs(fx - (int32_t)cam->target_x) <= 2);
    ASSERT(abs(fy - want_y) <= 3);
    /* Off the play area, over the sidebar, is off the world. */
    ASSERT_EQ_INT(0, View_3D()->pointer_to_world(world, &platform, WIN_W + 50, my, &fx, &fy));
    shutdown_all(&platform);
}

/* The first switch into 3D in a battle opens over the ground the
 * classic view was on. The input step runs before the first 3D frame
 * builds the terrain, and it used to clamp the camera to a map size
 * of nought and throw it into the top left corner. */
TEST(the_first_switch_to_3d_stays_over_the_same_ground) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    world->cam_x = world->map_pixels_w / 2 - world->viewport_w / 2;
    world->cam_y = world->map_pixels_h / 2 - world->viewport_h / 2;
    const int32_t cam_x0 = world->cam_x, cam_y0 = world->cam_y;
    ASSERT(cam_x0 > 200 && cam_y0 > 200);
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    /* The frame's input, as it runs with the window focused. */
    static uint8_t keys[SDL_NUM_SCANCODES], prev[SDL_NUM_SCANCODES];
    View3D_Input(world, &platform, keys, prev, 1.0f / 60.0f, 0, 0, 0, 0);
    printf("(camera at %d,%d, was %d,%d) ", (int)world->cam_x,
           (int)world->cam_y, (int)cam_x0, (int)cam_y0);
    ASSERT_EQ_INT((int)cam_x0, (int)world->cam_x);
    ASSERT_EQ_INT((int)cam_y0, (int)world->cam_y);
    ASSERT(frame(&platform, &timer));
    const Camera3D *cam = View3D_Camera();
    ASSERT_EQ_INT((int)cam_x0 + world->viewport_w / 2, (int)cam->target_x);
    ASSERT_EQ_INT((int)cam_y0 + world->viewport_h / 2, (int)cam->target_z);
    /* And with the terrain up, the input step still keeps it there. */
    View3D_Input(world, &platform, keys, prev, 1.0f / 60.0f, 0, 0, 0, 0);
    ASSERT_EQ_INT((int)cam_x0, (int)world->cam_x);
    shutdown_all(&platform);
}

TEST(a_scroll_in_3d_moves_the_classic_camera_with_it) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    world->cam_x = 400; world->cam_y = 400;
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    const Camera3D *cam = View3D_Camera();
    float tx = cam->target_x, tz = cam->target_z;
    /* The classic preset looks north, so right is east and down is south. */
    View_3D()->scroll(world, 100, 50);
    float scale = cam->dist / 1000.0f;
    ASSERT(cam->target_x > tx + 50.0f * scale);
    ASSERT(cam->target_z > tz + 25.0f * scale);
    ASSERT_EQ_INT((int)cam->target_x - world->viewport_w / 2, (int)world->cam_x);
    ASSERT_EQ_INT((int)cam->target_z - world->viewport_h / 2, (int)world->cam_y);
    /* A minimap jump moves the classic camera; the 3D view follows. */
    world->cam_x = 900; world->cam_y = 700;
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(900 + world->viewport_w / 2, (int)cam->target_x);
    ASSERT_EQ_INT(700 + world->viewport_h / 2, (int)cam->target_z);

    /* As far south-east as it scrolls, the view stays over the play area,
     * the map less its last 32 px east and 128 px south, the classic
     * camera at its stop (legacy:224660-224661, legacy:120388-120399). */
    for (int i = 0; i < 100; i++) View_3D()->scroll(world, 400, 400);
    ASSERT(frame(&platform, &timer));
    printf("(full scroll: 3D over %.0f,%.0f, classic %d,%d, map %d,%d) ", cam->target_x,
           cam->target_z, (int)world->cam_x, (int)world->cam_y, world->map_pixels_w,
           world->map_pixels_h);
    ASSERT_EQ_INT(world->map_pixels_w - 32, (int)cam->target_x);
    ASSERT_EQ_INT(world->map_pixels_h - 128, (int)cam->target_z);
    ASSERT_EQ_INT(world->map_pixels_w - 32 - world->viewport_w, (int)world->cam_x);
    ASSERT_EQ_INT(world->map_pixels_h - 128 - world->viewport_h, (int)world->cam_y);
    /* The border east of the play area takes no order. */
    SDL_Rect play = { 0, 0, WIN_W, WIN_H };
    (void)HUD_GetViewportRect(&platform, &play);
    int hits = 0, in_border = 0;
    for (int py = play.y + 8; py < play.y + play.h; py += 16)
        for (int px = play.x + play.w / 4; px < play.x + play.w; px += 8) {
            int32_t fx = 0, fy = 0;
            if (!View_3D()->pointer_to_world(world, &platform, px, py, &fx, &fy)) continue;
            hits++;
            if (fx >= world->map_pixels_w - 32) in_border++;
        }
    printf("(%d pointer hits, %d in the east border) ", hits, in_border);
    ASSERT(hits > 0);
    ASSERT_EQ_INT(0, in_border);
    shutdown_all(&platform);
}

/* A look through the minimap on the right button moves the 3D view as
 * it does the classic one, with a unit selected (legacy:243714-243716,
 * legacy:243774-243783). */
TEST(a_minimap_look_with_a_selection_moves_the_3d_view) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    SDL_Rect r;
    ASSERT(Minimap_DebugMapRect(&platform, &r));
    int own = -1, n = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n && own < 0; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1) own = i;
    ASSERT(own >= 0);
    Units_SelectSingle(own);
    const Camera3D *cam = View3D_Camera();
    platform.has_focus = 1;
    const int px[2] = { r.x + r.w / 4, r.x + 3 * r.w / 4 };
    const int py[2] = { r.y + r.h / 4, r.y + 3 * r.h / 4 };
    for (int step = 0; step < 2; step++) {
        /* The radar pictures the play area (legacy:208734-208740). */
        const int32_t pw = world->map_pixels_w - 32, ph = world->map_pixels_h - 128;
        int32_t x = (int32_t)((int64_t)(px[step] - r.x) * pw / r.w) - world->viewport_w / 2;
        int32_t y = (int32_t)((int64_t)(py[step] - r.y) * ph / r.h) - world->viewport_h / 2;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x > pw - world->viewport_w) x = pw - world->viewport_w;
        if (y > ph - world->viewport_h) y = ph - world->viewport_h;
        InGame_DebugMouse(1, px[step], py[step], SDL_BUTTON(SDL_BUTTON_RIGHT));
        ASSERT(frame(&platform, &timer));
        /* The view draws before the input, so it follows on the next frame. */
        ASSERT(frame(&platform, &timer));
        printf("(step %d: classic %d,%d want %d,%d, 3D over %.0f,%.0f) ", step,
               (int)world->cam_x, (int)world->cam_y, (int)x, (int)y,
               cam->target_x, cam->target_z);
        ASSERT_EQ_INT((int)x, (int)world->cam_x);
        ASSERT_EQ_INT((int)y, (int)world->cam_y);
        ASSERT_EQ_INT((int)x + world->viewport_w / 2, (int)cam->target_x);
        ASSERT_EQ_INT((int)y + world->viewport_h / 2, (int)cam->target_z);
    }
    InGame_DebugMouse(1, px[1], py[1], 0);
    ASSERT(frame(&platform, &timer));
    InGame_DebugMouse(0, 0, 0, 0);
    platform.has_focus = 0;

    /* With the whole map (D-062) the radar is the whole map, its picture
     * over the original's play area at the same scale, so a point at the
     * play area's corner sits at the picture's and nothing drifts. */
    TAK_Rules_Set(&world->cfg, TAK_ENH_WHOLE_MAP, 1);
    SDL_Rect wm, pic;
    int got_rects = Minimap_DebugMapRect(&platform, &wm) &&
                    Minimap_DebugPictureRect(&platform, &pic);
    int32_t cx = -1, cy = -1, ex = -1, ey = -1;
    int got_corner = got_rects &&
        Minimap_PointToWorld(&platform, pic.x + pic.w, pic.y + pic.h, 1, &cx, &cy);
    int got_edge = got_rects &&
        Minimap_PointToWorld(&platform, wm.x + wm.w - 1, wm.y + wm.h - 1, 1, &ex, &ey);
    TAK_Rules_Set(&world->cfg, TAK_ENH_WHOLE_MAP, 0);
    const int W = world->map_pixels_w, H = world->map_pixels_h;
    printf("(whole map: radar %dx%d, picture %dx%d, its corner at %d,%d, "
           "the radar's at %d,%d) ", wm.w, wm.h, pic.w, pic.h, (int)cx, (int)cy,
           (int)ex, (int)ey);
    ASSERT(got_rects && got_corner && got_edge);
    ASSERT(pic.w < wm.w && pic.h < wm.h);
    ASSERT_EQ_INT(wm.x, pic.x);
    ASSERT_EQ_INT(wm.y, pic.y);
    ASSERT(abs(pic.w - (int)((int64_t)wm.w * (W - 32) / W)) <= 1);
    ASSERT(abs(pic.h - (int)((int64_t)wm.h * (H - 128) / H)) <= 1);
    const int tol_x = 2 * W / wm.w + 1, tol_y = 2 * H / wm.h + 1;
    ASSERT(abs((int)cx - (W - 32)) <= tol_x);
    ASSERT(abs((int)cy - (H - 128)) <= tol_y);
    ASSERT(abs((int)ex - W) <= tol_x);
    ASSERT(abs((int)ey - H) <= tol_y);
    shutdown_all(&platform);
}

TEST(the_accessors_hand_out_the_baked_model_and_its_pose) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);

    UnitMesh *m = Units_BakeObjectMesh("araking", 0);
    ASSERT_NOT_NULL(m);
    ASSERT(m->node_count > 1);
    ASSERT(m->vert_count > 0);
    ASSERT_EQ_INT(-1, (int)m->nodes[0].parent);
    /* Every vertex names a node the mesh has. */
    for (int v = 0; v < m->vert_count; v++) ASSERT(m->vert_node_idx[v] < m->node_count);
    /* At rest each node sits at its parent plus its own offset. */
    UnitNodeXform xf[UNIT_MESH_MAX_NODES];
    Units_ComposeNodeXforms(m, NULL, xf, 1);
    for (int i = 1; i < m->node_count; i++) {
        int p = m->nodes[i].parent;
        ASSERT(p >= 0 && p < i);
        for (int k = 0; k < 3; k++) {
            /* Offsets run to a million model units, so a float sum is
             * only good to a fraction of a unit. */
            float want = xf[p].trans[k] + m->nodes[i].offset[k];
            ASSERT(xf[i].trans[k] > want - 1.0f && xf[i].trans[k] < want + 1.0f);
        }
    }
    /* A missing model is a NULL, not a crash. */
    ASSERT_NULL(Units_BakeObjectMesh("no_such_model_here", 0));
    Units_FreeBakedMesh(m);

    /* A feature with a sprite on this map decodes to a frame. */
    int found = 0;
    for (int i = 0; i < world->feature_count && !found; i++) {
        const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
        if (!fd || fd->object[0] || !fd->filename[0]) continue;
        const uint32_t *px = NULL;
        int w = 0, h = 0, ox = 0, oy = 0;
        int frames = Units_FeatureSpriteFrame(fd, world->features_rgba, 0,
                                              &px, &w, &h, &ox, &oy);
        if (frames <= 0) continue;
        ASSERT_NOT_NULL(px);
        ASSERT(w > 0 && h > 0);
        found = 1;
    }
    ASSERT_EQ_INT(1, found);
    shutdown_all(&platform);
}

/* Which nodes of a mesh moved between two poses. */
static int nodes_that_moved(const UnitMesh *m, const UnitNodeXform *a,
                            const UnitNodeXform *b) {
    int moved = 0;
    for (int i = 0; i < m->node_count; i++) {
        for (int k = 0; k < 9; k++) {
            if (a[i].rot[k] != b[i].rot[k]) { moved++; break; }
        }
    }
    return moved;
}

/* The walk cycle reaches the 3D pose: a unit ordered to march has piece
 * rotations that change from one moment to the next, composed over the
 * store's own bake of its model, which is what the 3D view draws. */
TEST(a_walking_units_pieces_move_in_the_3d_pose) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    const UnitDef *def = Units_GetDef(units[0].def_idx);
    ASSERT_NOT_NULL(def);
    UnitMesh *m = Units_BakeObjectMesh(def->objectname, units[0].team_color_idx);
    ASSERT_NOT_NULL(m);
    ASSERT_NOT_NULL(units[0].cob);

    /* At rest nothing moves between two moments. */
    static UnitNodeXform a[UNIT_MESH_MAX_NODES], b[UNIT_MESH_MAX_NODES];
    InGame_DebugRunSimTicks(30);
    Units_ComposeNodeXforms(m, units[0].cob->pieces, a, 1);
    InGame_DebugRunSimTicks(30);
    Units_ComposeNodeXforms(m, units[0].cob->pieces, b, 1);
    ASSERT_EQ_INT(0, nodes_that_moved(m, a, b));

    /* Marching, the legs and arms swing. */
    ASSERT_EQ_INT(1, Units_OrderMove(0, units[0].world_x + 600, units[0].world_y));
    InGame_DebugRunSimTicks(90);
    Units_ComposeNodeXforms(m, units[0].cob->pieces, a, 1);
    InGame_DebugRunSimTicks(7);
    Units_ComposeNodeXforms(m, units[0].cob->pieces, b, 1);
    ASSERT(nodes_that_moved(m, a, b) >= 2);
    Units_FreeBakedMesh(m);
    shutdown_all(&platform);
}

/* Reported from play: in the 3D view a lodestone's placement ghost
 * was always red. The ghost was judged at the classic camera's flat
 * reading of the pointer, a point the 3D camera is not looking at. */
/* The monarch fires at the ground; the frame after the shot leaves the
 * muzzle has to show it. */
TEST(a_projectile_in_flight_is_drawn_in_the_3d_view) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    world->cam_x = units[0].world_x - world->viewport_w / 2;
    world->cam_y = units[0].world_y - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(1, Units_OrderAttackGround(0, units[0].world_x + 300, units[0].world_y));
    int in_flight = 0;
    for (int i = 0; i < 600 && !in_flight; i++) {
        InGame_DebugRunSimTicks(1);
        int pn = 0;
        const Projectile *ps = Units_GetProjectiles(&pn);
        for (int k = 0; k < pn; k++) if (ps[k].alive) { in_flight = 1; break; }
    }
    ASSERT(in_flight);
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts c = View3D_DebugDrawCounts();
    printf("(units %d projectiles %d beams %d) ", c.units, c.projectiles, c.beams);
    ASSERT(c.projectiles + c.beams >= 1);

    /* Kirenna's Water Ball names no art and flies unseen, as in the
     * classic view (legacy:247017-247093). */
    Units_StopUnit(0);
    Units_DebugSetAggro(0, UNIT_AGGRO_PASSIVE);
    int live = 1;
    for (int i = 0; i < 600 && live; i++) {
        InGame_DebugRunSimTicks(1);
        int pn = 0;
        const Projectile *ps = Units_GetProjectiles(&pn);
        live = 0;
        for (int k = 0; k < pn; k++) live |= ps[k].alive;
    }
    ASSERT(!live);
    units = Units_GetActive(&n);
    int kir = Units_Spawn(Units_FindDefByName("VERMAGE"), 1, 0, units[0].world_x, units[0].world_y + 64);
    int foe = Units_Spawn(Units_FindDefByName("ARAARCH"), 2, 1, units[0].world_x + 250, units[0].world_y + 64);
    ASSERT(kir >= 0 && foe >= 0);
    Units_DebugSetAggro(kir, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(1, Units_DebugFireAt(kir, 0, foe));
    int ball = 0;
    for (int i = 0; i < 30 && !ball; i++) {
        InGame_DebugRunSimTicks(1);
        int pn = 0;
        const Projectile *ps = Units_GetProjectiles(&pn);
        for (int k = 0; k < pn; k++) ball |= ps[k].alive && ps[k].age_ticks >= 4;
    }
    ASSERT(ball);
    ASSERT(frame(&platform, &timer));
    c = View3D_DebugDrawCounts();
    printf("(water ball: projectiles %d) ", c.projectiles);
    ASSERT_EQ_INT(0, c.projectiles);
    shutdown_all(&platform);
}

/* Placing a building in the 3D view shows the building itself standing
 * at the site, not a picture pasted at the classic angle. The preview
 * is asked for once and drawn with the next frame. */
TEST(the_build_preview_stands_in_the_scene) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    world->cam_x = units[0].world_x - world->viewport_w / 2;
    world->cam_y = units[0].world_y - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    uint32_t *a = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    uint32_t *b = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    ASSERT(a && b);
    ASSERT(capture(&platform, a));

    int def_idx = Units_FindDefByName("ARALODE");
    ASSERT(def_idx >= 0);
    View3D_SetBuildGhost(def_idx, units[0].team_color_idx,
                         units[0].world_x + 96, units[0].world_y, 1, 0);
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts c = View3D_DebugDrawCounts();
    ASSERT_EQ_INT(1, c.ghosts);
    ASSERT(capture(&platform, b));
    int differ = differing_pixels(a, b);
    printf("(%d pixels of preview) ", differ);
    ASSERT(differ > 0);

    /* Asked once, drawn once: the next frame has no preview. */
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(0, View3D_DebugDrawCounts().ghosts);

    /* A turned preview runs its script for the facing it shows, in this
     * view and in the classic one, and a turn made after the first
     * frame is seen too. */
    int gate = Units_FindDefByName("ARANGATE");
    ASSERT(gate >= 0);
    for (int f = 1; f <= 3; f += 2) {
        View3D_SetBuildGhost(gate, units[0].team_color_idx,
                             units[0].world_x + 160, units[0].world_y, 1, f);
        ASSERT(frame(&platform, &timer));
        ASSERT_EQ_INT(f, Units_DebugGhostFacing());
    }
    Units_RenderBuildGhostFacing(&platform, world, gate, units[0].team_color_idx,
                                 units[0].world_x + 160, units[0].world_y, 140, 1, 2);
    ASSERT_EQ_INT(2, Units_DebugGhostFacing());
    Units_RenderBuildGhostFacing(&platform, world, gate, units[0].team_color_idx,
                                 units[0].world_x + 160, units[0].world_y, 140, 1, 0);
    ASSERT_EQ_INT(0, Units_DebugGhostFacing());

    /* And in the classic view the HUD hook is off again. */
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    free(a);
    free(b);
    shutdown_all(&platform);
}

/* Once a battle is running a frame reads no files. HUD_Init runs every
 * tick and used to open the cursor sheet, its palette and the message
 * table each time, three decompressions a frame, which a desktop hides
 * and a browser does not: the sound starves and repeats. */
TEST(a_running_battle_reads_no_files) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    /* Let the first frames load what they lazily load. */
    for (int i = 0; i < 30; i++) ASSERT(frame(&platform, &timer));
    uint64_t before = VFS_DebugReadCalls();
    for (int i = 0; i < 120; i++) ASSERT(frame(&platform, &timer));
    uint64_t reads = VFS_DebugReadCalls() - before;
    printf("(%u reads over 120 frames) ", (unsigned)reads);
    ASSERT(reads == 0);
    shutdown_all(&platform);
}

/* When the shot lands, the impact sprite plays where it hit. The
 * computer player's own build sparkles under fog come first and do
 * not count. */
TEST(an_impact_effect_is_drawn_in_the_3d_view) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    world->cam_x = units[0].world_x - world->viewport_w / 2;
    world->cam_y = units[0].world_y - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    /* A shooter whose weapon has an explosion class and a projectile;
     * the monarch's beam has neither. */
    int shooter_def = -1;
    int32_t range = 0;
    for (int i = 0; i < Units_GetDefCount() && shooter_def < 0; i++) {
        const UnitDef *d = Units_GetDef(i);
        if (!d || d->num_weapons <= 0) continue;
        const UnitWeapon *w = &d->weapons[0];
        if (!w->explosion_class[0] || !(w->model[0] || w->weapon_art[0])) continue;
        if (w->range < 200) continue;
        shooter_def = i;
        range = w->range;
    }
    ASSERT(shooter_def >= 0);
    int shooter = Units_Spawn(shooter_def, units[0].player_id, units[0].team_color_idx,
                              units[0].world_x + 96, units[0].world_y);
    ASSERT(shooter >= 0);
    printf("(%s) ", Units_GetDef(shooter_def)->weapons[0].name);
    ASSERT_EQ_INT(1, Units_OrderAttackGround(shooter, units[0].world_x + 96 + range / 2,
                                             units[0].world_y));
    int playing = 0;
    for (int i = 0; i < 900 && !playing; i++) {
        InGame_DebugRunSimTicks(1);
        int en = 0;
        const ProjectileEffect *es = Units_GetProjectileEffects(&en);
        for (int k = 0; k < en; k++) {
            if (es[k].alive && Units_EffectShows(world, &es[k])) { playing = 1; break; }
        }
    }
    ASSERT(playing);
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts c = View3D_DebugDrawCounts();
    printf("(effects %d) ", c.effects);
    ASSERT(c.effects >= 1);
    shutdown_all(&platform);
}

static int smoke_art_for(int owner, const char *file, const char *seq);

static int effects_owned_by(int owner) {
    int n = 0, count = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++) if (fx[i].alive && fx[i].owner == owner) count++;
    return count;
}

static int damage_flames_for(int owner) {
    int n = 0, count = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++) {
        const char *file = NULL;
        if (fx[i].owner == owner && Units_GetEffectInfo(i, &file, NULL, NULL) &&
            strcmp(file, "flames") == 0) count++;
    }
    return count;
}

TEST(damaged_building_flames_follow_health_and_draw_in_both_views) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    int def = Units_FindDefByName("ARAKEEP");
    ASSERT(def >= 0);
    int h = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                        units[0].world_x + 160, units[0].world_y);
    ASSERT(h >= 0);
    world->cam_x = units[h].world_x - world->viewport_w / 2;
    world->cam_y = units[h].world_y - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    InGame_DebugRunSimTicks(24);
    ASSERT_EQ_INT(0, damage_flames_for(h));

    Units_SetHealthPercent(h, 10);
    InGame_DebugRunSimTicks(24);
    ASSERT(damage_flames_for(h) > 0);
    Timer timer;
    Timer_Init(&timer);
    const int phase = classic_phase(world);
    for (int view = 0; view <= 1; view++) {
        ASSERT_EQ_INT(1, InGame_SetView3D(view));
        for (int i = 0; i < phase; i++) ASSERT(frame(&platform, &timer));
        uint32_t *burning = malloc(WIN_W * WIN_H * sizeof(uint32_t));
        uint32_t *without = malloc(WIN_W * WIN_H * sizeof(uint32_t));
        ASSERT_NOT_NULL(burning);
        ASSERT_NOT_NULL(without);
        ASSERT(capture(&platform, burning));
        for (int i = 0; i < phase; i++) ASSERT(frame(&platform, &timer));
        ASSERT(capture(&platform, without));
        ASSERT_EQ_INT(0, memcmp(burning, without, WIN_W * WIN_H * sizeof(uint32_t)));
        SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormatFrom(burning,
            WIN_W, WIN_H, 32, WIN_W * 4, SDL_PIXELFORMAT_RGBA32);
        ASSERT_NOT_NULL(shot);
        ASSERT_EQ_INT(0, SDL_SaveBMP(shot, view ? "damage-flames-3d.bmp" : "damage-flames-classic.bmp"));
        SDL_FreeSurface(shot);
        if (view) ASSERT(View3D_DebugDrawCounts().effects > 0);
        int ne = 0;
        ProjectileEffect *fx = (ProjectileEffect *)Units_GetProjectileEffects(&ne);
        uint8_t saved[512];
        ASSERT(ne <= (int)sizeof(saved));
        for (int i = 0; i < ne; i++) {
            saved[i] = fx[i].alive;
            const char *file = NULL;
            if (fx[i].owner == h && Units_GetEffectInfo(i, &file, NULL, NULL) &&
                strcmp(file, "flames") == 0) fx[i].alive = 0;
        }
        for (int i = 0; i < phase; i++) ASSERT(frame(&platform, &timer));
        ASSERT(capture(&platform, without));
        int different = 0;
        for (int i = 0; i < WIN_W * WIN_H; i++)
            if (burning[i] != without[i]) different++;
        printf("(view %d: %d flame pixels) ", view, different);
        ASSERT(different > 20);
        for (int i = 0; i < ne; i++) fx[i].alive = saved[i];
        free(burning);
        free(without);
    }
    Units_SetHealthPercent(h, 100);
    InGame_DebugRunSimTicks(150);
    ASSERT_EQ_INT(0, damage_flames_for(h));
    shutdown_all(&platform);
}

/* New emissions are still age zero after the script's tick. */
static int flame_births(int owner, int *intensity) {
    int n = 0, count = 0;
    uint8_t nodes[UNIT_MESH_MAX_NODES] = {0};
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    *intensity = 0;
    for (int i = 0; i < n; i++) {
        const char *file = NULL, *seq = NULL;
        if (fx[i].owner != owner || fx[i].age_ticks != 0 ||
            !Units_GetEffectInfo(i, &file, &seq, NULL) || strcmp(file, "flames")) continue;
        int size = strcmp(seq, "flame small") == 0 ? 1 :
                   strcmp(seq, "flame medium") == 0 ? 2 :
                   strcmp(seq, "flame large") == 0 ? 3 : 0;
        if (!size || fx[i].damage_node < 0 || fx[i].damage_node >= UNIT_MESH_MAX_NODES ||
            nodes[fx[i].damage_node]) return -1;
        nodes[fx[i].damage_node] = 1;
        *intensity += size;
        count++;
    }
    return count;
}

TEST(damaged_building_flames_follow_the_retail_script) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int n = 0;
    Unit *units = (Unit *)Units_GetActive(&n);
    ASSERT(n > 0);
    int h = Units_Spawn(Units_FindDefByName("ARAKEEP"), units[0].player_id,
                        units[0].team_color_idx, units[0].world_x + 160, units[0].world_y);
    ASSERT(h >= 0);
    const int quiet_health[] = {40, 30, 29};
    for (int step = 0; step < 3; step++) {
        for (int t = 0; t < 120; t++) {
            units[h].health = (units[h].max_health * quiet_health[step] + 99) / 100;
            Units_TickEngines();
            ASSERT_EQ_INT(0, damage_flames_for(h));
        }
    }
    /* At 28 percent the barracks assigns one small flame. At 10
     * percent it distributes 16 intensity levels across its 8 nodes. */
    const int health[] = {28, 10};
    const int intensity[] = {1, 16};
    for (int step = 0; step < 2; step++) {
        int previous = -1, batches = 0;
        for (int t = 0; t < 95; t++) {
            units[h].health = (units[h].max_health * health[step] + 99) / 100;
            Units_TickEngines();
            int sum = 0, births = flame_births(h, &sum);
            ASSERT(births >= 0);
            if (!births) continue;
            ASSERT_EQ_INT(intensity[step], sum);
            ASSERT(births <= 8);
            if (step == 0) ASSERT_EQ_INT(1, births);
            else ASSERT(births >= 6);
            if (previous >= 0) ASSERT_EQ_INT(28, t - previous);
            previous = t;
            batches++;
        }
        ASSERT(batches >= 3);
    }
    Units_SetHealthPercent(h, 100);
    for (int t = 0; t < 150; t++) Units_TickEngines();
    ASSERT_EQ_INT(0, damage_flames_for(h));

    /* Rebinding on save restoration installs the callback too and
     * does not rerun Create. The retail controller waits for building. */
    ASSERT(Units_LoadAttachScript(h) > 0);
    ASSERT_EQ_INT(0, Cob_AliveThreadCount(units[h].cob));
    units[h].under_construction = 1;
    Units_SetHealthPercent(h, 10);
    ASSERT(Cob_StartThreadByName(units[h].cob, "DamageFlameControl", NULL, 0) >= 0);
    for (int t = 0; t < 60; t++) Units_TickEngines();
    ASSERT_EQ_INT(0, damage_flames_for(h));
    units[h].under_construction = 0;
    for (int t = 0; t < 60; t++) Units_TickEngines();
    ASSERT(damage_flames_for(h) > 0);
    shutdown_all(&platform);
}

TEST(damaged_building_flames_are_bounded_visual_requests) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    int def = Units_FindDefByName("ARAAT");
    ASSERT(def >= 0);
    int h = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                        units[0].world_x + 160, units[0].world_y);
    ASSERT(h >= 0);
    CobEngine *cob = units[h].cob;
    ASSERT_NOT_NULL(cob);
    ASSERT(cob->host_emit_sfx != NULL);
    int node = -1;
    for (int i = 0; i < cob->script->num_pieces; i++) {
        if (tak_stricmp(cob->script->piece_names[i], "damage1") == 0)
            node = cob->piece_to_node[i];
    }
    ASSERT(node >= 0);
    /* A second keep of the player's, and one of the enemy's beside the
     * enemy's monarch. */
    int h2 = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                         units[0].world_x + 320, units[0].world_y);
    ASSERT(h2 >= 0);
    int far = -1;
    for (int i = 0; i < n && far < 0; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id != units[0].player_id)
            far = i;
    ASSERT(far >= 0);
    int h3 = Units_Spawn(def, units[far].player_id, units[far].team_color_idx,
                         units[far].world_x + 160, units[far].world_y);
    ASSERT(h3 >= 0);
    uint32_t hash = TAK_SimHash(), random = World_RandState();
    int before = effects_owned_by(h);
    cob->host_emit_sfx(cob->host_user, node, 0x103); /* bubbles: nothing */
    cob->host_emit_sfx(cob->host_user, -1, 0x104);
    cob->host_emit_sfx(cob->host_user, 65536, 0x104);
    ASSERT_EQ_INT(before, effects_owned_by(h));
    ASSERT_EQ_INT(0, damage_flames_for(h));
    ((Unit *)units)[h].under_construction = 1;
    cob->host_emit_sfx(cob->host_user, node, 0x104);
    ASSERT_EQ_INT(0, damage_flames_for(h));
    ((Unit *)units)[h].under_construction = 0;
    /* Forty flames a unit (legacy:215116), and another unit keeps its own. */
    for (int i = 0; i < 300; i++)
        cob->host_emit_sfx(cob->host_user, node, 0x104 + i % 3);
    ASSERT_EQ_INT(40, damage_flames_for(h));
    CobEngine *cob2 = units[h2].cob;
    ASSERT_NOT_NULL(cob2);
    for (int i = 0; i < 300; i++)
        cob2->host_emit_sfx(cob2->host_user, node, 0x104 + i % 3);
    ASSERT_EQ_INT(40, damage_flames_for(h2));
    ASSERT_EQ_INT(40, damage_flames_for(h));
    /* A unit the local player cannot see burns unseen: the enemy's keep
     * asks for nothing (legacy:223583). */
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(&units[h3]));
    CobEngine *cob3 = units[h3].cob;
    ASSERT_NOT_NULL(cob3);
    for (int t = 0x101; t <= 0x109; t++) cob3->host_emit_sfx(cob3->host_user, node, t);
    ASSERT_EQ_INT(0, effects_owned_by(h3));
    /* In sight, it asks for them like any other. */
    Fog_SetSeeAll(1);
    cob3->host_emit_sfx(cob3->host_user, node, 0x104);
    Fog_SetSeeAll(0);
    ASSERT_EQ_INT(1, damage_flames_for(h3));
    /* 0x107 plays purpledeath and 0x108 the pillar of light. */
    cob->host_emit_sfx(cob->host_user, node, 0x107);
    cob->host_emit_sfx(cob->host_user, node, 0x108);
    ASSERT(smoke_art_for(h, "deathmagic", "purpledeath"));
    ASSERT(smoke_art_for(h, "pillaroflight", "pillaroflight"));
    ASSERT_EQ_INT(0, Units_DebugBuildSparkles(h));
    ASSERT(hash == TAK_SimHash());
    ASSERT(random == World_RandState());
    ASSERT_EQ_INT(0, Units_DebugRemove(h2));
    ASSERT_EQ_INT(0, Units_DebugRemove(h3));
    ASSERT_EQ_INT(0, Units_DebugRemove(h));
    int replacement = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                                  units[0].world_x + 160, units[0].world_y);
    ASSERT_EQ_INT(h, replacement);
    Units_TickEngines();
    ASSERT_EQ_INT(0, damage_flames_for(h));
    shutdown_all(&platform);
}

static int smoke_effects_for(int owner) {
    int n = 0, count = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++) {
        const char *file = NULL;
        if (fx[i].owner == owner && Units_GetEffectInfo(i, &file, NULL, NULL) &&
            (strcmp(file, "smoke") == 0 || strcmp(file, "bigsmoke") == 0 ||
             strcmp(file, "steam") == 0)) count++;
    }
    return count;
}

static int smoke_art_for(int owner, const char *file, const char *seq) {
    int n = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++) {
        const char *f = NULL, *s = NULL;
        if (fx[i].owner == owner && Units_GetEffectInfo(i, &f, &s, NULL) &&
            tak_stricmp(f, file) == 0 && tak_stricmp(s, seq) == 0) return 1;
    }
    return 0;
}

TEST(damage_smoke_follows_the_retail_script) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int n = 0;
    Unit *units = (Unit *)Units_GetActive(&n);
    ASSERT(n > 0);
    int def = Units_FindDefByName("ARAKEEP");
    ASSERT(def >= 0);
    int h = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                        units[0].world_x + 160, units[0].world_y);
    ASSERT(h >= 0);
    ASSERT_NOT_NULL(units[h].cob);
    int has_smoke = Cob_FindScript(units[h].cob->script, "SmokeControl") >= 0;
    ASSERT(has_smoke);

    InGame_DebugRunSimTicks(24);
    ASSERT_EQ_INT(0, smoke_effects_for(h));

    /* At 66% the script must not emit. The maximum sleep from an
     * earlier iteration at full health is 100*50+200 = 5200ms, about
     * 312 ticks. Run well past a full wake cycle and sample every
     * tick so short-lived puffs cannot escape detection. */
    Units_SetHealthPercent(h, 66);
    int saw_smoke_66 = 0;
    for (int t = 0; t < 450; t++) {
        Units_TickEngines();
        if (smoke_effects_for(h) > 0) saw_smoke_66 = 1;
    }
    ASSERT_EQ_INT(0, saw_smoke_66);

    /* At 65% the script crosses the threshold. Again sample every
     * tick because a puff lives two seconds at most and the script
     * sleeps a long time between emissions. */
    Units_SetHealthPercent(h, 65);
    int saw_smoke_65 = 0;
    for (int t = 0; t < 450; t++) {
        Units_TickEngines();
        if (smoke_effects_for(h) > 0) saw_smoke_65 = 1;
    }
    ASSERT(saw_smoke_65);
    printf("(smoke at 65%%: observed) ");

    /* Repair stops new emissions. Wait for the last puff to expire
     * (under 200 ticks) plus a full script wake cycle so no new ones
     * arrive. */
    Units_SetHealthPercent(h, 100);
    for (int t = 0; t < 600; t++) Units_TickEngines();
    ASSERT_EQ_INT(0, smoke_effects_for(h));

    shutdown_all(&platform);
}

TEST(damage_smoke_is_bounded_and_leaves_sim_unchanged) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    int def = Units_FindDefByName("ARAAT");
    ASSERT(def >= 0);
    int h = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                        units[0].world_x + 160, units[0].world_y);
    ASSERT(h >= 0);
    CobEngine *cob = units[h].cob;
    ASSERT_NOT_NULL(cob);
    ASSERT(cob->host_emit_sfx != NULL);
    int node = -1;
    for (int i = 0; i < cob->script->num_pieces; i++) {
        if (tak_stricmp(cob->script->piece_names[i], "damage1") == 0)
            node = cob->piece_to_node[i];
    }
    ASSERT(node >= 0);

    uint32_t hash = TAK_SimHash(), random = World_RandState();

    /* Construction blocks smoke. */
    ((Unit *)units)[h].under_construction = 1;
    cob->host_emit_sfx(cob->host_user, node, 0x101);
    ASSERT_EQ_INT(0, smoke_effects_for(h));
    ((Unit *)units)[h].under_construction = 0;

    /* White smoke is bigsmoke and black is smoke01 (legacy:161419-161424). */
    cob->host_emit_sfx(cob->host_user, node, 0x101);
    ASSERT_EQ_INT(1, smoke_effects_for(h));
    ASSERT(smoke_art_for(h, "bigsmoke", "bigsmoke"));
    cob->host_emit_sfx(cob->host_user, node, 0x102);
    ASSERT_EQ_INT(2, smoke_effects_for(h));
    ASSERT(smoke_art_for(h, "smoke", "Smoke01"));

    /* Steam is the steam TAF, and a unit keeps ten puffs
     * (legacy:161416-161417, legacy:214686). */
    cob->host_emit_sfx(cob->host_user, node, 0x109);
    ASSERT(smoke_art_for(h, "steam", "steam"));
    for (int i = 3; i < 200; i++)
        cob->host_emit_sfx(cob->host_user, node, 0x101 + (i & 1));
    int smoke = smoke_effects_for(h);
    printf("(puffs kept: %d) ", smoke);
    ASSERT_EQ_INT(10, smoke);

    /* Sim hash and RNG unchanged. */
    ASSERT(hash == TAK_SimHash());
    ASSERT(random == World_RandState());

    /* Smoke enters neither the flame counter nor the ring sparkles. */
    ASSERT_EQ_INT(0, damage_flames_for(h));
    ASSERT_EQ_INT(0, Units_DebugBuildSparkles(h));

    /* One puff in an east wind holds its first picture 8 frames and each
     * after 4 to 7, drifts as it rises, and ends between the third and the
     * second last picture (legacy:201854-201869, legacy:201956-201962). */
    ASSERT_EQ_INT(0, Units_DebugRemove(h));
    Units_TickEngines();
    h = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                    units[0].world_x + 160, units[0].world_y);
    ASSERT(h >= 0);
    cob = units[h].cob;
    Features_DebugSetWind(world, 2000, 0x4000);
    cob->host_emit_sfx(cob->host_user, node, 0x101);
    int ne = 0, slot = -1;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&ne);
    for (int i = 0; i < ne; i++)
        if (fx[i].alive && fx[i].owner == h && fx[i].puff_owner_id) slot = i;
    ASSERT(slot >= 0);
    int32_t x0 = fx[slot].world_x, h0 = fx[slot].height;
    int pics = 0, end = fx[slot].pic_end, first = -1, last_change = 0, bad_hold = 0;
    int prev = 0, life = 0;
    int32_t x_end = x0, h_end = h0;
    for (int t = 1; t < 600; t++) {
        Units_TickEngines();
        fx = Units_GetProjectileEffects(&ne);
        if (slot >= ne || !fx[slot].alive) { life = t; break; }
        int pic = Units_EffectPicture(&fx[slot]);
        if (pic != prev) {
            if (first < 0) first = t;
            else if (t - last_change < 8 || t - last_change > 14) bad_hold++;
            last_change = t;
            prev = pic;
            pics++;
        }
        x_end = fx[slot].world_x;
        h_end = fx[slot].height;
    }
    printf("(puff: first picture %d ticks, %d pictures then gone at %d after "
           "%d ticks, drifts %d px, rises %d px) ", first, pics, end, life,
           x_end - x0, h_end - h0);
    ASSERT(first >= 15 && first <= 16);
    ASSERT_EQ_INT(0, bad_hold);
    ASSERT(end >= 2 && end <= 8);
    ASSERT_EQ_INT(end - 1, pics);
    ASSERT(life > 0);
    ASSERT(x_end - x0 > 0);
    ASSERT(h_end - h0 > 0);

    shutdown_all(&platform);
}

static int wakes_for(int owner) {
    int n = 0, count = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++)
        if (fx[i].alive && fx[i].owner == owner && fx[i].wake_owner_id) count++;
    return count;
}

/* The wake point just emitted for `owner`, -1 for none. */
static int wake_slot_newest(int owner) {
    int n = 0, slot = -1;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++)
        if (fx[i].alive && fx[i].owner == owner && fx[i].wake_owner_id &&
            fx[i].wake_stage == 0 && fx[i].wake_left == fx[i].wake_hold) slot = i;
    return slot;
}

/* Open water a wake can run 64 px across in any direction. */
static int find_open_water(const GameWorld *w, int32_t *ox, int32_t *oy) {
    for (int32_t y = 128; y < w->map_pixels_h - 128; y += 32)
        for (int32_t x = 128; x < w->map_pixels_w - 128; x += 32) {
            int ok = 1;
            for (int dy = -64; dy <= 64 && ok; dy += 16)
                for (int dx = -64; dx <= 64 && ok; dx += 16)
                    if (Terrain_SampleHeight(w, x + dx, y + dy) >= w->water_height) ok = 0;
            if (ok) { *ox = x; *oy = y; return 1; }
        }
    return 0;
}

static int piece_node(const Unit *u, const char *name) {
    for (int i = 0; u->cob && i < u->cob->script->num_pieces; i++)
        if (tak_stricmp(u->cob->script->piece_names[i], name) == 0)
            return u->cob->piece_to_node[i];
    return -1;
}

/* An archer wading leaves the original's wake from its wake piece: a
 * point that steps through six colours, 32 ticks each for type 2 and 16
 * for type 3, moving a quarter pixel a tick, 100 at most a unit and gone
 * over land (legacy:201685-201843, legacy:214947). It changes nothing
 * the simulation keeps: 120 ticks from one save end on the same hash
 * with wakes and without. */
TEST(a_wading_archer_leaves_the_originals_wake) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int32_t wx = 0, wy = 0;
    if (!find_open_water(world, &wx, &wy)) {
        shutdown_all(&platform);
        SKIP_MARK("no open water on the map");
        return;
    }
    int n = 0;
    Unit *units = (Unit *)Units_GetActive(&n);
    int def = Units_FindDefByName("ARAARCH");
    ASSERT(def >= 0);
    int h = Units_Spawn(def, units[0].player_id, units[0].team_color_idx, wx, wy);
    int land = Units_Spawn(def, units[0].player_id, units[0].team_color_idx,
                           units[0].world_x + 96, units[0].world_y);
    ASSERT(h >= 0 && land >= 0);
    Units_TickEngines();
    int node = piece_node(&units[h], "WakeR");
    ASSERT(node >= 0);
    CobEngine *cob = units[h].cob;

    uint32_t hash = TAK_SimHash(), random = World_RandState();
    cob->host_emit_sfx(cob->host_user, node, 2);
    int a = wake_slot_newest(h);
    cob->host_emit_sfx(cob->host_user, node, 3);
    int b = wake_slot_newest(h);
    ASSERT(a >= 0 && b >= 0 && a != b);
    ASSERT(hash == TAK_SimHash());
    ASSERT(random == World_RandState());
    int ne = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&ne);
    ASSERT_EQ_INT((int)0xff29dedeu, (int)fx[a].argb);
    int32_t ax = fx[a].world_x, ay = fx[a].world_y, ah = fx[a].height;
    int32_t a_x = ax, a_y = ay, a_h = ah;
    int a_life = -1, b_life = -1, a_changes = 0, b_changes = 0, bad = 0;
    uint32_t a_prev = fx[a].argb, b_prev = fx[b].argb;
    int a_last = 0, b_last = 0;
    for (int t = 1; t <= 260 && (a_life < 0 || b_life < 0); t++) {
        Units_TickEngines();
        fx = Units_GetProjectileEffects(&ne);
        if (a_life < 0) {
            if (a >= ne || !fx[a].alive || !fx[a].wake_owner_id) {
                a_life = t;
            } else {
                if (fx[a].argb != a_prev) {
                    if (t - a_last != 32) bad++;
                    a_last = t; a_prev = fx[a].argb; a_changes++;
                }
                a_x = fx[a].world_x; a_y = fx[a].world_y; a_h = fx[a].height;
            }
        }
        if (b_life < 0) {
            if (b >= ne || !fx[b].alive || !fx[b].wake_owner_id) {
                b_life = t;
            } else if (fx[b].argb != b_prev) {
                if (t - b_last != 16) bad++;
                b_last = t; b_prev = fx[b].argb; b_changes++;
            }
        }
    }
    float moved = sqrtf((float)((a_x - ax) * (a_x - ax) + (a_y - ay) * (a_y - ay) +
                                (a_h - ah) * (a_h - ah)));
    printf("(type 2: %d colours more, gone at %d, moved %.0f px; type 3: %d "
           "colours more, gone at %d) ", a_changes, a_life, moved, b_changes, b_life);
    ASSERT_EQ_INT(0, bad);
    ASSERT_EQ_INT(5, a_changes);
    ASSERT_EQ_INT(192, a_life);
    ASSERT_EQ_INT(5, b_changes);
    ASSERT_EQ_INT(96, b_life);
    ASSERT(moved >= 44.0f && moved <= 52.0f);

    /* A hundred a unit, and none over land. */
    for (int i = 0; i < 300; i++) cob->host_emit_sfx(cob->host_user, node, 2 + i % 4);
    ASSERT_EQ_INT(100, wakes_for(h));
    CobEngine *lc = units[land].cob;
    lc->host_emit_sfx(lc->host_user, node, 2);
    ASSERT_EQ_INT(1, wakes_for(land));
    Units_TickEngines();
    ASSERT_EQ_INT(0, wakes_for(land));

    /* The 3D view draws them. */
    world->cam_x = wx - world->viewport_w / 2;
    world->cam_y = wy - world->viewport_h / 2;
    Timer timer;
    Timer_Init(&timer);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));
    printf("(3D view: %d wake points) ", View3D_DebugDrawCounts().wakes);
    ASSERT(View3D_DebugDrawCounts().wakes > 50);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    ASSERT(frame(&platform, &timer));

    /* From one save, 120 ticks with wakes and 120 without end alike. */
    char err[256] = { 0 };
    const char *path = "v3d_wakes.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t ends[2] = { 0, 0 };
    for (int run = 0; run < 2; run++) {
        TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
        ASSERT_NOT_NULL(sg);
        int applied = Save_Apply(sg, err, sizeof err);
        Save_ReadClose(sg);
        if (applied != 0) printf("(%s) ", err);
        ASSERT_EQ_INT(0, applied);
        units = (Unit *)Units_GetActive(&n);
        cob = units[h].cob;
        ASSERT_NOT_NULL(cob);
        int most = 0;
        for (int t = 0; t < 120; t++) {
            if (run == 0 && t % 4 == 0)
                for (int k = 2; k <= 5; k++) cob->host_emit_sfx(cob->host_user, node, k);
            Units_TickEngines();
            if (wakes_for(h) > most) most = wakes_for(h);
        }
        if (run == 0) ASSERT(most > 0);
        else ASSERT_EQ_INT(0, most);
        ends[run] = TAK_SimHash();
    }
    remove(path);
    printf("(after 120 ticks: %08x with wakes, %08x without) ",
           (unsigned)ends[0], (unsigned)ends[1]);
    ASSERT(ends[0] == ends[1]);
    shutdown_all(&platform);
}

/* The first def whose weapon in some slot passes `want`; -1 if none. */
static int find_weapon(int (*want)(const UnitWeapon *), int *out_slot) {
    for (int i = 0; i < Units_GetDefCount(); i++) {
        const UnitDef *d = Units_GetDef(i);
        if (!d) continue;
        for (int k = 0; k < d->num_weapons && k < 3; k++) {
            if (want(&d->weapons[k])) { *out_slot = k; return i; }
        }
    }
    return -1;
}
/* A flame of each subtype, which names the sheet it draws. */
static int is_fire(const UnitWeapon *w) {
    return w->los_kind == 2 && tak_stricmp(w->subtype, "fire") == 0;
}
static int is_diesel(const UnitWeapon *w) {
    return w->los_kind == 2 && tak_stricmp(w->subtype, "dieselflame") == 0;
}
static int is_bluefire(const UnitWeapon *w) {
    return w->los_kind == 2 && tak_stricmp(w->subtype, "bluefire") == 0;
}
/* A ring spell whose own shot goes unseen, one that names no shotart. */
static int is_rings(const UnitWeapon *w) {
    return w->remote_kind == 1 && w->art_kind != UNIT_WEAPON_ART_SPRITE;
}
static int is_rain(const UnitWeapon *w)  { return w->remote_kind == 2; }

/* Spawns a def beside the monarch for the local player. */
static int spawn_beside_monarch(int def, int32_t *out_x, int32_t *out_y) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    if (n <= 0) return -1;
    *out_x = units[0].world_x + 96;
    *out_y = units[0].world_y;
    return Units_Spawn(def, units[0].player_id, units[0].team_color_idx, *out_x, *out_y);
}

static int count_effects(int sprite, int *out_delayed) {
    int en = 0, c = 0;
    const ProjectileEffect *es = Units_GetProjectileEffects(&en);
    if (out_delayed) *out_delayed = 0;
    for (int i = 0; i < en; i++) {
        if (!es[i].alive || es[i].sprite_idx != sprite) continue;
        c++;
        if (out_delayed && es[i].delay_ticks) (*out_delayed)++;
    }
    return c;
}

/* A flame weapon sheds a particle a tick along its line and draws no ray.
 * Its subtype names the sheet: the Fire Wagon's dieselflame is its own. */
TEST(a_flame_weapon_streams_particles_instead_of_a_ray) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int (*const kinds[3])(const UnitWeapon *) = {is_fire, is_diesel, is_bluefire};
    const char *const sheets[3] = {"flame", "dieselflame", "bluefire"};
    for (int k = 0; k < 3; k++) {
        int slot = 0;
        int def = find_weapon(kinds[k], &slot);
        ASSERT(def >= 0);
        int32_t x = 0, y = 0;
        int h = spawn_beside_monarch(def, &x, &y);
        ASSERT(h >= 0);
        printf("(%s) ", Units_GetDef(def)->weapons[slot].name);
        ASSERT_EQ_INT(1, Units_DebugFireGround(h, slot, x + 150, y));
        InGame_DebugRunSimTicks(12);
        int pn = 0, flame_beams = 0;
        const Projectile *ps = Units_GetProjectiles(&pn);
        for (int i = 0; i < pn; i++) {
            if (ps[i].alive && ps[i].is_beam && ps[i].visual_kind == UNIT_PROJECTILE_VIS_FLAME) flame_beams++;
        }
        ASSERT(flame_beams >= 1);
        int sprite = Units_FindSpriteArt(sheets[k]);
        ASSERT(sprite >= 0);
        ASSERT(count_effects(sprite, NULL) >= 6);
    }
    shutdown_all(&platform);
}

/* A ring spell lays ringcount rings of spritecount radiusart sprites
 * that travel outward where its shot lands, and its own shot goes unseen. */
TEST(a_ring_spell_lays_its_rings_from_the_data) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int slot = 0;
    int def = find_weapon(is_rings, &slot);
    ASSERT(def >= 0);
    const UnitWeapon *w = &Units_GetDef(def)->weapons[slot];
    int32_t x = 0, y = 0;
    int h = spawn_beside_monarch(def, &x, &y);
    ASSERT(h >= 0);
    printf("(%s) ", w->name);
    int32_t cx = x + 60, cy = y;
    ASSERT_EQ_INT(1, Units_DebugFireGround(h, slot, cx, cy));
    int pn = 0, hidden = 0;
    const Projectile *ps = Units_GetProjectiles(&pn);
    for (int i = 0; i < pn; i++) if (ps[i].alive && ps[i].hidden) hidden++;
    ASSERT_EQ_INT(1, hidden);
    int shot = -1;
    for (int i = 0; i < pn; i++)
        if (ps[i].alive && ps[i].dest_x == cx && ps[i].dest_y == cy) shot = i;
    ASSERT(shot >= 0);
    for (int t = 0; t < 600 && Units_GetProjectiles(&pn)[shot].alive; t++)
        InGame_DebugRunSimTicks(1);
    InGame_DebugRunSimTicks((w->ring_count - 1) * w->ring_delay_ticks + 2);
    int total = 0;
    for (int k = 0; k < w->ring_count && k < 3; k++) {
        ASSERT(w->radius_sprite[k] >= 0);
        ASSERT_EQ_INT(w->radius_sprite[k], Units_FindSpriteArt(w->radius_art[k]));
    }
    int en = 0, outward = 0;
    const ProjectileEffect *es = Units_GetProjectileEffects(&en);
    for (int i = 0; i < en; i++) {
        const ProjectileEffect *e = &es[i];
        if (!e->alive) continue;
        int ring = 0;
        for (int k = 0; k < 3; k++) if (w->radius_sprite[k] >= 0 && e->sprite_idx == w->radius_sprite[k]) ring = 1;
        if (!ring) continue;
        total++;
        long long away = (long long)(e->world_x - cx) * e->vx_fp + (long long)(e->world_y - cy) * e->vy_fp;
        if (!e->delay_ticks && (e->vx_fp || e->vy_fp) && away >= 0) outward++;
    }
    printf("(%d rings of %d, %d moving outward) ", w->ring_count, w->sprite_count, outward);
    ASSERT_EQ_INT(w->ring_count * w->sprite_count, total);
    ASSERT(outward >= w->sprite_count);
    shutdown_all(&platform);
}

/* The Acolyte's Earthquake, the one that names a shotart. */
static int is_drawn_quake(const UnitWeapon *w) {
    return Quake_Period(w) > 0 && w->art_kind == UNIT_WEAPON_ART_SPRITE;
}

/* An earthquake's landing harms nothing. It goes off every shakeduration
 * while builduptime and decaytime last, heard and harming each time, and
 * goes on the same from a save, in flight or partway through. */
TEST(an_earthquake_goes_off_every_shake_while_it_lasts) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int slot = 0;
    int def = find_weapon(is_drawn_quake, &slot);
    ASSERT(def >= 0);
    const UnitWeapon *w = &Units_GetDef(def)->weapons[slot];
    int32_t x = 0, y = 0;
    int h = spawn_beside_monarch(def, &x, &y);
    ASSERT(h >= 0);
    printf("(%s) ", w->name);
    /* The caster's own kind stands where it lands, filled up so that it
     * outlasts every blast. */
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int victim = Units_Spawn(def, units[0].player_id, units[0].team_color_idx, x + 120, y);
    ASSERT(victim >= 0);
    Unit *v = (Unit *)&Units_GetActive(&n)[victim];
    v->health = 1000000;
    const int32_t cx = v->world_x, cy = v->world_y;
    GameSound_DebugRecord(1);
    GameSound_DebugClear();
    ASSERT_EQ_INT(1, Units_DebugFireGround(h, slot, cx, cy));
    int pn = 0, shot = -1;
    const Projectile *ps = Units_GetProjectiles(&pn);
    for (int i = 0; i < pn; i++)
        if (ps[i].alive && ps[i].dest_x == cx && ps[i].dest_y == cy) shot = i;
    ASSERT(shot >= 0);
    ASSERT_EQ_INT(0, ps[shot].hidden);
    char err[256] = { 0 };
    size_t snap_len[2] = { 0, 0 };
    uint8_t *snap[2] = { Save_WriteMemory(&snap_len[0], err, sizeof err), NULL };
    int before[2] = { 0, 0 };
    ASSERT_NOT_NULL(snap[0]);
    for (int t = 0; t < 600 && Units_GetProjectiles(&pn)[shot].alive; t++)
        InGame_DebugRunSimTicks(1);
    ASSERT_EQ_INT(1000000, v->health);
    int en = 0, east = 0;
    const ProjectileEffect *es = Units_GetProjectileEffects(&en);
    for (int i = 0; i < en; i++)
        if (es[i].alive && es[i].sprite_idx == w->radius_sprite[0] &&
            es[i].vy_fp == 0 && es[i].vx_fp > 0 && es[i].delay_ticks == 0)
            east = (int)((long long)es[i].vx_fp * es[i].life_ticks / 65536);
    ASSERT(east >= (w->area_of_effect >> 1) - 1 && east <= (w->area_of_effect >> 1));
    const int every = Quake_Period(w);
    const int lasts = w->buildup_ticks + w->decay_ticks;
    const int want = (lasts - 1) / every;
    /* The Acolyte's: 1 s apart over 3 s and 3 s. */
    ASSERT_EQ_INT(5, want);
    int hurts = 0, apart = 0, last = -1, calm = 0, was_on = 1;
    int32_t hp = v->health;
    for (int t = 1; t <= lasts + 2; t++) {
        InGame_DebugRunSimTicks(1);
        /* A shake runs out on the tick before the next blast piles onto it,
         * so two ticks running without one is calm. */
        const int on = ViewShake_Active();
        if (t > every && t < want * every && !on && !was_on) calm++;
        was_on = on;
        if (t == every + every / 2) {
            snap[1] = Save_WriteMemory(&snap_len[1], err, sizeof err);
            before[1] = hurts;
        }
        const int hurt = v->health < hp;
        hp = v->health;
        if (!hurt) continue;
        hurts++;
        if (last < 0 ? t == every : t - last == every) apart++;
        last = t;
    }
    GameSound_DebugRecord(0);
    int heard = GameSound_DebugCountPrefix(w->hit_sound);
    printf("(%d blasts %d ticks apart, %d heard) ", hurts, every, heard);
    ASSERT(want >= 1);
    ASSERT_EQ_INT(want, hurts);
    ASSERT_EQ_INT(want, apart);
    if (w->hit_sound[0]) ASSERT_EQ_INT(want, heard);
    ASSERT_EQ_INT(0, calm);
    ASSERT_EQ_INT(0, ViewShake_Active());
    const uint32_t end_tick = Units_SimTick(), end_hash = TAK_SimHash();
    for (int k = 0; k < 2; k++) {
        ASSERT_NOT_NULL(snap[k]);
        TAK_SaveGame *sg = Save_ReadMemory(snap[k], snap_len[k], err, sizeof err);
        ASSERT_NOT_NULL(sg);
        ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
        Save_ReadClose(sg);
        tak_free(snap[k]);
        int again = 0;
        hp = Units_GetActive(&n)[victim].health;
        while (Units_SimTick() < end_tick) {
            InGame_DebugRunSimTicks(1);
            again += Units_GetActive(&n)[victim].health < hp;
            hp = Units_GetActive(&n)[victim].health;
        }
        printf("(from save %d: %d blasts) ", k, again);
        ASSERT_EQ_INT(want - before[k], again);
        ASSERT_EQ_INT((int)end_hash, (int)TAK_SimHash());
    }
    shutdown_all(&platform);
}

/* A storm queues a drop every 30/particlespersecond of the original's
 * ticks through its duration, each to burst with its explosionclass, and
 * a hidden shot for each blast, all at the aim point. */
TEST(a_storm_rains_its_drops_from_the_data) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int slot = 0;
    int def = find_weapon(is_rain, &slot);
    ASSERT(def >= 0);
    const UnitWeapon *w = &Units_GetDef(def)->weapons[slot];
    int32_t x = 0, y = 0;
    int h = spawn_beside_monarch(def, &x, &y);
    ASSERT(h >= 0);
    printf("(%s) ", w->name);
    ASSERT_EQ_INT(1, Units_DebugFireGround(h, slot, x + 200, y));
    InGame_DebugRunSimTicks(1);
    ASSERT(w->rain_sprite >= 0);
    ASSERT_EQ_INT(w->rain_sprite, Units_FindSpriteArt(w->weapon_art));
    int delayed = 0;
    int drops = count_effects(w->rain_sprite, &delayed);
    printf("(%d drops, %d still to fall) ", drops, delayed);
    int beat = w->rain_per_second > 0 && w->rain_per_second <= 30 ? 30 / w->rain_per_second : 1;
    ASSERT_EQ_INT((w->rain_ticks / 2) / beat + 1, drops);
    int pn = 0, shots = 0;
    const Projectile *ps = Units_GetProjectiles(&pn);
    for (int i = 0; i < pn; i++)
        shots += ps[i].alive && ps[i].hidden && ps[i].dest_x == x + 200 && ps[i].dest_y == y;
    ASSERT_EQ_INT(drops, shots);
    int en = 0, bursting = 0;
    const ProjectileEffect *es = Units_GetProjectileEffects(&en);
    for (int i = 0; i < en; i++) {
        if (es[i].alive && es[i].sprite_idx == w->rain_sprite && es[i].land_explosion == w->explosion_idx) bursting++;
    }
    ASSERT_EQ_INT(drops, bursting);
    shutdown_all(&platform);
}

TEST(the_build_ghost_in_3d_is_judged_where_the_pointer_lands) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(frame(&platform, &timer));

    /* Something the local monarch can build. */
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int builder = -1;
    for (int i = 0; i < n && builder < 0; i++) {
        const UnitDef *d = Units_GetDef(units[i].def_idx);
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1 &&
            d && (d->cap_flags & UNIT_CAP_BUILDER)) builder = i;
    }
    ASSERT(builder >= 0);
    int buildables[32];
    int bn = Units_GetBuildables((int)units[builder].def_idx, buildables, 32);
    ASSERT(bn > 0);
    Units_SelectSingle(builder);
    HUD_SetCommandMode(HUD_CMD_PLACE_BUILD);
    HUD_BeginBuildPlacement(buildables[0]);

    /* The pointer at the play area's middle, and the ground the 3D
     * view says is under it. */
    SDL_Rect play = { 0, 0, WIN_W, WIN_H };
    (void)HUD_GetViewportRect(&platform, &play);
    int mx = play.x + play.w / 2, my = play.y + play.h / 2;
    int32_t flat_x = 0, flat_y = 0;
    ASSERT_EQ_INT(1, View_3D()->pointer_to_world(world, &platform, mx, my,
                                                 &flat_x, &flat_y));
    int32_t want_x = flat_x, want_y = flat_y;
    Units_GroundUnderPoint(flat_x, flat_y, &want_x, &want_y);

    HUD_DrawCommandCursor(&platform, mx, my, flat_x, flat_y);
    int32_t got_x = 0, got_y = 0;
    int verdict = HUD_DebugGhost(&got_x, &got_y);
    printf("[ghost judged at %d,%d wanted %d,%d verdict %d] ",
           got_x, got_y, want_x, want_y, verdict);
    HUD_ClearCommandMode();
    shutdown_all(&platform);
    ASSERT(verdict >= 0);
    ASSERT_EQ_INT(want_x, got_x);
    ASSERT_EQ_INT(want_y, got_y);
}

/* ── an artist's model ────────────────────────────────────────────── */

#ifdef _WIN32
#  include <direct.h>
#  define probe_mkdir(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  define probe_mkdir(p) mkdir(p, 0755)
#endif

/* Copies one file. Returns 0 on success. */
static int copy_file(const char *from, const char *to) {
    FILE *a = fopen(from, "rb");
    if (!a) return -1;
    FILE *b = fopen(to, "wb");
    if (!b) { fclose(a); return -1; }
    char buf[8192];
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1, sizeof(buf), a)) > 0) {
        if (fwrite(buf, 1, n, b) != n) { ok = 0; break; }
    }
    fclose(a);
    fclose(b);
    return ok ? 0 : -1;
}

/* One triangle in a .glb, written where a data dir of ours will find
 * it. Returns 0 on success. */
static int write_probe_glb_named(const char *path, const char *node_name) {
    char json[1024];
    snprintf(json, sizeof(json),
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"mesh\":0,\"name\":\"%s\"}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],"
        "\"buffers\":[{\"byteLength\":42}]}", node_name);
    static const float pos[9] = { 0,0,0, 32,0,0, 0,48,0 };
    static const uint16_t idx[3] = { 0, 1, 2 };
    uint8_t bin[48];
    memcpy(bin, pos, 36);
    memcpy(bin + 36, idx, 6);
    memset(bin + 42, 0, 6);

    const uint32_t jlen = (uint32_t)((strlen(json) + 3u) & ~3u);
    const uint32_t blen = 48;
    const uint32_t total = 12 + 8 + jlen + 8 + blen;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint32_t head[3] = { 0x46546C67u, 2u, total };
    uint32_t jh[2] = { jlen, 0x4E4F534Au };
    uint32_t bh[2] = { blen, 0x004E4942u };
    char padded[1024];
    memset(padded, ' ', sizeof(padded));
    memcpy(padded, json, strlen(json));
    int ok = fwrite(head, 4, 3, f) == 3 &&
             fwrite(jh, 4, 2, f) == 2 &&
             fwrite(padded, 1, jlen, f) == jlen &&
             fwrite(bh, 4, 2, f) == 2 &&
             fwrite(bin, 1, blen, f) == blen;
    fclose(f);
    return ok ? 0 : -1;
}

static int write_probe_glb(const char *path) {
    return write_probe_glb_named(path, "spire");
}

/* The lodestone's script hides and shows aralode and aralode_off to
 * blink its light. An artist's piece of either name takes that state;
 * one with a name of its own stands still. */
TEST(an_artists_piece_follows_the_script_by_name) {
    probe_mkdir("gltf_probe");
    probe_mkdir("gltf_probe/models3d");
    if (write_probe_glb_named("gltf_probe/models3d/aralode.glb", "ARALODE_OFF") != 0) {
        SKIP("cannot write beside the binary");
    }
    if (VFS_IsInitialized()) VFS_Shutdown();
    if (VFS_Init(TAK_GAME_DIR, "gltf_probe") != 0) {
        remove("gltf_probe/models3d/aralode.glb");
        SKIP("no game dir");
    }
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) {
        VFS_Shutdown();
        remove("gltf_probe/models3d/aralode.glb");
        return;
    }
    if (GL3D_Init(platform.window, platform.renderer) != 0) {
        SKIP_MARK("no GL context");
        teardown_platform(&platform);
        VFS_Shutdown();
        remove("gltf_probe/models3d/aralode.glb");
        return;
    }
    UnitMesh *shipped = Units_BakeObjectMesh("aralode", 0);
    ASSERT_NOT_NULL(shipped);
    int off_idx = -1;
    for (int i = 0; i < shipped->node_count; i++)
        if (SDL_strcasecmp(shipped->nodes[i].name, "aralode_off") == 0) off_idx = i;
    int shipped_nodes = shipped->node_count;
    Units_FreeBakedMesh(shipped);
    ASSERT(off_idx >= 0);

    const GpuModel *m = ModelStore_Get("ARALODE", 0);
    ASSERT_NOT_NULL(m);
    ASSERT_EQ_INT(1, (int)m->from_gltf);
    ASSERT_EQ_INT(shipped_nodes, m->piece_src_count);
    ASSERT_EQ_INT(off_idx, (int)m->piece_src[0]);
    printf("(aralode_off is shipped piece %d of %d) ", off_idx, shipped_nodes);
    ModelStore_Clear();
    GL3D_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
    remove("gltf_probe/models3d/aralode.glb");
}

TEST(the_3d_view_takes_an_artists_model_over_the_shipped_one) {
    /* A data dir of the test's own, beside the binary. */
    probe_mkdir("gltf_probe");
    probe_mkdir("gltf_probe/models3d");
    if (write_probe_glb("gltf_probe/models3d/aralode.glb") != 0) {
        SKIP("cannot write beside the binary");
    }
    if (VFS_IsInitialized()) VFS_Shutdown();
    if (VFS_Init(TAK_GAME_DIR, "gltf_probe") != 0) {
        remove("gltf_probe/models3d/aralode.glb");
        SKIP("no game dir");
    }
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) {
        VFS_Shutdown();
        remove("gltf_probe/models3d/aralode.glb");
        return;
    }
    if (GL3D_Init(platform.window, platform.renderer) != 0) {
        SKIP_MARK("no GL context");
        teardown_platform(&platform);
        VFS_Shutdown();
        remove("gltf_probe/models3d/aralode.glb");
        return;
    }

    /* The lodestone has a shipped model, and this one wins. */
    const GpuModel *m = ModelStore_Get("ARALODE", 0);
    ASSERT_NOT_NULL(m);
    ASSERT_EQ_INT(1, (int)m->from_gltf);
    ASSERT_EQ_INT(1, m->mesh->node_count);
    ASSERT(strcmp(m->mesh->nodes[0].name, "spire") == 0);
    ASSERT_EQ_INT(3, m->mesh->vert_count);
    /* A piece the script does not know stands still. */
    ASSERT_EQ_INT(-1, (int)m->piece_src[0]);
    ASSERT(m->piece_src_count > 0);
    ASSERT(m->height_px > 0.0f);
    printf("(%d pieces, %d verts, %.0f px tall) ",
           m->mesh->node_count, m->mesh->vert_count, m->height_px);

    /* Asked twice, built once. */
    ASSERT(ModelStore_Get("ARALODE", 0) == m);

    /* A name with neither an artist's model nor a shipped one is
     * nothing, rather than a crash or a stand in. */
    ASSERT(ModelStore_Get("no_such_object_at_all", 0) == NULL);

    /* A name that would leave the folder never reaches the disk. */
    ASSERT(ModelStore_Get("../../aralode", 0) == NULL);

    ModelStore_Clear();
    ModelStore_Clear();
    GL3D_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
    remove("gltf_probe/models3d/aralode.glb");
}

/* The standing stones around a mana site are sprites, with no object
 * name to find a model by. An artist's model named after the sprite's
 * sequence stands where the picture would have lain. The world here
 * is loaded from the archives alone, with a data folder of the test's
 * own holding the model. */
/* A tree that burns stands in the 3D view as its burn picture with its
 * flames behind and before it, and a feature that dies shows its death,
 * where the view drew their idle pictures (legacy:211228-211240). */
TEST(the_3d_view_draws_scenery_dying_and_burning) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);

    /* The sprite feature nearest the first unit that burns, and the one
     * nearest that which dies, with the whole map in sight. */
    Fog_SetSeeAll(1);
    int n_units = 0;
    const Unit *units = Units_GetActive(&n_units);
    ASSERT(n_units > 0);
    int pick[2] = { -1, -1 };
    int32_t px[2] = { 0, 0 }, py[2] = { 0, 0 };
    for (int k = 0; k < 2; k++) {
        int32_t ox = k ? px[0] : units[0].world_x;
        int32_t oy = k ? py[0] : units[0].world_y;
        long long best = -1;
        for (int i = 0; i < world->feature_count; i++) {
            const struct MapFeature *mf = &world->features[i];
            const FeatureDef *fd = Features_GetByIndex(mf->global_idx);
            if (i == pick[0] || !fd || fd->object[0]) continue;
            if (k == 0 ? (!fd->flamable || !fd->seqname_burn[0]) : !fd->seqname_die[0])
                continue;
            int fp_x = 1, fp_z = 1;
            Features_InstanceFootprint(world, i, &fp_x, &fp_z);
            int32_t cx = mf->tile_x * 16 + fp_x * 8, cy = mf->tile_z * 16 + fp_z * 8;
            if (!Features_InstanceShown(world, i)) continue;
            long long dx = cx - ox, dy = cy - oy;
            long long d = dx * dx + dy * dy;
            if (best < 0 || d < best) { best = d; pick[k] = i; px[k] = cx; py[k] = cy; }
        }
        if (pick[k] < 0) break;
    }
    if (pick[1] < 0) {
        SKIP_MARK("no tree to burn and another to fell on the map");
        Fog_SetSeeAll(0);
        shutdown_all(&platform);
        return;
    }
    world->cam_x = px[0] - world->viewport_w / 2;
    world->cam_y = py[0] - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    if (InGame_SetView3D(1) != 1) {
        SKIP_MARK("no GL context");
        Fog_SetSeeAll(0);
        shutdown_all(&platform);
        return;
    }
    uint32_t *a = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    uint32_t *b = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    ASSERT(a && b);
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts idle = View3D_DebugDrawCounts();
    ASSERT(capture(&platform, a));

    Features_DebugHit(world, pick[0], 50, 1);
    Features_DebugHit(world, pick[1], 100000, 0);
    for (int f = 0; f < 4; f++) Features_TickFrame(world);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, world->features[pick[0]].fx);
    ASSERT_EQ_INT(FEATURE_FX_DYING, world->features[pick[1]].fx);
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts lit = View3D_DebugDrawCounts();
    ASSERT(capture(&platform, b));
    int changed = 0;
    for (int i = 0; i < WIN_W * WIN_H; i++) changed += a[i] != b[i];
    printf("(idle %d at work, lit %d at work with %d flames, %d pixels changed) ",
           idle.features_at_work, lit.features_at_work, lit.flames, changed);
    free(a);
    free(b);
    Fog_SetSeeAll(0);
    shutdown_all(&platform);
    ASSERT_EQ_INT(0, idle.features_at_work);
    ASSERT_EQ_INT(2, lit.features_at_work);
    ASSERT(lit.flames >= 1);
    ASSERT(changed > 200);
}

TEST(the_3d_view_stands_an_artists_model_where_a_sprite_feature_lies) {
    probe_mkdir("feat_probe");
    probe_mkdir("feat_probe/models3d");
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot_with_data(&platform, &world, "feat_probe");
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);

    /* The sprite feature nearest the player's first unit that is out
     * from under the fog, since a fogged feature is not drawn at all. */
    int n_units = 0;
    const Unit *units = Units_GetActive(&n_units);
    ASSERT(n_units > 0);
    const FeatureDef *fd = NULL;
    int32_t wx = 0, wy = 0;
    long long best = -1;
    for (int i = 0; i < world->feature_count; i++) {
        const struct MapFeature *mf = &world->features[i];
        const FeatureDef *cand = Features_GetByIndex(mf->global_idx);
        if (!cand || cand->object[0] || !cand->seqname[0]) continue;
        int fp_x = cand->footprint_x > 0 ? cand->footprint_x : 1;
        int fp_z = cand->footprint_z > 0 ? cand->footprint_z : 1;
        int32_t cx = mf->tile_x * 16 + fp_x * 8;
        int32_t cy = mf->tile_z * 16 + fp_z * 8;
        if (!Features_InstanceShown(world, i)) continue;
        long long dx = cx - units[0].world_x, dy = cy - units[0].world_y;
        long long d = dx * dx + dy * dy;
        if (best < 0 || d < best) { best = d; fd = cand; wx = cx; wy = cy; }
    }
    if (!fd) {
        SKIP_MARK("no sprite feature on the map");
        shutdown_all(&platform);
        return;
    }
    char path[128];
    size_t n = 0;
    strcpy(path, "feat_probe/models3d/");
    n = strlen(path);
    for (const char *p = fd->seqname; *p && n + 5 < sizeof(path); p++)
        path[n++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p - 'A' + 'a') : *p;
    path[n] = '\0';
    strcat(path, ".glb");

    world->cam_x = wx - world->viewport_w / 2;
    world->cam_y = wy - world->viewport_h / 2;
    if (world->cam_x < 0) world->cam_x = 0;
    if (world->cam_y < 0) world->cam_y = 0;
    if (InGame_SetView3D(1) != 1) {
        SKIP_MARK("no GL context");
        shutdown_all(&platform);
        return;
    }

    /* As a sprite, then as a model, from the same camera. */
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts as_sprite = View3D_DebugDrawCounts();
    uint32_t *a = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    uint32_t *b = (uint32_t *)malloc((size_t)WIN_W * WIN_H * 4);
    ASSERT(a && b);
    ASSERT(capture(&platform, a));

    ASSERT_EQ_INT(0, write_probe_glb(path));
    ModelStore_Clear();
    ASSERT(frame(&platform, &timer));
    View3DDrawCounts as_model = View3D_DebugDrawCounts();
    ASSERT(capture(&platform, b));

    /* The frame built it, not this test: asking now adds nothing. */
    int built = ModelStore_Count();
    const GpuModel *m = ModelStore_GetArtists(fd->seqname);
    ASSERT_NOT_NULL(m);
    ASSERT_EQ_INT(1, (int)m->from_gltf);
    ASSERT_EQ_INT(built, ModelStore_Count());
    /* Still drawn as a feature. The count may differ from the sprite
     * pass, since a model's cull sphere is not a picture's. */
    ASSERT(as_sprite.features >= 1);
    ASSERT(as_model.features >= 1);
    int differ = differing_pixels(a, b);
    printf("(%s as %s, %d pixels changed) ", fd->name, path, differ);
    ASSERT(differ > 0);

    /* A miss is remembered, so a name with no model is asked once. */
    ASSERT(ModelStore_GetArtists("NoSuchStone99") == NULL);
    ASSERT_EQ_INT(built, ModelStore_Count());

    free(a);
    free(b);
    remove(path);
    shutdown_all(&platform);
}

/* A release binary is built with no data folder, so the only place it
 * can find a model is the folder the game is in. Both folders here are
 * the test's own, and the game one holds no archives at all, which is
 * the same shape as an install with a models3d folder added to it. */
TEST(a_model_in_the_game_folder_is_found_without_a_data_folder) {
    probe_mkdir("gltf_game");
    probe_mkdir("gltf_game/models3d");
    if (write_probe_glb("gltf_game/models3d/aralode.glb") != 0) {
        SKIP("cannot write beside the binary");
    }
    /* A folder with no archives at all is not an install, and the
     * engine says so. The smallest of the shipped ones stands in for
     * the hundreds of megabytes a real one holds. */
    if (copy_file(TAK_GAME_DIR "/boneyards2.hpi", "gltf_game/boneyards2.hpi") != 0) {
        remove("gltf_game/models3d/aralode.glb");
        SKIP("no game dir to take an archive from");
    }
    if (VFS_IsInitialized()) VFS_Shutdown();
    /* No data folder, exactly as a release is built. */
    if (VFS_Init("gltf_game", NULL) != 0) {
        remove("gltf_game/models3d/aralode.glb");
        remove("gltf_game/boneyards2.hpi");
        SKIP("the test's own game folder would not mount");
    }
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) {
        VFS_Shutdown();
        remove("gltf_game/models3d/aralode.glb");
        remove("gltf_game/boneyards2.hpi");
        return;
    }
    if (GL3D_Init(platform.window, platform.renderer) != 0) {
        SKIP_MARK("no GL context");
        teardown_platform(&platform);
        VFS_Shutdown();
        remove("gltf_game/models3d/aralode.glb");
        remove("gltf_game/boneyards2.hpi");
        return;
    }

    const GpuModel *m = ModelStore_Get("ARALODE", 0);
    ASSERT_NOT_NULL(m);
    ASSERT_EQ_INT(1, (int)m->from_gltf);
    ASSERT(strcmp(m->mesh->nodes[0].name, "spire") == 0);
    printf("(read from the game folder) ");

    /* And nothing is invented for a name with no model anywhere. */
    ASSERT(ModelStore_Get("no_such_object_at_all", 0) == NULL);

    /* A model shipped beside the binary is drawn where the player has
     * none, and the player's own wins where both have one. */
    probe_mkdir("gltf_ship");
    probe_mkdir("gltf_ship/models3d");
    int wrote = write_probe_glb_named("gltf_ship/models3d/aralode.glb", "shipped") == 0 &&
                write_probe_glb_named("gltf_ship/models3d/tarlode.glb", "shipped") == 0;
    ASSERT(wrote);
    Paths_SetExeDir("gltf_ship/");
    ModelStore_Clear();
    const GpuModel *own = ModelStore_Get("ARALODE", 0);
    const GpuModel *ship = ModelStore_Get("TARLODE", 0);
    int own_is_theirs = own && strcmp(own->mesh->nodes[0].name, "spire") == 0;
    int ship_is_ours = ship && ship->from_gltf && strcmp(ship->mesh->nodes[0].name, "shipped") == 0;
    Paths_SetExeDir(NULL);
    ASSERT(own_is_theirs);
    ASSERT(ship_is_ours);
    printf("(and one shipped beside the game) ");

    ModelStore_Clear();
    GL3D_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
    remove("gltf_game/models3d/aralode.glb");
    remove("gltf_game/boneyards2.hpi");
    remove("gltf_ship/models3d/aralode.glb");
    remove("gltf_ship/models3d/tarlode.glb");
}

/* The classic view has no camera to turn: an armed building stays at
 * facing 0 there whatever keys are pressed, the 3D view turns it, and
 * going back to 2D puts it back to 0. */
TEST(only_the_3d_view_turns_an_armed_building) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int keep = Units_FindDefByName("ARAKEEP");
    ASSERT(keep >= 0);
    HUD_BeginBuildPlacement(keep);
    ASSERT_EQ_INT(0, HUD_TurnBuild(1));
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT_EQ_INT(1, HUD_TurnBuild(1));
    ASSERT_EQ_INT(1, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    ASSERT_EQ_INT(0, HUD_TurnBuild(1));
    HUD_ClearCommandMode();
    shutdown_all(&platform);
}

/* Every piece of a keep turned a quarter lies where the unturned keep's
 * piece lies, turned a quarter clockwise about the keep. The keep's
 * script turns its build pad by the orientation it reads, which was
 * written for the one heading the original places at. */
TEST(a_turned_keep_is_the_unturned_keep_turned) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int def = Units_FindDefByName("ARAKEEP");
    ASSERT(def >= 0);
    const UnitDef *d = Units_GetDef(def);
    int32_t ax = 40 * 16 + 8, ay = 40 * 16 + 8;
    int plain = Units_DebugSpawnFacing(def, 1, ax, ay, 0);
    int turned = Units_DebugSpawnFacing(def, 1, ax + 640, ay, 1);
    ASSERT(plain >= 0 && turned >= 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    UnitMesh *m = Units_BakeObjectMesh(d->objectname, units[plain].team_color_idx);
    ASSERT_NOT_NULL(m);
    int checked = 0, wrong = 0;
    for (int i = 0; i < m->node_count; i++) {
        float o0[3], c0[3], o1[3], c1[3];
        if (!Units_DebugPieceWorldOffset(plain, m->nodes[i].name, o0, c0)) continue;
        if (!Units_DebugPieceWorldOffset(turned, m->nodes[i].name, o1, c1)) continue;
        /* A quarter turn clockwise seen from above: (x, z) to (-z, x). */
        float ex = -c0[2], ez = c0[0];
        float err = fabsf(c1[0] - ex) + fabsf(c1[2] - ez) + fabsf(c1[1] - c0[1]);
        if (err > 2.0f) {
            printf("(%s off by %.1f) ", m->nodes[i].name, err);
            wrong++;
        }
        checked++;
    }
    printf("(%d pieces) ", checked);
    ASSERT(checked >= 10);
    ASSERT_EQ_INT(0, wrong);
    shutdown_all(&platform);
}

/* A factory that makes units keeps its heading: it never swings its
 * base toward its own pad, a keep at every facing and an unturned
 * Veruna castle, whose build emitter sits off its axis. */
TEST(a_factory_holds_its_heading_while_it_builds) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    static const struct { const char *name; int facing; } cases[] = {
        { "ARAKEEP", 0 }, { "ARAKEEP", 1 }, { "ARAKEEP", 2 }, { "ARAKEEP", 3 },
        { "VERCASTL", 0 },
    };
    for (int c = 0; c < 5; c++) {
        int def = Units_FindDefByName(cases[c].name);
        ASSERT(def >= 0);
        static int opts[64];
        int k = Units_GetBuildables(def, opts, 64);
        int product = -1;
        for (int i = 0; i < k && product < 0; i++) {
            const UnitDef *pd = Units_GetDef(opts[i]);
            if (pd && pd->max_velocity > 0.0f) product = opts[i];
        }
        ASSERT(product >= 0);
        int f = cases[c].facing;
        int keep = Units_DebugSpawnFacing(def, 1, (30 + c * 20) * 16 + 8, 60 * 16 + 8, f);
        ASSERT(keep >= 0);
        int n = 0;
        const Unit *units = Units_GetActive(&n);
        float heading = units[keep].heading;
        for (int b = 0; b < 3; b++) ASSERT_EQ_INT(0, Units_FactoryEnqueue(keep, product));
        int made = 0, before = 0;
        for (int i = 0; i < n; i++) if (units[i].alive == 1 && units[i].def_idx == product) before++;
        for (int t = 0; t < 60 * 600 && made < 3; t++) {
            /* Mana is not what this is about, so the seat never runs dry. */
            if (t % 60 == 0) Economy_EarnF(&world->economy, 1, 500.0f);
            Units_TickEngines();
            units = Units_GetActive(&n);
            ASSERT(units[keep].heading == heading);
            int now = 0;
            for (int i = 0; i < n; i++)
                if (units[i].alive == 1 && units[i].def_idx == product &&
                    !units[i].under_construction) now++;
            made = now - before;
        }
        printf("(%s at %d made %d, mana %d) ", cases[c].name, f, made,
               (int)Economy_GetMana(&world->economy, 1));
        ASSERT(made >= 3);
        ASSERT(units[keep].heading == heading);
    }
    shutdown_all(&platform);
}

/* A turned preview's script reads the orientation the unturned
 * building has, as a turned live building's does. */
TEST(a_turned_preview_reads_the_unturned_orientation) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int def = Units_FindDefByName("ARAKEEP");
    ASSERT(def >= 0);
    int32_t unturned = (int32_t)(Units_BuildHeading(def) * 65536.0f / 6.2831853f);
    for (int f = 0; f < 4; f++) {
        int n = 0;
        ASSERT_NOT_NULL(Units_GhostPiecesFacing(def, 0, f, &n));
        ASSERT_EQ_INT(f, Units_DebugGhostFacing());
        ASSERT_EQ_INT(unturned, Units_DebugGhostOrientation());
    }
    shutdown_all(&platform);
}

/* A battle that ends in the 3D view takes the view's ghost hook with
 * it, so the next battle, which starts in 2D, draws its own ghost. */
TEST(a_battle_that_ends_in_3d_leaves_no_ghost_hook) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    ASSERT(HUD_GetBuildGhostHook() != NULL);
    shutdown_all(&platform);
    ASSERT(HUD_GetBuildGhostHook() == NULL);
    rc = boot(&platform, &world);
    ASSERT_EQ_INT(0, rc);
    ASSERT(HUD_GetBuildGhostHook() == NULL);
    shutdown_all(&platform);
}

/* A build pad lies flat on the ground, and in the 3D view it has to
 * show whole. Seen from low over a keep, the pixels hiding the pad
 * changes are its visible part, and the pixels it changes lifted well
 * clear of the ground are all of it. A pad drawn level with the terrain
 * fought it for depth or sank under rising ground, and showed a
 * quarter of itself. */
static uint32_t g_pad_a[WIN_W * WIN_H], g_pad_b[WIN_W * WIN_H];

static int pad_diff(TAK_Platform *plat, Timer *timer, int handle, const char *pad,
                    int32_t lift) {
    Units_DebugLiftPiece(handle, pad, lift);
    int ok = frame(plat, timer) && capture(plat, g_pad_a);
    Units_DebugSetPieceHidden(handle, pad, 1);
    ok = ok && frame(plat, timer) && capture(plat, g_pad_b);
    Units_DebugSetPieceHidden(handle, pad, 0);
    Units_DebugLiftPiece(handle, pad, -lift);
    return ok ? differing_pixels(g_pad_a, g_pad_b) : -1;
}

TEST(a_build_pad_shows_whole_in_the_3d_view) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    static const struct { const char *name, *pad; int facing; } cases[] = {
        { "ARAKEEP", "buildpad", 0 }, { "ARAKEEP", "buildpad", 1 },
        { "VERKEEP", "BuildPad", 0 },
    };
    const int32_t clear = (int32_t)(6.0f / Units_GetTAScale());
    for (int c = 0; c < 3; c++) {
        int def = Units_FindDefByName(cases[c].name);
        ASSERT(def >= 0);
        int h = Units_DebugSpawnFacing(def, 1, (30 + c * 24) * 16 + 8, 40 * 16 + 8,
                                       cases[c].facing);
        ASSERT(h >= 0);
        int n = 0;
        const Unit *units = Units_GetActive(&n);
        world->cam_x = units[h].world_x - world->viewport_w / 2;
        world->cam_y = units[h].world_y - world->viewport_h / 2;
        ASSERT(frame(&platform, &timer));
        Camera3D *cam = View3D_Camera();
        cam->target_x = (float)units[h].world_x;
        cam->target_z = (float)units[h].world_y;
        cam->pitch = 0.45f;
        cam->dist = 260.0f;
        int seen = pad_diff(&platform, &timer, h, cases[c].pad, 0);
        int whole = pad_diff(&platform, &timer, h, cases[c].pad, clear);
        printf("(%s at %d: %d of %d pad pixels) ", cases[c].name, cases[c].facing, seen, whole);
        ASSERT(whole > 500);
        ASSERT(seen * 10 >= whole * 8);
    }
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* Every building's flat ground pieces, found by the rule, name by name:
 * pieces flat on the plane the model stands on and the flat or empty
 * ones under them. Nothing that walks has any drawn apart. */
TEST(the_ground_pieces_are_the_buildings_flat_floors) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    /* VERCASTL has two: the shipped model, and the one the TA:K Enhanced
     * patch lays loose in the game folder, three of whose logo banners
     * lie flat on the ground. */
    static const struct { const char *def, *pieces, *alt; } want[] = {
        { "ARACASTL", "buildpad emitbuild " },
        { "ARAKEEP",  "buildpad emitbuild " },
        { "CREACAD",  "buildpad build " },
        { "CREGATE",  "gear1 gear2 gear3 gear4 " },
        { "CREPRIS",  "Base " },
        { "CRESMIT",  "floor buildPad build " },
        { "TARCASTL", "buildpad emitbuild " },
        { "TARDUNG",  "buildpad emitbuild " },
        { "TARHELL",  "buildpad emitbuild " },
        { "VERCASTL", "Buildpad EmitBuild ", "Buildpad EmitBuild Banner2 Banner3 Banner4 " },
        { "VERKEEP",  "BuildPad emitbuild " },
    };
    enum { WANT = (int)(sizeof want / sizeof want[0]) };
    /* The rule reads the baked mesh alone, so no GPU model is built. */
    static GpuModel gm;
    int buildings = 0, walkers = 0, found[WANT] = { 0 }, extra = 0;
    for (int d = 0; d < Units_GetDefCount(); d++) {
        const UnitDef *def = Units_GetDef(d);
        if (!def || !def->objectname[0]) continue;
        UnitMesh *mesh = Units_BakeObjectMesh(def->objectname, 0);
        if (!mesh) continue;
        memset(&gm, 0, sizeof gm);
        gm.flat_count = ModelStore_FlatNodes(mesh, gm.flat_node);
        char names[512] = "";
        for (int i = 0; i < mesh->node_count && i < UNIT_MESH_MAX_NODES; i++)
            if (gm.flat_node[i]) {
                strncat(names, mesh->nodes[i].name, sizeof names - strlen(names) - 2);
                strncat(names, " ", sizeof names - strlen(names) - 1);
            }
        Units_FreeBakedMesh(mesh);
        if (def->max_velocity > 0.0f) {
            walkers++;
            ASSERT_EQ_INT(0, View3D_GroundPiecesOf(def, &gm));
            continue;
        }
        buildings++;
        if (!View3D_GroundPiecesOf(def, &gm)) continue;
        int k = 0;
        while (k < WANT && tak_stricmp(def->unitname, want[k].def) != 0) k++;
        if (k == WANT || (strcmp(names, want[k].pieces) != 0 &&
                          !(want[k].alt && strcmp(names, want[k].alt) == 0))) {
            printf("\n    %s: %s", def->unitname, names);
            extra++;
            continue;
        }
        found[k] = 1;
    }
    printf("(%d buildings, %d walkers) ", buildings, walkers);
    ASSERT(buildings > 20 && walkers > 50);
    ASSERT_EQ_INT(0, extra);
    for (int k = 0; k < WANT; k++) ASSERT_EQ_INT(1, found[k]);
    shutdown_all(&platform);
}

/* A selection ring around a unit on the middle of a keep's pad draws
 * about as whole as it does with no pad. */
TEST(a_ring_on_a_pad_draws) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    int keep_def = Units_FindDefByName("ARAKEEP");
    int walker_def = Units_FindDefByName("ARASWORD");
    ASSERT(keep_def >= 0 && walker_def >= 0);
    int32_t kx = 40 * 16 + 8, ky = 40 * 16 + 8;
    int keep = Units_DebugSpawnFacing(keep_def, 1, kx, ky, 0);
    ASSERT(keep >= 0);
    float origin[3], centre[3];
    ASSERT_EQ_INT(1, Units_DebugPieceWorldOffset(keep, "buildpad", origin, centre));
    int32_t px = kx + (int32_t)centre[0], py = ky + (int32_t)centre[2];
    int man = Units_Spawn(walker_def, 1, 0, px, py);
    ASSERT(man >= 0);
    world->cam_x = kx - world->viewport_w / 2;
    world->cam_y = ky - world->viewport_h / 2;
    ASSERT(frame(&platform, &timer));
    Camera3D *cam = View3D_Camera();
    cam->target_x = (float)px;
    cam->target_z = (float)py;
    cam->pitch = 0.7f;
    cam->dist = 300.0f;
    static uint32_t a[WIN_W * WIN_H], b[WIN_W * WIN_H];
    int ring[2];
    for (int pad = 0; pad < 2; pad++) {
        Units_DebugSetPieceHidden(keep, "buildpad", pad ? 0 : 1);
        Units_SelectSingle(-1);
        ASSERT(frame(&platform, &timer) && capture(&platform, a));
        Units_SelectSingle(man);
        ASSERT(frame(&platform, &timer) && capture(&platform, b));
        ring[pad] = differing_pixels(a, b);
    }
    Units_SelectSingle(-1);
    printf("(ring %d pixels with no pad, %d on the pad) ", ring[0], ring[1]);
    ASSERT(ring[0] > 40);
    ASSERT(ring[1] * 10 >= ring[0] * 9);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* The ground as the 3D view draws it: tile corners, each tile split
 * from its top right corner to its bottom left. */
static float drawn_ground(const TNTFile *t, float x, float z) {
    float fx = x / 16.0f, fz = z / 16.0f;
    int tx = (int)floorf(fx), tz = (int)floorf(fz);
    float u = fx - (float)tx, w = fz - (float)tz;
    int cx[2] = { tx, tx + 1 }, cz[2] = { tz, tz + 1 };
    float h[2][2];
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int a = cx[i] < 0 ? 0 : cx[i] > t->height_w - 1 ? t->height_w - 1 : cx[i];
            int b = cz[j] < 0 ? 0 : cz[j] > t->height_h - 1 ? t->height_h - 1 : cz[j];
            h[j][i] = (float)t->heightmap[b * t->height_w + a];
        }
    if (u + w <= 1.0f)
        return h[0][0] + u * (h[0][1] - h[0][0]) + w * (h[1][0] - h[0][0]);
    return h[1][1] + (1.0f - u) * (h[1][0] - h[1][1]) + (1.0f - w) * (h[0][1] - h[1][1]);
}

/* How far a model's ground pieces, raised by `lift`, clear the drawn
 * ground: the least and the greatest gap over every point of them,
 * sampled under a pixel apart. `centre` gets their middle on the map. */
static void pad_gaps(const GameWorld *world, const GpuModel *m, const CobPiece *pieces,
                     float x, float y, float z, float heading, float lift,
                     float *out_lo, float *out_hi, float centre[2]) {
    static UnitNodeXform xf[UNIT_MESH_MAX_NODES];
    const UnitMesh *mesh = m->mesh;
    Units_ComposeNodeXforms(mesh, pieces, xf, 1);
    const float s = Units_GetTAScale(), ch = cosf(heading), sh = sinf(heading);
    float lo = 1e9f, hi = -1e9f, cx = 0.0f, cz = 0.0f;
    int nc = 0;
    for (int t = 0; t < mesh->tri_count; t++) {
        float p[3][3];
        int node = mesh->vert_node_idx[mesh->indices[3 * t]];
        if (node >= UNIT_MESH_MAX_NODES || !m->flat_node[node] || xf[node].hidden) continue;
        for (int k = 0; k < 3; k++) {
            int vi = mesh->indices[3 * t + k];
            const UnitNodeXform *q = &xf[mesh->vert_node_idx[vi]];
            const float *l = &mesh->positions[3 * vi];
            float mx = q->rot[0] * l[0] + q->rot[1] * l[1] + q->rot[2] * l[2] + q->trans[0];
            float my = q->rot[3] * l[0] + q->rot[4] * l[1] + q->rot[5] * l[2] + q->trans[1];
            float mz = q->rot[6] * l[0] + q->rot[7] * l[1] + q->rot[8] * l[2] + q->trans[2];
            p[k][0] = x - (ch * mx + sh * mz) * s;
            p[k][1] = y + my * s + lift;
            p[k][2] = z - (sh * mx - ch * mz) * s;
        }
        float e = 0.0f;
        for (int k = 0; k < 3; k++) {
            float dx = p[(k + 1) % 3][0] - p[k][0], dz = p[(k + 1) % 3][2] - p[k][2];
            float d = sqrtf(dx * dx + dz * dz);
            if (d > e) e = d;
        }
        int steps = (int)(e * 2.0f) + 1;
        for (int i = 0; i <= steps; i++)
            for (int j = 0; i + j <= steps; j++) {
                float a = (float)i / (float)steps, b = (float)j / (float)steps;
                float px = p[0][0] + (p[1][0] - p[0][0]) * a + (p[2][0] - p[0][0]) * b;
                float py = p[0][1] + (p[1][1] - p[0][1]) * a + (p[2][1] - p[0][1]) * b;
                float pz = p[0][2] + (p[1][2] - p[0][2]) * a + (p[2][2] - p[0][2]) * b;
                float gap = py - drawn_ground(&world->tnt, px, pz);
                if (gap < lo) lo = gap;
                if (gap > hi) hi = gap;
                cx += px; cz += pz; nc++;
            }
    }
    *out_lo = lo;
    *out_hi = hi;
    centre[0] = nc ? cx / (float)nc : x;
    centre[1] = nc ? cz / (float)nc : z;
}

static void unit_pad_gaps(const GameWorld *world, int handle, float lift,
                          float *lo, float *hi, float centre[2]) {
    int n = 0;
    const Unit *u = &Units_GetActive(&n)[handle];
    const UnitDef *def = Units_GetDef(u->def_idx);
    const GpuModel *m = ModelStore_Get(def->objectname, u->team_color_idx);
    pad_gaps(world, m, u->cob ? u->cob->pieces : NULL, (float)u->world_x,
             (float)Terrain_SampleHeight(world, u->world_x, u->world_y), (float)u->world_y,
             u->heading, lift, lo, hi, centre);
}

/* Lays the ground around (x, y) as a plane rising `rise` a tile along
 * (dx, dz), level with `base` at (x, y). */
static void slope_ground(GameWorld *world, int32_t x, int32_t y, float dx, float dz,
                         float rise, float base) {
    TNTFile *t = &world->tnt;
    for (int tz = y / 16 - 24; tz <= y / 16 + 24; tz++)
        for (int tx = x / 16 - 24; tx <= x / 16 + 24; tx++) {
            if (tx < 0 || tz < 0 || tx >= t->height_w || tz >= t->height_h) continue;
            float h = base + rise * ((float)(tx * 16 - x) * dx + (float)(tz * 16 - y) * dz) / 16.0f;
            if (h < 0.0f) h = 0.0f;
            if (h > 255.0f) h = 255.0f;
            t->heightmap[tz * t->height_w + tx] = (uint8_t)(h + 0.5f);
        }
}

static uint8_t *save_ground(const GameWorld *world) {
    size_t n = (size_t)world->tnt.height_w * (size_t)world->tnt.height_h;
    uint8_t *copy = (uint8_t *)malloc(n);
    if (copy) memcpy(copy, world->tnt.heightmap, n);
    return copy;
}

static void put_ground(GameWorld *world, const uint8_t *copy) {
    memcpy(world->tnt.heightmap, copy,
           (size_t)world->tnt.height_w * (size_t)world->tnt.height_h);
}

/* A pad on a slope lies on its own ground: it touches it, half a pixel
 * clear, and sinks nowhere. Lifting to the highest corner of the whole
 * footprint, at most 8 pixels, floated a pad on ground rising away from
 * it and sank one on ground rising toward it by more than that. */
TEST(a_pad_on_a_slope_lies_on_its_own_ground) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    uint8_t *saved = save_ground(world);
    ASSERT_NOT_NULL(saved);
    static const struct { const char *name; int facing; } cases[] = {
        { "TARDUNG", 0 }, { "TARDUNG", 1 }, { "ARAKEEP", 0 }, { "ARAKEEP", 1 },
        { "VERKEEP", 2 },
    };
    for (int c = 0; c < 5; c++) {
        int def = Units_FindDefByName(cases[c].name);
        ASSERT(def >= 0);
        int h = Units_DebugSpawnFacing(def, 1, (30 + c * 24) * 16 + 8, 40 * 16 + 8,
                                       cases[c].facing);
        ASSERT(h >= 0);
        int n = 0;
        const Unit *u = &Units_GetActive(&n)[h];
        float lo, hi, centre[2];
        slope_ground(world, u->world_x, u->world_y, 1.0f, 0.0f, 0.0f, 120.0f);
        unit_pad_gaps(world, h, 0.0f, &lo, &hi, centre);
        float dx = centre[0] - (float)u->world_x, dz = centre[1] - (float)u->world_y;
        float len = sqrtf(dx * dx + dz * dz);
        ASSERT(len > 8.0f);
        dx /= len; dz /= len;
        for (int way = -1; way <= 1; way += 2) {
            slope_ground(world, u->world_x, u->world_y, dx, dz, 3.0f * (float)way, 120.0f);
            View3D_DebugForgetGroundLifts();
            float lift = View3D_DebugGroundLift(world, h);
            unit_pad_gaps(world, h, lift, &lo, &hi, centre);
            printf("(%s at %d, ground rising %s: lift %.1f, gap %.2f) ", cases[c].name,
                   cases[c].facing, way > 0 ? "toward" : "away", lift, lo);
            ASSERT(lo >= 0.0f);
            ASSERT(lo <= 1.0f);
        }
    }
    put_ground(world, saved);
    free(saved);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* Some pads reach past the footprint. On ground that rises gently just
 * outside it the overhang lies on the ground there, not under it. At a
 * cliff the overhang lifts the pad at most 8 pixels and meets the bank. */
TEST(a_pad_past_its_footprint_lies_on_the_ground_there) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    uint8_t *saved = save_ground(world);
    ASSERT_NOT_NULL(saved);
    static const char *const names[] = { "TARDUNG", "TARCASTL", "VERCASTL", "CREGATE" };
    for (int c = 0; c < 4; c++) {
        int def = Units_FindDefByName(names[c]);
        ASSERT(def >= 0);
        int h = Units_DebugSpawnFacing(def, 1, (30 + c * 24) * 16 + 8, 40 * 16 + 8, 0);
        ASSERT(h >= 0);
        int n = 0;
        const Unit *u = &Units_GetActive(&n)[h];
        int fx = 1, fz = 1;
        Units_DefFootprint(u->def_idx, u->facing, &fx, &fz);
        int tx0 = (u->world_x - fx * 8) / 16, tz0 = (u->world_y - fz * 8) / 16;
        TNTFile *t = &world->tnt;
        static const int rises[2] = { 6, 130 };
        for (int r = 0; r < 2; r++) {
            for (int tz = tz0 - 6; tz <= tz0 + fz + 6; tz++)
                for (int tx = tx0 - 6; tx <= tx0 + fx + 6; tx++) {
                    if (tx < 0 || tz < 0 || tx >= t->height_w || tz >= t->height_h) continue;
                    int inside = tx >= tx0 && tx <= tx0 + fx && tz >= tz0 && tz <= tz0 + fz;
                    t->heightmap[tz * t->height_w + tx] = (uint8_t)(inside ? 120 : 120 + rises[r]);
                }
            View3D_DebugForgetGroundLifts();
            float lift = View3D_DebugGroundLift(world, h);
            float lo, hi, centre[2];
            unit_pad_gaps(world, h, lift, &lo, &hi, centre);
            printf("(%s, ground %d up outside: lift %.1f, gap %.2f..%.2f) ", names[c], rises[r],
                   lift, lo, hi);
            if (r == 0) {
                ASSERT(lo >= 0.0f);
                ASSERT(lo <= 1.0f);
                ASSERT(hi <= (float)rises[r] + 1.0f);
            } else {
                ASSERT(lift <= 8.5f + 0.01f);
                ASSERT(hi <= 9.0f);
            }
        }
        put_ground(world, saved);
    }
    put_ground(world, saved);
    free(saved);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* A pad's lift is worked out once, from the rest pose, and kept. Where the
 * script has put a flat piece when the view first draws it, and where it
 * moves it afterwards, leave the pad where it is. */
TEST(a_pads_lift_comes_from_the_rest_pose_and_is_kept) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    int def = Units_FindDefByName("ARAKEEP");
    ASSERT(def >= 0);
    int h = Units_DebugSpawnFacing(def, 1, 40 * 16 + 8, 40 * 16 + 8, 0);
    ASSERT(h >= 0);
    const int32_t down = (int32_t)(10.0f / Units_GetTAScale());
    View3D_DebugForgetGroundLifts();
    float rest = View3D_DebugGroundLift(world, h);
    ASSERT_EQ_INT(1, Units_DebugLiftPiece(h, "buildpad", -down));
    View3D_DebugForgetGroundLifts();
    float moved_first = View3D_DebugGroundLift(world, h);
    Units_DebugLiftPiece(h, "buildpad", down);
    float moved_back = View3D_DebugGroundLift(world, h);
    printf("(rest %.2f, pad moved before the first lift %.2f, moved back %.2f) ", rest,
           moved_first, moved_back);
    ASSERT(fabsf(moved_first - rest) < 0.01f);
    ASSERT(fabsf(moved_back - rest) < 0.01f);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* The build preview's pad lies on the ground as a placed building's
 * does, drawn apart from the standing pieces. It used to stand level
 * with the terrain and sink under ground rising toward it. */
TEST(the_build_preview_pad_lies_on_the_ground) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    uint8_t *saved = save_ground(world);
    ASSERT_NOT_NULL(saved);
    static const struct { const char *name; int facing; } cases[] = {
        { "ARAKEEP", 0 }, { "TARDUNG", 1 },
    };
    for (int c = 0; c < 2; c++) {
        int def = Units_FindDefByName(cases[c].name);
        ASSERT(def >= 0);
        int32_t x = (30 + c * 24) * 16 + 8, y = 40 * 16 + 8;
        Units_SnapBuildSiteFacing(def, cases[c].facing, &x, &y);
        int color = 0, nc = 0;
        const GpuModel *m = ModelStore_Get(Units_GetDef(def)->objectname, color);
        ASSERT_NOT_NULL(m);
        const CobPiece *pieces = Units_GhostPiecesFacing(def, color, cases[c].facing, &nc);
        ASSERT_NOT_NULL(pieces);
        float heading = Units_BuildHeadingFacing(def, cases[c].facing);
        float lo, hi, centre[2];
        slope_ground(world, x, y, 1.0f, 0.0f, 0.0f, 120.0f);
        pad_gaps(world, m, pieces, (float)x, 120.0f, (float)y, heading, 0.0f, &lo, &hi, centre);
        float dx = centre[0] - (float)x, dz = centre[1] - (float)y;
        float len = sqrtf(dx * dx + dz * dz);
        ASSERT(len > 8.0f);
        slope_ground(world, x, y, dx / len, dz / len, 3.0f, 120.0f);
        world->cam_x = x - world->viewport_w / 2;
        world->cam_y = y - world->viewport_h / 2;
        View3D_DebugForgetGroundLifts();
        View3D_SetBuildGhost(def, color, x, y, 1, cases[c].facing);
        ASSERT(frame(&platform, &timer));
        View3DDrawCounts dc = View3D_DebugDrawCounts();
        ASSERT_EQ_INT(1, dc.ghosts);
        float lift = View3D_DebugGhostLift();
        /* The first 3D frame builds the view's models afresh. */
        m = ModelStore_Get(Units_GetDef(def)->objectname, color);
        ASSERT_NOT_NULL(m);
        pieces = Units_GhostPiecesFacing(def, color, cases[c].facing, &nc);
        pad_gaps(world, m, pieces, (float)x, (float)Terrain_SampleHeight(world, x, y),
                 (float)y, heading, lift, &lo, &hi, centre);
        printf("(%s at %d: %d ground passes, lift %.1f, gap %.2f) ", cases[c].name,
               cases[c].facing, dc.ghost_grounds, lift, lo);
        ASSERT_EQ_INT(1, dc.ghost_grounds);
        ASSERT(lo >= 0.0f);
        ASSERT(lo <= 1.0f);
    }
    put_ground(world, saved);
    free(saved);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* The Intangible Mass in this view: the frame's silhouette in the mean
 * of its side's build palette, at the alpha the classic view uses, and
 * the body only past half built (legacy:197474-197487). */
static uint32_t g_mass[6][WIN_W * WIN_H], g_mass_none[WIN_W * WIN_H],
                g_mass_done[WIN_W * WIN_H];

/* The colour that blended over `base` at `alpha` into the pixels that
 * differ, averaged. Returns how many differ. Only the middle of the
 * window, where the camera holds the unit, away from the HUD. */
static int mass_blend_colour(const uint32_t *base, const uint32_t *px, int alpha,
                             double out[3]) {
    int n = 0;
    out[0] = out[1] = out[2] = 0.0;
    for (int i = 0; i < WIN_W * WIN_H; i++) {
        const int x = i % WIN_W, y = i / WIN_W;
        if (x < WIN_W / 8 || x >= WIN_W * 7 / 8 || y < WIN_H / 8 || y >= WIN_H * 7 / 8)
            continue;
        if ((base[i] & 0xFFFFFFu) == (px[i] & 0xFFFFFFu)) continue;
        n++;
        for (int k = 0; k < 3; k++) {
            const double c = (double)((px[i] >> (8 * k)) & 0xFFu);
            const double b = (double)((base[i] >> (8 * k)) & 0xFFu);
            out[k] += (c - b * (255 - alpha) / 255.0) * 255.0 / alpha;
        }
    }
    for (int k = 0; k < 3; k++) if (n) out[k] /= n;
    return n;
}

TEST(a_unit_under_half_built_is_an_intangible_mass_in_3d) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Palette pal;
    ASSERT_EQ_INT(0, Palette_LoadPCX(&pal, "palettes/arabipal.pcx"));
    double mean[3] = { 0.0, 0.0, 0.0 };
    for (int i = 0x20; i < 0xa0; i++) {
        mean[0] += pal.entries[i].r / 128.0;
        mean[1] += pal.entries[i].g / 128.0;
        mean[2] += pal.entries[i].b / 128.0;
    }
    Timer timer;
    Timer_Init(&timer);
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    int def = Units_FindDefByName("ARAAT");
    ASSERT(def >= 0);
    int h = Units_DebugSpawnFacing(def, 1, 30 * 16 + 8, 40 * 16 + 8, 0);
    ASSERT(h >= 0);
    int n = 0;
    Unit *u = (Unit *)&Units_GetActive(&n)[h];   /* test-only mutation */
    world->cam_x = u->world_x - world->viewport_w / 2;
    world->cam_y = u->world_y - world->viewport_h / 2;
    ASSERT(frame(&platform, &timer));
    Camera3D *cam = View3D_Camera();
    cam->target_x = (float)u->world_x;
    cam->target_z = (float)u->world_y;
    cam->pitch = 0.45f;
    cam->dist = 260.0f;

    ASSERT(frame(&platform, &timer) && capture(&platform, g_mass_done));
    u->under_construction = 1;
    u->world_x += 4096;
    ASSERT(frame(&platform, &timer) && capture(&platform, g_mass_none));
    u->world_x -= 4096;
    static const int pcts[6] = { 0, 25, 49, 50, 75, 100 };
    int alpha[6];
    for (int i = 0; i < 6; i++) {
        Units_SetHealthPercent(h, pcts[i]);
        const int hp = u->health, max = u->max_health;
        const int lo = hp < max - hp ? hp : max - hp;
        alpha[i] = (int)((int64_t)lo * 510 / max);
        ASSERT(frame(&platform, &timer) && capture(&platform, g_mass[i]));
    }

    double c25[3], c49[3], c50[3], c75[3], body_c[3];
    int body = mass_blend_colour(g_mass_none, g_mass_done, 255, body_c);
    int n25 = mass_blend_colour(g_mass_none, g_mass[1], alpha[1], c25);
    int n49 = mass_blend_colour(g_mass_none, g_mass[2], alpha[2], c49);
    int n50 = mass_blend_colour(g_mass_none, g_mass[3], alpha[3], c50);
    int n75 = mass_blend_colour(g_mass_done, g_mass[4], alpha[4], c75);
    printf("(body %d px, mass 25/49/50/75 %d/%d/%d/%d px, mean %.0f,%.0f,%.0f, "
           "at 50 %.0f,%.0f,%.0f, at 25 %.0f,%.0f,%.0f, at 75 %.0f,%.0f,%.0f) ",
           body, n25, n49, n50, n75, mean[0], mean[1], mean[2], c50[0], c50[1], c50[2],
           c25[0], c25[1], c25[2], c75[0], c75[1], c75[2]);
    double unused[3];
    ASSERT(body > 500);
    ASSERT_EQ_INT(0, mass_blend_colour(g_mass_none, g_mass[0], 255, unused));
    ASSERT(n25 * 2 > body);
    ASSERT(n49 * 2 > body);
    ASSERT(n50 * 2 > body);
    ASSERT(n75 * 4 > body);
    for (int k = 0; k < 3; k++) {
        ASSERT(fabs(c50[k] - mean[k]) <= 10.0);
        ASSERT(fabs(c49[k] - mean[k]) <= 12.0);
        ASSERT(fabs(c25[k] - mean[k]) <= 16.0);
        ASSERT(fabs(c75[k] - mean[k]) <= 16.0);
    }
    ASSERT_EQ_INT(0, mass_blend_colour(g_mass_done, g_mass[5], 255, unused));
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* The window pixel a world point draws at in the 3D view. */
static void v3_screen_of(const SDL_Rect *play, const float p[3], int *sx, int *sy) {
    float vp[16], c[4];
    Camera3D_ViewProj(View3D_Camera(), vp);
    Mat4_TransformPoint(vp, p, c);
    *sx = play->x + (int)((c[0] / c[3] + 1.0f) * 0.5f * (float)play->w);
    *sy = play->y + (int)((1.0f - c[1] / c[3]) * 0.5f * (float)play->h);
}

/* A dragon at its cruise height is picked where the 3D view draws it,
 * and the pointer on the ground under it is not on it. The original
 * lifts the pick box by the unit's own height (legacy:237815-237922). */
TEST(the_3d_pointer_picks_a_flyer_where_it_is_drawn) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    Timer timer;
    Timer_Init(&timer);
    ASSERT(frame(&platform, &timer));
    ASSERT_EQ_INT(1, InGame_SetView3D(1));
    int def = Units_FindDefByName("ARADRAG");
    ASSERT(def >= 0);
    int h = Units_DebugSpawnFacing(def, 1, 30 * 16 + 8, 40 * 16 + 8, 0);
    ASSERT(h >= 0);
    int n = 0;
    Unit *u = (Unit *)&Units_GetActive(&n)[h];   /* test-only mutation */
    u->flying = 1;
    u->flight_alt = (float)Units_GetDef(def)->cruise_alt;
    ASSERT(u->flight_alt > 100.0f);
    world->cam_x = u->world_x - world->viewport_w / 2;
    world->cam_y = u->world_y - world->viewport_h / 2;
    ASSERT(frame(&platform, &timer));
    Camera3D *cam = View3D_Camera();
    cam->target_x = (float)u->world_x;
    cam->target_z = (float)u->world_y;
    /* Turned and lower than the classic tilt, as a player sets it. */
    cam->yaw = 0.8f;
    cam->pitch = 0.45f;
    cam->dist = 600.0f;
    ASSERT(frame(&platform, &timer));

    SDL_Rect play = { 0, 0, WIN_W, WIN_H };
    (void)HUD_GetViewportRect(&platform, &play);
    float g = (float)Terrain_SampleHeight(world, u->world_x, u->world_y);
    const float body[3] = { (float)u->world_x, g + u->flight_alt + 8.0f, (float)u->world_y };
    const float under[3] = { (float)u->world_x, g, (float)u->world_y };
    int bx, by, gx, gy;
    v3_screen_of(&play, body, &bx, &by);
    v3_screen_of(&play, under, &gx, &gy);
    printf("(body at %d,%d, ground under it at %d,%d) ", bx, by, gx, gy);
    ASSERT(by < gy - 20);
    ASSERT_EQ_INT(h, View_3D()->pointer_to_unit(world, &platform, bx, by));
    ASSERT(View_3D()->pointer_to_unit(world, &platform, gx, gy) != h);
    ASSERT_EQ_INT(1, InGame_SetView3D(0));
    shutdown_all(&platform);
}

/* An argument runs only the cases whose name contains it. */
/* A statue is its unit's model with every face painted with its side's
 * stone or ice, in both views (legacy:127100-127122,
 * legacy:197875-197886). */
static int painted_with(const UnitMesh *m, const GPU_Texture *tex) {
    if (!m || m->batch_count <= 0) return 0;
    for (int b = 0; b < m->batch_count; b++)
        if (m->batches[b].atlas_tex != tex) return 0;
    return 1;
}

TEST(a_statue_is_painted_with_its_sides_stone_or_ice) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int rc = boot(&platform, &world);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int fz = Features_FindByName("arabow_frozen");
    int fs = Features_FindByName("arabow_stone");
    if (fz < 0 || fs < 0) {
        SKIP_MARK("no statues in this data");
        shutdown_all(&platform);
        return;
    }
    const char *ice = Units_FeaturePaint(Features_GetByIndex(fz));
    const char *stone = Units_FeaturePaint(Features_GetByIndex(fs));
    SDL_FRect uv;
    const GPU_Texture *ice_tex = ice ? TexAtlas_GetByName(ice, 0, &uv) : NULL;
    UnitMesh *flat = Units_BakeObjectMeshPainted("arabow", 0, ice);
    int flat_iced = painted_with(flat, ice_tex);
    Units_FreeBakedMesh(flat);
    int view3d = InGame_SetView3D(1) == 1;
    const GpuModel *plain = view3d ? ModelStore_Get("arabow", 0) : NULL;
    const GpuModel *iced = view3d ? ModelStore_GetPainted("arabow", 0, ice) : NULL;
    int model_iced = iced && iced != plain && painted_with(iced->mesh, ice_tex);
    shutdown_all(&platform);
    ASSERT_NOT_NULL(ice);
    ASSERT_NOT_NULL(stone);
    ASSERT_EQ_STR("creonice", ice);
    ASSERT_EQ_STR("basiliskstone", stone);
    ASSERT_NOT_NULL(ice_tex);
    ASSERT(flat_iced);
    if (!view3d) SKIP_MARK("no GL context");
    else ASSERT(model_iced);
}

#define RUN_NAMED(name) do { \
        if (argc < 2 || strstr(#name, argv[1])) RUN(name); \
    } while (0)

int main(int argc, char **argv) {
    TAK_Crash_Install();
    printf("test_view3d\n");
    TEST_ALLOW_SKIPS("no game data or no opengl renderer on this machine");
    RUN_NAMED(toggling_3d_on_and_off_leaves_the_classic_frame_byte_identical);
    RUN_NAMED(the_3d_pointer_lands_where_the_camera_looks);
    RUN_NAMED(the_3d_pointer_picks_a_flyer_where_it_is_drawn);
    RUN_NAMED(the_first_switch_to_3d_stays_over_the_same_ground);
    RUN_NAMED(a_scroll_in_3d_moves_the_classic_camera_with_it);
    RUN_NAMED(a_minimap_look_with_a_selection_moves_the_3d_view);
    RUN_NAMED(the_accessors_hand_out_the_baked_model_and_its_pose);
    RUN_NAMED(a_walking_units_pieces_move_in_the_3d_pose);
    RUN_NAMED(the_build_ghost_in_3d_is_judged_where_the_pointer_lands);
    RUN_NAMED(a_projectile_in_flight_is_drawn_in_the_3d_view);
    RUN_NAMED(an_impact_effect_is_drawn_in_the_3d_view);
    RUN_NAMED(damaged_building_flames_follow_health_and_draw_in_both_views);
    RUN_NAMED(damaged_building_flames_follow_the_retail_script);
    RUN_NAMED(damaged_building_flames_are_bounded_visual_requests);
    RUN_NAMED(damage_smoke_follows_the_retail_script);
    RUN_NAMED(damage_smoke_is_bounded_and_leaves_sim_unchanged);
    RUN_NAMED(a_wading_archer_leaves_the_originals_wake);
    RUN_NAMED(a_flame_weapon_streams_particles_instead_of_a_ray);
    RUN_NAMED(a_ring_spell_lays_its_rings_from_the_data);
    RUN_NAMED(an_earthquake_goes_off_every_shake_while_it_lasts);
    RUN_NAMED(a_storm_rains_its_drops_from_the_data);
    RUN_NAMED(the_build_preview_stands_in_the_scene);
    RUN_NAMED(only_the_3d_view_turns_an_armed_building);
    RUN_NAMED(a_turned_keep_is_the_unturned_keep_turned);
    RUN_NAMED(a_factory_holds_its_heading_while_it_builds);
    RUN_NAMED(a_build_pad_shows_whole_in_the_3d_view);
    RUN_NAMED(the_ground_pieces_are_the_buildings_flat_floors);
    RUN_NAMED(a_ring_on_a_pad_draws);
    RUN_NAMED(a_pad_on_a_slope_lies_on_its_own_ground);
    RUN_NAMED(a_pad_past_its_footprint_lies_on_the_ground_there);
    RUN_NAMED(a_pads_lift_comes_from_the_rest_pose_and_is_kept);
    RUN_NAMED(the_build_preview_pad_lies_on_the_ground);
    RUN_NAMED(a_turned_preview_reads_the_unturned_orientation);
    RUN_NAMED(a_battle_that_ends_in_3d_leaves_no_ghost_hook);
    RUN_NAMED(a_running_battle_reads_no_files);
    RUN_NAMED(the_3d_view_takes_an_artists_model_over_the_shipped_one);
    RUN_NAMED(an_artists_piece_follows_the_script_by_name);
    RUN_NAMED(the_3d_view_stands_an_artists_model_where_a_sprite_feature_lies);
    RUN_NAMED(the_3d_view_draws_scenery_dying_and_burning);
    RUN_NAMED(a_statue_is_painted_with_its_sides_stone_or_ice);
    RUN_NAMED(a_model_in_the_game_folder_is_found_without_a_data_folder);
    RUN_NAMED(a_unit_under_half_built_is_an_intangible_mass_in_3d);
    TEST_REPORT();
}
