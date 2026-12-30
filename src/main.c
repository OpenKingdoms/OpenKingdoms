/*
 * main.c -- TAK-RE entry point
 *
 * Command-line flags
 * ------------------
 *   --help, -h           Print this flag list and exit.
 *   --width <px>         Initial window width  (default 1280, min 320).
 *   --height <px>        Initial window height (default  720, min 240).
 *   --fullscreen         Start in fullscreen-desktop mode.
 *   --windowed           Start windowed (default).
 *   --sw-renderer        Force SDL_RENDERER_SOFTWARE instead of accelerated.
 *                        Useful for debugging or systems without a GPU driver.
 *   --no-vsync           Disable vsync (default: enabled).
 *   --skip-logo          Start on the menu without the logo clip.
 *   --scale <mode>       original: a battle draws one game pixel to one
 *                        screen pixel at the window's size, the way the
 *                        original does at any resolution (default).
 *                        fit: the 640x480 battle screen stretches over
 *                        the window. Remembered from the Visual options.
 *   --mission <file>     start a campaign mission straight away, as
 *                        takmission01_mt.ota (for captures).
 *   --pixel-perfect      Lock canvas->window scale to integer multiples.
 *                        Default: off. When off, the 640×480 UI canvas
 *                        scales continuously with bilinear filtering so
 *                        it fills the window as the user resizes. When
 *                        on, scale snaps to 1×, 2×, 3× etc. with nearest
 *                        filtering; this can leave large letterbox bars
 *                        at window sizes between integer multiples.
 *
 * At runtime, Alt+Enter toggles fullscreen regardless of startup mode.
 */

#include "tak_modset.h"
#include "tak_mod_fetch.h"
#include "tak_data_fingerprint.h"
#ifdef TAK_WEBGPU_GAME
#include "host.h"
#endif
#include "tak_platform.h"
#include "tak_paths.h"
#include "tak_settings.h"
#include "tak_keybinds.h"
#include "tak_gameloop.h"
#include "tak_game_speed.h"
#include "tak_memory.h"
#include "tak_hpi.h"
#include "tak_sound.h"
#include "tak_music.h"
#include "tak_soundclass.h"
#include "tak_game_sound.h"
#include "tak_ui.h"
#include "tak_main_menu.h"
#include "tak_battle_setup.h"
#include "tak_ingame.h"
#include "tak_view.h"
#include "tak_view3d.h"
#include "tak_ingame_menu.h"
#include "tak_options.h"
#include "tak_loading.h"
#include "tak_credits.h"
#include "tak_bink.h"
#include "tak_story.h"
#include "tak_multiplayer.h"
#include "tak_net_session.h"
#include "tak_net_match.h"
#include "tak_command_queue.h"
#include "tak_chat.h"
#include "tak_select_game.h"
#include "tak_world.h"
#include "tak_camera.h"
#include "tak_cursor.h"
#include "tak_crash.h"
#include "tak_perf_probe.h"
#include "tak_dataset.h"
#include "tak_util.h"
#include "tak_capture.h"
#include "tak_hud_layout.h"
#include "tak_replay_session.h"
#include "tak_unit.h"
#include "tak_web_stats.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

/* Tells the page which screen is up and, in the menu's 640x480 units,
 * where it may put its own plate: w 0 means nowhere. */
EM_JS(void, web_screen, (const char *id, int x, int y, int w, int h), {
    var s = UTF8ToString(id);
    document.documentElement.setAttribute('data-screen', s);
    if (Module['onScreen']) Module['onScreen'](s, x, y, w, h);
});
#endif

/* The page counts battles (tak_web_stats.h). A desktop build tells no
 * one. Only a battle that began in a match can end in a desync or a
 * lost connection. */
static int g_battle_in_match;

/* The battle being built is a resync of the one before, not a new one,
 * and the tick the one before had reached. */
static int g_resync_rebuild;
static uint32_t g_resync_from_tick;
/* Where the player was looking and what they had selected, by stable
 * id, which the rebuilt battle keeps. */
static int32_t g_resync_cam_x, g_resync_cam_y;
#define RESYNC_KEPT_SELECTION 64
static uint32_t g_resync_sel[RESYNC_KEPT_SELECTION];
static int g_resync_sel_n;

static void battle_began(void) {
    const GameWorld *w = World_Get();
    if (!w) return;
    TAK_NetClient *c = NetSession_Client();
    g_battle_in_match = c && (c->state == TAK_NC_LOADING || c->state == TAK_NC_PLAYING);
    WebStats_BattleBegan(&w->cfg, w->map_name, Units_LocalPlayer(), g_battle_in_match,
                         Replay_IsPlaying(),
                         TAK_ModSet_IsVanilla() ? NULL : TAK_ModSet_ActiveModName());
}

static void battle_ended(int restart) {
    const GameWorld *w = World_Get();
    WebStatsResult r;
    memset(&r, 0, sizeof r);
    if (w) {
        r.over = w->skirmish_game_over;
        r.local = w->skirmish_local_result;
        r.victory = w->mission_victory;
        r.defeat = w->mission_defeat;
        r.ticks = w->skirmish_elapsed_ticks + w->mission_elapsed_ticks;
    }
    const char *how = restart ? "restart" : NULL;
    TAK_NetClient *c = NetSession_Client();
    if (!how && g_battle_in_match) {
        if (c && c->pace.reason == TAK_PACE_DESYNC_HALT) how = "desync";
        else if (NetSession_State() == NET_SESSION_FAILED) how = "disconnect";
    }
    WebStats_BattleEnded(&r, how);
    g_battle_in_match = 0;
}

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif

#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

/* All state the per-frame loop iteration needs. Native builds drive
 * app_frame() from a while loop; Emscripten drives it from the
 * browser's requestAnimationFrame via emscripten_set_main_loop_arg
 * (the browser owns the loop — a blocking while() would hang the
 * tab). */
typedef struct AppState {
    TAK_Platform platform;
    Timer        timer;
    GameStateEnum state;
    int menu_initialized;
    int battle_setup_initialized;
    int options_initialized;
    int loading_initialized;
    int credits_initialized;
    int story_initialized;
    int multiplayer_initialized;
    int select_game_initialized;
    int ingame_initialized;
    int quit_requested;
} AppState;

static void print_help(const char *prog) {
    printf(
        "Usage: %s [flags]\n"
        "\n"
        "Display flags:\n"
        "  --width <px>        initial window width  (default 1280, min 320)\n"
        "  --height <px>       initial window height (default  720, min 240)\n"
        "  --fullscreen        start fullscreen-desktop (Alt+Enter to toggle)\n"
        "  --windowed          start windowed (default)\n"
        "  --sw-renderer       force SDL software renderer\n"
        "  --no-vsync          disable vsync (default: enabled)\n"
        "  --scale <mode>      original: one game pixel to one screen pixel in\n"
        "                      battle, the original's view at any window size\n"
        "                      (default). fit: the 640x480 battle screen\n"
        "                      stretched over the window\n"
        "  --pixel-perfect     snap canvas scale to integer multiples\n"
        "                      (default: continuous bilinear scaling)\n"
        "  --skirmish          skip the menus: start a skirmish with the\n"
        "                      default lineup on the first map (testing)\n"
        "  --multiplayer       open on Select Game rather than the menu\n"
        "  --campaign          open on the Book of Deeds rather than the menu\n"
        "  --mission <file>    start a campaign mission, as takmission01_mt.ota\n"
        "  --join <code>       open Select Game and join the game with this\n"
        "                      invite code once the server answers\n"
        "  --watch <code>      the same, to watch a game under way\n"
        "  --mods <id>         play with this mod set mounted over the game,\n"
        "                      remembered after the first run (vanilla for\n"
        "                      none, see --list-mods)\n"
        "  --mod-root <dir>    look for Mods/ and TAK Enhanced presets here\n"
        "                      rather than in the game folder\n"
        "  --list-mods         print the mod sets found and exit\n"
        "  --registry          list the mod registry the server offers (--relay)\n"
        "  --install-mod <id>  fetch a mod from the registry into the mod root\n"
        "  --remove-mod <id>   remove a mod the registry installed\n"
        "  --data-report       print the game data fingerprint, a line per\n"
        "                      file, and exit\n"
        "  --relay <url>       which server Select Game connects to, as\n"
        "                      ws://host:port/path. A browser defaults\n"
        "                      to the page own origin and needs none.\n"
        "  --game-dir <path>   the folder holding your copy of the game\n"
        "                      (remembered after the first run)\n"
        "  --data-dir <path>   keep saves, settings and progress in this\n"
        "                      folder rather than the usual one, for this\n"
        "                      run. portable.ini beside the game does the\n"
        "                      same every run, see the README\n"
        "  --perf-probe <name> run a performance scenario (ffa, crowd,\n"
        "                      build8, build1, big8) and print one line per 600\n"
        "                      sim ticks\n"
        "  --perf-ticks <n>    shorten that scenario to n sim ticks\n"
        "  --perf-scale <k>    repeat the scenario's map k by k times (1 or 2)\n"
        "  -pretendnoexpansion play an Iron Plague install as the base game\n"
        "  --skip-logo         start on the menu without the logo clip\n"
        "  --renderer <name>   the SDL render driver (default opengl on\n"
        "                      the desktop, which the 3D view needs)\n"
        "  --view3d            open every battle in the 3D view (V toggles)\n"
        "  --cam3d <x,z,yaw,pitch,dist>  the 3D camera start, map pixels\n"
        "                      and degrees, applied with --view3d\n"
        "  --reveal            play a --perf-probe scenario with the map\n"
        "                      revealed and line of sight off (captures)\n"
        "  --screenshot <bmp>  save the battle frame at the simulation tick\n"
        "                      --screenshot-tick names (default 300) and quit\n"
        "  --map <name>        with --skirmish, the map, by file or shown name;\n"
        "                      quote a name with spaces\n"
        "  --seed <n>          with --skirmish, the battle's seed\n"
        "  --los on|off        with --skirmish, line of sight on or off\n"
        "  --scout             with --skirmish and --screenshot, walk your\n"
        "                      monarch 34 cells toward the middle of the map\n"
        "                      and back, for comparing fog; never in a\n"
        "                      multiplayer match\n"
        "  --fog-dump <file>   with --screenshot, also write your fog: a byte\n"
        "                      a cell, row 0 north, 0 black, 1 dimmed, 2 clear\n"
        "                      (desktop: the browser keeps files in the page)\n"
        "  --help, -h          print this help and exit\n",
        prog ? prog : "tak-re");
}

static int g_start_skirmish = 0;   /* --skirmish */
/* --skip-logo: the original's -skiplogo (legacy:252020). */
static int g_skip_logo = 0;
/* --relay: where Select Game connects when the player has not said.
 * A link that carries one is how someone reaches a particular server
 * without typing an address, which is the point of a game you can open
 * in a browser. It is an argument and never a default compiled in, so
 * no address is written down in this repository. */
static const char *g_relay_address = NULL;
/* --game-dir: the folder holding the player's own copy. */
static const char *g_game_dir_arg = NULL;
/* --multiplayer: open on Select Game rather than the main menu, the
 * way --skirmish opens on the lobby. It is what lets a browser be
 * driven to the screen without clicking a canvas. */
static int g_start_multiplayer = 0;
/* --data-report: print the data fingerprint a file a line, and exit. */
static int g_data_report = 0;
/* --mods, --mod-root, --list-mods: which mod set is mounted over the
 * game, where mods are looked for, and a listing of what is there. */
static const char *g_mods_arg = NULL;
static const char *g_mod_root_arg = NULL;
static int g_list_mods = 0;
/* --registry, --install-mod, --remove-mod: one registry command, then exit. */
static const char *g_mod_command = NULL;
static const char *g_mod_command_id = NULL;
/* --campaign: open on the Book of Deeds, for the same reason. */
static int g_start_campaign = 0;
/* --mission: start one campaign mission, for captures. */
static const char *g_mission_arg = NULL;
/* --scale, --width and --height as given, ahead of the saved ones. */
static const char *g_scale_arg = NULL;
static int g_cli_size = 0;
static const char *g_perf_scenario = NULL;   /* --perf-probe */
static int g_perf_ticks = 0;                 /* --perf-ticks */
/* --view3d, --cam3d, --screenshot: the demo and capture switches. */
static int g_start_view3d = 0;
static const char *g_cam3d_arg = NULL;
static const char *g_screenshot_path = NULL;
static int g_screenshot_tick = 300;
/* --map, --seed, --los, --scout, --fog-dump: a fixed fog capture. */
static TAK_CaptureArgs g_capture;
static int g_capture_ready = 0;
/* What the process ends with: 3 when an automatic start could not begin. */
static int g_exit_code = 0;
static int g_ingame_frames = 0;

/* Populate cfg from command-line flags. Returns 1 if main should
 * continue, 0 if we should exit early (e.g. --help printed). */
/* No copy of the game found. The player has the files or does not, so
 * say where to put them. */
static void print_no_game_dir(void) {
    fprintf(stderr,
        "OpenKingdoms could not find Total Annihilation: Kingdoms.\n"
        "\n"
        "It needs the .hpi archives from your own copy of the game.\n"
        "Point it at the folder holding them, in any of these ways:\n"
        "\n"
        "  OpenKingdoms --game-dir \"<folder>\"\n"
        "  set TAK_GAME_DIR=<folder>     (export on macOS and Linux)\n"
        "  put a copy in a folder called \"game\" beside OpenKingdoms\n"
        "\n"
        "The folder is remembered after the first run.\n");
}

static int parse_cli(int argc, char **argv, TAK_DisplayConfig *cfg) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            print_help(argv[0]);
            return 0;
        } else if (strcmp(a, "--width") == 0 && i + 1 < argc) {
            cfg->window_w = atoi(argv[++i]);
            g_cli_size = 1;
        } else if (strcmp(a, "--height") == 0 && i + 1 < argc) {
            cfg->window_h = atoi(argv[++i]);
            g_cli_size = 1;
        } else if (strcmp(a, "--scale") == 0 && i + 1 < argc) {
            g_scale_arg = argv[++i];
            if (tak_stricmp(g_scale_arg, "original") != 0 &&
                tak_stricmp(g_scale_arg, "fit") != 0) {
                fprintf(stderr, "--scale takes original or fit, not \"%s\"\n",
                        g_scale_arg);
                return -1;
            }
        } else if (strcmp(a, "--mission") == 0 && i + 1 < argc) {
            g_mission_arg = argv[++i];
        } else if (strcmp(a, "--fullscreen") == 0) {
            cfg->fullscreen = 1;
        } else if (strcmp(a, "--windowed") == 0) {
            cfg->fullscreen = 0;
        } else if (strcmp(a, "--sw-renderer") == 0) {
            cfg->use_sw_renderer = 1;
        } else if (strcmp(a, "--no-vsync") == 0) {
            cfg->vsync = 0;
        } else if (strcmp(a, "--pixel-perfect") == 0) {
            cfg->pixel_perfect = 1;
        } else if (strcmp(a, "--skirmish") == 0) {
            g_start_skirmish = 1;
        } else if (strcmp(a, "--relay") == 0 && i + 1 < argc) {
            g_relay_address = argv[++i];
        } else if (strcmp(a, "--game-dir") == 0 && i + 1 < argc) {
            g_game_dir_arg = argv[++i];
        } else if (strcmp(a, "--data-dir") == 0 && i + 1 < argc) {
            Paths_SetDataDirArg(argv[++i]);
        } else if (strcmp(a, "--multiplayer") == 0) {
            g_start_multiplayer = 1;
        } else if (strcmp(a, "--mods") == 0 && i + 1 < argc) {
            g_mods_arg = argv[++i];
        } else if (strcmp(a, "--mod-root") == 0 && i + 1 < argc) {
            g_mod_root_arg = argv[++i];
        } else if (strcmp(a, "--list-mods") == 0) {
            g_list_mods = 1;
        } else if (strcmp(a, "--registry") == 0) {
            g_mod_command = "list";
        } else if ((strcmp(a, "--install-mod") == 0 || strcmp(a, "--remove-mod") == 0) && i + 1 < argc) {
            g_mod_command = a[2] == 'i' ? "install" : "remove";
            g_mod_command_id = argv[++i];
        } else if (strcmp(a, "--data-report") == 0) {
            g_data_report = 1;
        } else if (strcmp(a, "--join") == 0 && i + 1 < argc) {
            /* A join link: the lobby joins this game once it connects. */
            SelectGame_SetJoinCode(argv[++i]);
            g_start_multiplayer = 1;
        } else if (strcmp(a, "--watch") == 0 && i + 1 < argc) {
            SelectGame_SetWatchCode(argv[++i]);
            g_start_multiplayer = 1;
        } else if (strcmp(a, "--campaign") == 0) {
            g_start_campaign = 1;
        } else if (strcmp(a, "--skip-logo") == 0) {
            g_skip_logo = 1;
        } else if (strcmp(a, "--perf-probe") == 0 && i + 1 < argc) {
            g_perf_scenario = argv[++i];
        } else if (strcmp(a, "--perf-ticks") == 0 && i + 1 < argc) {
            g_perf_ticks = atoi(argv[++i]);
        } else if (strcmp(a, "--perf-scale") == 0 && i + 1 < argc) {
            PerfProbe_SetScale(atoi(argv[++i]));
        } else if (strcmp(a, "--renderer") == 0 && i + 1 < argc) {
            cfg->renderer_name = argv[++i];
        } else if (strcmp(a, "--view3d") == 0) {
            g_start_view3d = 1;
        } else if (strcmp(a, "--reveal") == 0) {
            PerfProbe_SetRevealed(1);
        } else if (strcmp(a, "--cam3d") == 0 && i + 1 < argc) {
            g_cam3d_arg = argv[++i];
        } else if (strcmp(a, "--screenshot") == 0 && i + 1 < argc) {
            g_screenshot_path = argv[++i];
            View_ClassicSetSimClock(1);
        } else if (strcmp(a, "--screenshot-tick") == 0 && i + 1 < argc) {
            g_screenshot_tick = atoi(argv[++i]);
        } else if (strcmp(a, "--map") == 0 || strcmp(a, "--seed") == 0 ||
                   strcmp(a, "--los") == 0 || strcmp(a, "--scout") == 0 ||
                   strcmp(a, "--fog-dump") == 0) {
            if (!g_capture_ready) { Capture_ArgsInit(&g_capture); g_capture_ready = 1; }
            char why[160];
            if (Capture_TakeArg(&g_capture, argc, argv, &i, why, sizeof why) < 0) {
                fprintf(stderr, "%s\n", why);
                return -1;
            }
        } else if ((a[0] == '-' || a[0] == '/') &&
                   tak_stricmp(a + (a[1] == '-' ? 2 : 1),
                               "pretendnoexpansion") == 0) {
            /* Taken after '-' or '/' (legacy:251988-251990). */
            TAK_DataSet_SetPretendNoExpansion(1);
        } else {
            fprintf(stderr, "Unknown flag: %s (use --help for list)\n", a);
        }
    }
    if (g_capture_ready) {
        char why[160];
        if (Capture_Check(&g_capture, g_start_skirmish, g_screenshot_path != NULL,
                          why, sizeof why) != 0) {
            fprintf(stderr, "%s\n", why);
            return -1;
        }
    }
    if (g_perf_scenario) {
        if (PerfProbe_Select(g_perf_scenario) != 0) {
            fprintf(stderr, "Unknown perf probe scenario: %s (ffa, crowd)\n",
                    g_perf_scenario);
            return 0;
        }
        PerfProbe_SetTicks(g_perf_ticks);
        /* Frame time is the work, not the wait for the display. */
        cfg->vsync = 0;
    }
    if (cfg->window_w < 320) cfg->window_w = 320;
    if (cfg->window_h < 240) cfg->window_h = 240;
    return 1;
}

/* One frame of the game: update subsystems, run the active screen's
 * tick, present. Shared verbatim between the native while-loop and the
 * browser's requestAnimationFrame callback. */
static double perf_now_ms(void) {
    return (double)SDL_GetPerformanceCounter() * 1000.0 /
           (double)SDL_GetPerformanceFrequency();
}

/* The frame as drawn so far, read back from the renderer before it is
 * presented, for the demo captures. */
static void save_screenshot(TAK_Platform *plat, const char *path) {
    SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormat(0, plat->window_w,
        plat->window_h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!shot) return;
    /* The HUD canvas goes on at present time, so lay it on first. */
#ifdef TAK_WEBGPU_GAME
    if (!WgHost_HasCanvas() && plat->canvas_tex)
        SDL_RenderCopy(plat->renderer, plat->canvas_tex, NULL, NULL);
    if (WgHost_Capture(shot) == 0) {
#else
    if (plat->canvas_tex) SDL_RenderCopy(plat->renderer, plat->canvas_tex, NULL, NULL);
    if (SDL_RenderReadPixels(plat->renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             shot->pixels, shot->pitch) == 0) {
#endif
        if (SDL_SaveBMP(shot, path) == 0)
            fprintf(stderr, "Screenshot: %s\n", path);
        else
            fprintf(stderr, "Screenshot failed: %s\n", SDL_GetError());
    } else {
        fprintf(stderr, "Screenshot read failed: %s\n", SDL_GetError());
    }
    SDL_FreeSurface(shot);
}

static void app_frame(AppState *app) {
    double frame_t0 = PerfProbe_Active() ? perf_now_ms() : 0.0;
    /* The battle runs at the player's chosen speed, every other screen
     * at normal. Speed scales the wall time going into the simulation
     * accumulator and nothing else, so a tick keeps its length and its
     * content and the menus keep their own pace. */
    /* A replay played outside the battle and its loading screen is one
     * that was left, whichever way it was left. */
    if (app->state != GAMESTATE_IN_GAME && app->state != GAMESTATE_GAME_LOADING)
        Replay_Stop();
    double rate = 1.0;
    if (app->state == GAMESTATE_IN_GAME)
        rate = Replay_IsPlaying() ? Replay_Rate() : GameSpeed_Multiplier();
    Timer_SetSpeed(&app->timer, rate);
    Timer_Update(&app->timer);
    TAK_Sound_Update();
    TAK_Music_Update();
    Cursor_Tick();
    TAK_Platform_FrameBegin(&app->platform);
    /* Every screen but the battle draws on the 640x480 canvas. The
     * battle sizes its own, since the Original scale makes it the
     * window. */
    if (app->state != GAMESTATE_IN_GAME)
        UI_SetCanvasSize(&app->platform, HUD_AUTHORED_W, HUD_AUTHORED_H);

    switch(app->state) {
        case GAMESTATE_QUIT:
            app->quit_requested = 1;
            break;

        case GAMESTATE_MENU: {
            if (!app->menu_initialized) {
                if (MainMenu_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize main menu\n");
                    app->quit_requested = 1;
                    break;
                }
                app->menu_initialized = 1;
            }
            int next_state = MainMenu_Tick(&app->platform, (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_MENU) {
                MainMenu_Shutdown();
                app->menu_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_BATTLE_SETUP: {
            if (!app->battle_setup_initialized) {
                if (BattleSetup_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize battle setup — returning to menu\n");
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->battle_setup_initialized = 1;
            }
            int next_state = BattleSetup_Tick(&app->platform, (float)app->timer.frame_dt);
            /* An automatic start that could not begin quits with a
             * failing code rather than wait in the lobby. A page that
             * quit would stop dead, so the browser stays in the lobby. */
#ifndef __EMSCRIPTEN__
            if (g_start_skirmish && BattleSetup_AutoStartFailed()) {
                g_exit_code = 3;
                app->quit_requested = 1;
            }
#endif
            if (next_state != GAMESTATE_BATTLE_SETUP) {
                BattleSetup_Shutdown();
                app->battle_setup_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_OPTIONS: {
            if (!app->options_initialized) {
                if (Options_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize options — returning to menu\n");
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->options_initialized = 1;
            }
            int next_state = Options_Tick(&app->platform, (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_OPTIONS) {
                Options_Shutdown();
                app->options_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_CREDITS: {
            if (!app->credits_initialized) {
                if (Credits_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize credits, moving on\n");
                    app->state = Credits_ReturnState();
                    break;
                }
                app->credits_initialized = 1;
            }
            int next_state = Credits_Tick(&app->platform, (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_CREDITS) {
                Credits_Shutdown();
                app->credits_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_GAME_LOADING: {
            if (!app->loading_initialized) {
                if (Loading_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize loading — returning to menu\n");
                    WebStats_Error("the battle could not load");
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->loading_initialized = 1;
            }
            /* Loading_Tick is now the sole driver of progress. It
             * advances its internal state machine one phase per call
             * and flips to IN_GAME when the final phase (LS_DONE) is
             * reached. No wall-clock ramp, no external SetProgress. */
            int next_state = Loading_Tick(&app->platform, (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_GAME_LOADING) {
                Loading_Shutdown();
                app->loading_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_CAMPAIGN: {
            if (!app->story_initialized) {
                if (Story_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize Story — back to menu\n");
                    WebStats_Error("the campaign screen could not open");
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->story_initialized = 1;
            }
            int next_state = Story_Tick(&app->platform, (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_CAMPAIGN) {
                Story_Shutdown();
                app->story_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_SELECT_GAME: {
            if (!app->select_game_initialized) {
                if (SelectGame_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize Select Game, back to menu\n");
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->select_game_initialized = 1;
            }
            int next_state = SelectGame_Tick(&app->platform,
                                             (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_SELECT_GAME) {
                SelectGame_Shutdown();
                app->select_game_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_MULTIPLAYER: {
            if (!app->multiplayer_initialized) {
                if (Multiplayer_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize Multiplayer — back to menu\n");
                    WebStats_Error("the multiplayer screen could not open");
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->multiplayer_initialized = 1;
            }
            int next_state = Multiplayer_Tick(&app->platform, (float)app->timer.frame_dt);
            if (next_state != GAMESTATE_MULTIPLAYER) {
                Multiplayer_Shutdown();
                app->multiplayer_initialized = 0;
                app->state = next_state;
            }
            break;
        }

        case GAMESTATE_IN_GAME: {
            if (!app->ingame_initialized) {
                if (InGame_Init(&app->platform) != 0) {
                    fprintf(stderr, "Failed to initialize in-game — back to menu\n");
                    WebStats_Error("the battle could not start");
                    World_End(&app->platform);
                    app->state = GAMESTATE_MENU;
                    break;
                }
                app->ingame_initialized = 1;
                /* Every skirmish and match is recorded from its first
                 * tick, beside the saved games. */
                Replay_RecordBattle();
                if (g_resync_rebuild) {
                    g_resync_rebuild = 0;
                    InGame_SetRejoining(g_resync_from_tick);
                    GameWorld *rw = World_Get();
                    if (rw) { rw->cam_x = g_resync_cam_x; rw->cam_y = g_resync_cam_y; }
                    int kept = 0;
                    for (int i = 0; i < g_resync_sel_n; i++) {
                        int h = Units_FindByStableId(g_resync_sel[i]);
                        if (h < 0) continue;
                        if (!kept++) Units_SelectSingle(h);
                        else Units_SelectAdd(h);
                    }
                    g_resync_sel_n = 0;
                    Chat_Push(MP_RebuiltFromSnapshot()
                              ? "The battle went out of step and was set right from another player's game."
                              : "The battle went out of step and is rebuilt from the server's record.",
                              CHAT_TYPE_NOTICE, CHAT_OWNER_SYSTEM, SDL_GetTicks());
                } else {
                    battle_began();
                }
            }
            int next_state = InGame_Tick(&app->platform, &app->timer);
            g_ingame_frames++;
            if (g_cam3d_arg && g_ingame_frames >= 2 && InGame_IsView3D()) {
                /* Held every frame after the first 3D frame has drawn, so
                 * a hand on the keys cannot move a capture. */
                Camera3D *cam = View3D_Camera();
                float x = 0, z = 0, yaw = 0, pitch = 60, dist = 1000;
                if (sscanf(g_cam3d_arg, "%f,%f,%f,%f,%f", &x, &z, &yaw, &pitch, &dist) == 5) {
                    /* A negative x keeps the target the battle chose. */
                    if (x >= 0.0f) { cam->target_x = x; cam->target_z = z; }
                    cam->yaw = yaw * 3.14159265f / 180.0f;
                    cam->pitch = pitch * 3.14159265f / 180.0f;
                    cam->dist = dist;
                }
            }
            const GameWorld *shot_world = World_Get();
            if (g_capture.scout && shot_world)
                (void)Capture_ScoutTick(World_Get(),
                    shot_world->skirmish_elapsed_ticks + shot_world->mission_elapsed_ticks,
                    (uint32_t)g_screenshot_tick / 2);
            if (g_screenshot_path && shot_world &&
                shot_world->skirmish_elapsed_ticks + shot_world->mission_elapsed_ticks
                    >= g_screenshot_tick) {
                save_screenshot(&app->platform, g_screenshot_path);
                if (g_capture.fog_dump) {
                    if (Capture_WriteFog(World_Get(), g_capture.fog_dump) == 0)
                        fprintf(stderr, "Fog dump: %s\n", g_capture.fog_dump);
                    else
                        fprintf(stderr, "Fog dump failed: %s\n", g_capture.fog_dump);
                }
                app->quit_requested = 1;
            }
            if (next_state != GAMESTATE_IN_GAME && InGame_TakeResync()) {
                /* A resync: the match goes on, so it is not left. The
                 * world is built again and the log replays into it. */
                g_resync_from_tick = TAK_CmdQueue_Tick();
                if (World_Get()) {
                    g_resync_cam_x = World_Get()->cam_x;
                    g_resync_cam_y = World_Get()->cam_y;
                }
                {
                    int n = 0, live = 0;
                    const int *sel = Units_GetSelection(&n);
                    const Unit *units = Units_GetActive(&live);
                    g_resync_sel_n = 0;
                    for (int i = 0; i < n && g_resync_sel_n < RESYNC_KEPT_SELECTION; i++)
                        if (sel[i] >= 0 && sel[i] < live)
                            g_resync_sel[g_resync_sel_n++] = units[sel[i]].stable_id;
                }
                TAK_Match_End();
                InGame_Shutdown();
                World_End(&app->platform);
                app->ingame_initialized = 0;
                g_resync_rebuild = 1;
                app->state = MP_RebuildMatchWorld(&app->platform) == 0
                           ? GAMESTATE_GAME_LOADING : GAMESTATE_MENU;
            } else if (next_state != GAMESTATE_IN_GAME && InGame_TakeReconnect()) {
                /* The link went. The match is not left, so the relay
                 * hands it back to Select Game's new connection. */
                battle_ended(0);
                TAK_Match_End();
                InGame_Shutdown();
                World_End(&app->platform);
                app->ingame_initialized = 0;
                app->state = GAMESTATE_SELECT_GAME;
            } else if (next_state != GAMESTATE_IN_GAME) {
                BattleConfig again;
                char again_map[96], again_kingdom[32];
                int restart = InGameMenu_TakeRestart(&again,
                                                     again_map, sizeof(again_map),
                                                     again_kingdom, sizeof(again_kingdom));
                battle_ended(restart);
                InGame_Shutdown();
                Capture_ScoutReset();
                /* Release the loaded map before leaving — next Play
                 * click will World_BeginLoad() a fresh world. */
                World_End(&app->platform);
                app->ingame_initialized = 0;
                app->state = next_state;
                /* Restart plays the same battle again (legacy:156329-156336),
                 * and Load Game arrives here as the same handoff. */
                if (restart && World_BeginLoad(&app->platform, &again,
                                               again_map, again_kingdom) == 0) {
                    /* Only the load raises this, never the restart: this
                     * path serves both, and a restart has to spawn. */
                    if (Loading_HasPendingSave()) {
                        World_SetRestoring(1);
                        WebStats_Starting("load", "battle");
                    }
                    app->state = GAMESTATE_GAME_LOADING;
                }
                /* F1's Restart during a replay plays it again. */
                if (!restart && Replay_TakeRestart(&app->platform) == 0)
                    app->state = GAMESTATE_GAME_LOADING;
            }
            break;
        }
    }

    TAK_Platform_Present(&app->platform);

    /* On the way back into a match the page must not reload for a newer
     * deploy, whose engine could not rejoin it, so it is not Select Game. */
    int rejoining = app->state == GAMESTATE_SELECT_GAME &&
                    Settings_GetStr("RejoinMatch", "")[0];
    const char *name =
        rejoining                             ? "Rejoining"      :
        app->state == GAMESTATE_MENU          ? "Main Menu"      :
        app->state == GAMESTATE_BATTLE_SETUP  ? "Skirmish Lobby" :
        app->state == GAMESTATE_GAME_LOADING  ? "Loading"        :
        app->state == GAMESTATE_IN_GAME       ? "In Game"        :
        app->state == GAMESTATE_OPTIONS       ? "Options"        :
        app->state == GAMESTATE_CREDITS       ? "Credits"        :
        app->state == GAMESTATE_CAMPAIGN      ? "Campaign"       :
        app->state == GAMESTATE_MULTIPLAYER   ? "Multiplayer"    :
        app->state == GAMESTATE_SELECT_GAME   ? "Select Game"    :
        app->state == GAMESTATE_QUIT          ? "Exiting"        :
                                                "Unknown";
    /* The title names the screen and changes only when the screen
     * does. It used to carry a frame rate and was set every frame. */
    static const char *shown;
    if (name != shown) {
        char title[128];
#ifdef TAK_WEBGPU_GAME
        const char *backend = "WebGPU";
#elif defined(__EMSCRIPTEN__)
        const char *backend = EM_ASM_INT({
            return !!Module['canvas'].getContext('webgl2');
        }) ? "WebGL 2" : "WebGL";
#else
        SDL_RendererInfo info;
        const char *backend = "SDL";
        if (SDL_GetRendererInfo(app->platform.renderer, &info) == 0 && info.name)
            backend = !strcmp(info.name, "opengl") ? "OpenGL" : info.name;
#endif
        const char *fallback = "";
#if defined(__EMSCRIPTEN__) && !defined(TAK_WEBGPU_GAME)
        if (EM_ASM_INT({ return new URLSearchParams(location.search).has('gpuFallback'); }))
            fallback = " fallback";
#elif !defined(TAK_WEBGPU_GAME)
        if (getenv("TAK_GL_FALLBACK")) fallback = " fallback";
#endif
        snprintf(title, sizeof(title), "OpenKingdoms | %s%s | %s", backend, fallback, name);
        if (!shown) fprintf(stderr, "Active renderer: %s%s\n", backend, fallback);
        SDL_SetWindowTitle(app->platform.window, title);
        shown = name;
#ifdef __EMSCRIPTEN__
        if (app->state == GAMESTATE_MENU) {
            SDL_Rect room = MainMenu_PlateRoom();
            web_screen("menu", room.x, room.y, room.w, room.h);
        } else {
            web_screen(name, 0, 0, 0, 0);
        }
#endif
    }

    if (PerfProbe_Active()) PerfProbe_EndFrame(perf_now_ms() - frame_t0);
    if (PerfProbe_Finished()) {
        if (g_perf_scenario && g_start_view3d && !PerfProbe_Only3D()) {
            fprintf(stderr, "perf-probe: requested 3D, missing or mixed 3D frames\n");
            g_exit_code = 3;
        }
        app->quit_requested = 1;
    }
}

#ifdef __EMSCRIPTEN__
/* Browser frame callback: pump events, run one frame, cancel the loop
 * on quit (the tab reclaims resources; no explicit teardown). */
static int g_web_loop_running;
static double g_web_frame_end_ms;   /* when the last frame finished */

static void em_frame(void *arg) {
    AppState *app = (AppState *)arg;
    if (app->quit_requested || !TAK_Platform_PumpEvents(&app->platform)) {
        g_web_loop_running = 0;
        emscripten_cancel_main_loop();
        return;
    }
    app_frame(app);
    g_web_frame_end_ms = emscripten_get_now();
}
#endif

/* App state must outlive main() under Emscripten (main returns while
 * the browser keeps calling em_frame). */
static AppState g_app;

#ifdef __EMSCRIPTEN__
/* A hidden or covered window gets no animation frames, and a player
 * silent for 5 s stops the match for everyone. Online, a worker's clock,
 * which the browser does not hold back, runs a frame whenever they stop. */
EMSCRIPTEN_KEEPALIVE
void TAK_WebFrameWatch(void) {
    if (!g_web_loop_running || NetSession_State() == NET_SESSION_OFF) return;
    if (emscripten_get_now() - g_web_frame_end_ms <= 50.0) return;
    InGame_SetFramesStalled(1);
    em_frame(&g_app);
    InGame_SetFramesStalled(0);
}

EM_JS(void, web_frame_watch, (void), {
    if (typeof Worker === 'undefined') return;
    try {
        var src = 'onmessage = function () { setTimeout(function () { postMessage(0); }, 10); };';
        var clock = new Worker(URL.createObjectURL(new Blob([src], { type: 'text/javascript' })));
        clock.onmessage = function () { _TAK_WebFrameWatch(); clock.postMessage(0); };
        clock.postMessage(0);
    } catch (e) {}
});
#endif

/* The mod set to mount over the game: --mods, or the one played last.
 * Returns 1 when main should stop, for --list-mods. */
static int apply_mod_set(const char *game_dir) {
    const char *root = g_mod_root_arg ? g_mod_root_arg : game_dir;
    TAK_ModSet_SetRoot(root);
    if (g_mod_command) {
        const char *address = g_relay_address ? g_relay_address : Settings_GetStr("ServerAddress", "");
        exit(ModFetch_Command(g_mod_command, g_mod_command_id, address, root));
    }
    TAK_ModSet *sets = (TAK_ModSet *)tak_malloc(sizeof(TAK_ModSet) * TAK_MODSET_MAX);
    if (!sets) return 0;
    int n = TAK_ModSet_Scan(root, sets, TAK_MODSET_MAX);
    if (g_list_mods) {
        for (int i = 0; i < n; i++) {
            printf("%-24s %s%s%s (%s, %d)\n", sets[i].id, sets[i].name,
                   sets[i].version[0] ? " " : "", sets[i].version, sets[i].kind,
                   sets[i].count);
        }
        tak_free(sets);
        return 1;
    }
    const char *want = g_mods_arg ? g_mods_arg : Settings_GetStr("ModSet", "vanilla");
    const TAK_ModSet *set = TAK_ModSet_Find(sets, n, want ? want : "vanilla");
    if (!set) {
        fprintf(stderr, "Mods: no mod set '%s' under %s, playing the game itself\n",
                want ? want : "", root);
        set = &sets[0];
    }
    if (g_mods_arg && strcmp(Settings_GetStr("ModSet", ""), set->id) != 0) {
        Settings_SetStr("ModSet", set->id);
        Settings_Save();
    }
    const char *paths[TAK_MODSET_PATHS];
    for (int i = 0; i < set->count; i++) paths[i] = set->path[i];
    VFS_SetModArchives(paths, set->count);
    TAK_ModSet_SetActive(set->count > 0 ? set : NULL);
    TAK_ModSet_SetInstalled(sets, n);
    if (set->count > 0) {
        fprintf(stderr, "Mods: %s, %d archive(s) and folder(s)%s\n",
                TAK_ModSet_ActiveName(), set->count,
                set->missing ? ", some of its files are missing" : "");
    }
    tak_free(sets);
    return 0;
}

/* The Options pages keep a level in percent; the mixers count to 127. */
static int saved_level(const char *key) {
    int pct = Settings_GetInt(key, 50);
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    return (pct * 127 + 50) / 100;
}

int main(int argc, char *argv[]) {
    /* Parse args before touching VFS or SDL so --help doesn't pay the
     * cost of loading HPI archives. */
    TAK_DisplayConfig cfg = TAK_DisplayConfig_Default();
    /* 0 is --help and the like, -1 a flag with a bad value. */
    int parsed = parse_cli(argc, argv, &cfg);
    if (parsed <= 0) return parsed < 0 ? 2 : 0;

    TAK_Crash_Install();
    tak_mem_init();
    FILE *had_options = fopen(Settings_FilePath(), "r");
    if (had_options) fclose(had_options);
    Settings_Load();
    Keybinds_Init();
    Camera_ResetDefaults();

    /* The scale and resolution the Visual options last kept, unless the
     * command line names them. Options kept before the setting existed
     * keep the stretched battle, and a new install starts on Original
     * and says so in its file, so the next start reads the same. */
    const char *saved_scale = Settings_GetStr(TAK_SETTING_SCALE, "");
    HUD_ScaleMode start_scale = HUD_ScaleModeForSettings(saved_scale, had_options != NULL);
    if (!saved_scale[0]) {
        Settings_SetStr(TAK_SETTING_SCALE, HUD_ScaleModeName(start_scale));
        Settings_Save();
    }
    cfg.scale_mode = g_scale_arg ? HUD_ScaleModeFromName(g_scale_arg) : start_scale;
    cfg.pixel_size = Settings_GetInt(TAK_SETTING_PIXEL_SIZE, 0);
    if (!g_cli_size && cfg.scale_mode == HUD_SCALE_ORIGINAL) {
        int sw = Settings_GetInt(TAK_SETTING_SCREEN_W, 0);
        int sh = Settings_GetInt(TAK_SETTING_SCREEN_H, 0);
        if (sw >= HUD_AUTHORED_W && sh >= HUD_AUTHORED_H) {
            cfg.window_w = sw;
            cfg.window_h = sh;
            cfg.hold_size = 1;
        }
    }

    /* The player's own copy, found at run time: a shipped binary cannot
     * carry the path its build machine used. */
    char game_dir[1024];
#ifdef __EMSCRIPTEN__
    snprintf(game_dir, sizeof(game_dir), "%s", TAK_GAME_DIR);
#else
    if (Paths_ResolveGameDir(g_game_dir_arg, game_dir, sizeof(game_dir)) != 0) {
        print_no_game_dir();
        tak_mem_shutdown();
        return 1;
    }
    printf("Game directory: %s\n", game_dir);
    printf("Saves and settings: %s\n", Paths_PrefDir());
    Paths_SetGameDir(game_dir);
    if (strcmp(Settings_GetStr(TAK_SETTING_GAME_DIR, ""), game_dir) != 0) {
        Settings_SetStr(TAK_SETTING_GAME_DIR, game_dir);
        Settings_Save();
    }
#endif

    /* A build with no loose data directory configured passes none,
     * rather than a path on the machine that built it. */
    const char *data_dir = TAK_DATA_DIR[0] ? TAK_DATA_DIR : NULL;
    if (apply_mod_set(game_dir)) {
        tak_mem_shutdown();
        return 0;
    }
    /* Maps other players sent, beside the game's own map packs. */
    VFS_SetReceivedMapDir(Paths_ReceivedMapDir());
    if (VFS_Init(game_dir, data_dir) != 0) {
        fprintf(stderr, "Failed to initialize VFS\n");
        tak_mem_shutdown();
        return 1;
    }
    if (g_data_report) {
        int rc = TAK_DataFingerprint_Report(stdout);
        VFS_Shutdown();
        tak_mem_shutdown();
        return rc == 0 ? 0 : 1;
    }

    /* Initialize sound system (non-fatal — game works without audio) */
    if (TAK_Sound_Init() != 0) {
        fprintf(stderr, "Warning: sound system unavailable\n");
    } else {
        TAK_Sound_SetMasterVolume(saved_level("SoundVolume"));
        TAK_Sound_SetEnabled(Settings_GetInt("SoundOn", 1));
        GameSound_SetUnitVoicesOn(Settings_GetInt("UnitSounds", 1));
    }

    /* Initialize music streaming (non-fatal — scans Music/ for tracks) */
    if (TAK_Music_Init(game_dir) != 0) {
        fprintf(stderr, "Warning: music system unavailable\n");
    } else {
        /* What the pages were left showing, the way the in-game view
         * restores its own boxes. */
        TAK_Music_SetVolume(saved_level("MusicVolume"));
        TAK_Music_SetMode(Settings_GetInt("MusicOn", 1) ? TAK_MUSIC_SEQUENTIAL
                                                        : TAK_MUSIC_OFF);
        TAK_Music_UseInterfaceList();
    }

    /* Load sound class definitions from gamedata/soundclasses/ TDFs.
     * Non-fatal — unit sounds just won't play if this fails. */
    SoundClass_LoadAll();

    /* Game-level sound dispatcher (caches loaded WAVs, bridges events
     * to the sound API). */
    GameSound_Init();

    memset(&g_app, 0, sizeof(g_app));
    g_app.state = GAMESTATE_MENU;
    /* The argument wins over the default, which in a browser is the
     * page's own origin. */
    NetSession_SetPreferredAddress(g_relay_address);
    if (g_start_skirmish) {
        g_app.state = GAMESTATE_BATTLE_SETUP;
        BattleSetup_SetAutoStart(g_capture.map, g_capture.has_seed, g_capture.seed,
                                 g_capture_ready ? g_capture.los : -1);
        BattleSetup_RequestAutoStart();
    }
    /* A match this machine was in when it last stopped, and did not
     * leave: Select Game reconnects and the server hands it back. */
    if (Settings_GetStr("RejoinMatch", "")[0]) g_start_multiplayer = 1;
    /* A mod fetched from the lobby is mounted now, so its game is joined. */
    if (Settings_GetStr(MODFETCH_JOIN_SETTING, "")[0]) {
        if (!SelectGame_JoinCode()[0]) SelectGame_SetJoinCode(Settings_GetStr(MODFETCH_JOIN_SETTING, ""));
        Settings_SetStr(MODFETCH_JOIN_SETTING, "");
        Settings_Save();
        g_start_multiplayer = 1;
    }
    if (g_start_multiplayer) g_app.state = GAMESTATE_SELECT_GAME;
    if (g_start_campaign || g_mission_arg) g_app.state = GAMESTATE_CAMPAIGN;
    /* The logo plays before the menu (legacy:241882). An install
     * without it goes straight there. */
    if (g_app.state == GAMESTATE_MENU && !g_skip_logo && !PerfProbe_Active() &&
        BinkPlayer_ClipExists("Movies/logo.bik")) {
        Credits_Request("Movies/logo.bik", GAMESTATE_MENU);
        g_app.state = GAMESTATE_CREDITS;
    }

    int platform_status = TAK_Platform_Init(&g_app.platform, &cfg);
    if (platform_status != 0) {
        fprintf(stderr, "Failed to initialize platform\n");
        VFS_Shutdown();
        tak_mem_shutdown();
        /* Paired native launcher may retry only this failure on OpenGL. */
        if (platform_status == TAK_GPU_UNAVAILABLE) return 78;
        return 1;
    }

    Timer_Init(&g_app.timer);

    /* Shared 640x480 offscreen compositing surface for every screen. */
    if (UI_Init() != 0) {
        fprintf(stderr, "Failed to initialize UI\n");
        TAK_Platform_Shutdown(&g_app.platform);
        VFS_Shutdown();
        tak_mem_shutdown();
        return 1;
    }

    /* Load custom cursors from cursors.gaf. Non-fatal — falls back to
       the default OS cursor if the GAF is missing or corrupt. */
    if (Cursor_Init() != 0) {
        fprintf(stderr, "Warning: custom cursors unavailable, using OS default\n");
    }

    InGame_RequestView3D(g_start_view3d);

    /* --mission goes straight to loading. A capture has no use for the
     * mission's clips, so they are not played and the request is
     * dropped. */
    if (g_mission_arg) {
        int next = Story_StartMissionFile(&g_app.platform, g_mission_arg);
        g_app.state = next == GAMESTATE_CREDITS ? GAMESTATE_GAME_LOADING : next;
        Credits_Request(NULL, GAMESTATE_MENU);
    }

    /* --perf-probe owns the battle: build it here and go straight
     * to loading, so every run plays the same scenario. */
    if (PerfProbe_Active()) {
        if (PerfProbe_BeginWorld(&g_app.platform) == 0) {
            g_app.state = GAMESTATE_GAME_LOADING;
        } else {
            g_app.quit_requested = 1;
        }
    }

#ifdef __EMSCRIPTEN__
    /* fps=0 → drive from requestAnimationFrame; simulate_infinite_loop
     * so main() unwinds here and the browser owns the loop. */
    g_web_loop_running = 1;
    g_web_frame_end_ms = emscripten_get_now();
    web_frame_watch();
    emscripten_set_main_loop_arg(em_frame, &g_app, 0, 1);
#else
    while (!g_app.quit_requested && TAK_Platform_PumpEvents(&g_app.platform)) {
        app_frame(&g_app);
    }
#endif

    if (g_app.menu_initialized)          MainMenu_Shutdown();
    if (g_app.battle_setup_initialized)  BattleSetup_Shutdown();
    if (g_app.options_initialized)       Options_Shutdown();
    if (g_app.loading_initialized)       Loading_Shutdown();
    if (g_app.credits_initialized)       Credits_Shutdown();
    if (g_app.story_initialized)         Story_Shutdown();
    if (g_app.multiplayer_initialized)   Multiplayer_Shutdown();
    if (g_app.ingame_initialized)        InGame_Shutdown();

    /* World_End has to run before TAK_Platform_Shutdown — it releases
     * terrain-grid GPU textures and the minimap texture via the
     * renderer, which TAK_Platform_Shutdown destroys. Running in the
     * wrong order left the SDL_Textures as stale handles and
     * SDL_DestroyTexture crashed post-SDL_Quit. */
    World_End(&g_app.platform);
    Cursor_Shutdown();
    UI_Shutdown();
    TAK_Platform_Shutdown(&g_app.platform);
    GameSound_Shutdown();
    SoundClass_FreeAll();
    TAK_Music_Shutdown();
    TAK_Sound_Shutdown();
    VFS_Shutdown();
    tak_mem_shutdown();

    return g_exit_code;
}
