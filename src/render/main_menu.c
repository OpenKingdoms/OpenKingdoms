/*
 * main_menu.c -- Main menu screen implementation (GAMESTATE_MENU)
 *
 * Loads and renders the TAK Kingdoms main menu using assets defined
 * in mainmenu.gui. Each sprite loads its own palette from a matching
 * .pcx file alongside the GAF.
 *
 * Layout (from mainmenu.gui, 640x480 coordinates):
 *   Background:  mainscreen.gaf "MainBG" at (0,0)
 *   Skirmish:    singlemachine.gaf at (40,192) 149x188
 *   Story:       bodgirl.gaf at (242,202) 148x192
 *   Multiplayer: multiknight.gaf at (419,136) 161x243
 *   Options:     mainscreen.gaf "OptionsButton" at (524,406) 58x56
 *   Exit:        mainscreen.gaf "ExitButton" at (68,407) 39x51
 *   Replays:     a line of text of our own beside Exit, on the version
 *                line's row, which opens the load dialog over replays
 *
 * Character doors: the original's button keeps eight states and rests
 * in 2 (legacy:147778). Entering plays clip 5, which hands over to
 * clip 6, looping while the cursor stays; leaving plays clip 7 back
 * to rest (legacy:148022-148076). Clip n is Movies/Gui/<name>n.bik.
 * At rest a door shows clip 4's still, as the original does on screen,
 * except the snort, which leaves the page's K showing.
 * Without the clips a door shows sheet entry 0 at rest and entry 6
 * while hovered. All four clips are opened when the menu opens.
 */

#include "tak_modset.h"
#include "tak_options.h"
#include "tak_build_stamp.h"
#include "tak_main_menu.h"
#include "tak_credits.h"
#include "tak_gameloop.h"
#include "tak_gaf.h"
#include "tak_palette.h"
#include "tak_blit.h"
#include "tak_bink.h"
#include "tak_font.h"
#include "tak_ui.h"
#include "tak_hpi.h"
#include "tak_memory.h"
#include "tak_message_box.h"
#include "tak_paths.h"
#include "tak_replay_session.h"
#include "tak_save_browser.h"
#include "tak_web_stats.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BINK_CLIPS_PER_CHAR 4

/* ── Button definitions from mainmenu.gui ───────────────────────── */

/* A press the next frame takes as a click, for tests. 0 for none. */
static int s_debug_press;

typedef enum {
    MENUBTN_SKIRMISH = 0,
    MENUBTN_STORY,
    MENUBTN_MULTI,
    MENUBTN_CREDITS,   /* snort — top-left, plays Credits.bik on click */
    MENUBTN_OPTIONS,
    MENUBTN_EXIT,
    MENUBTN_REPLAYS,   /* ours, not the original's */
    MENUBTN_COUNT
} MenuButtonID;

#define MENU_NUM_CHARACTERS 4   /* skirmish, story, multi, credits */

static const SDL_Rect button_rects[MENUBTN_COUNT] = {
    { 40, 192, 149, 188 },   /* PlayComputer (skirmish) */
    { 242, 202, 148, 192 },  /* PlayStory */
    { 419, 136, 161, 243 },  /* PlayPlayer (multiplayer) */
    { 67,  20, 143, 156 },   /* Credits (snort) — mainmenu.gui line 148 */
    { 524, 406, 58,  56 },   /* Options */
    { 68,  407, 39,  51 },   /* Exit */
    { 114, 407, 70,  26 },   /* Replays, the text on the version line's row */
};

/* Tighter per-character hit-rect (and draw-anchor) from the legacy menu
 * setup at the legacy reference line 140378-140443. These override the .gui
 * rect for hit-testing (see NetPlayerMap_Method28, line 147978) and serve as
 * the draw anchor: GAF_top_left = (hit_rect.x - hotspot.x, hit_rect.y - hotspot.y).
 * Indexed by the character buttons 0..3. */
static const SDL_Rect character_hit_rects[MENU_NUM_CHARACTERS] = {
    {  71, 219, 101, 158 },  /* PlayComputer (machine) — 0x47,  0xdb, 0x65, 0x9e */
    { 289, 217,  62, 168 },  /* PlayStory    (girl)    — 0x121, 0xd9, 0x3e, 0xa8 */
    { 487, 216,  63, 157 },  /* PlayPlayer   (knight)  — 0x1e7, 0xd8, 0x3f, 0x9d */
    { 124,  42,  71, 130 },  /* Credits      (snort)   — 0x7c,  0x2a, 0x47, 0x82 */
};

/* Sentinel for "no state change requested". It must not collide with any
 * real GameStateEnum value: GAMESTATE_QUIT is -1, so -1 cannot mean "none". */
#define MENU_NO_PENDING (-2)

static const char *button_tooltips[MENUBTN_COUNT] = {
    "Play the Machine",
    "Play the Adventure",
    "Play an Opponent",
    "Credits",             /* snort — legacy setup line 140437 */
    "Options",
    /* The original says "Exit to Windows". This build runs on Linux and macOS
     * too, so the help text names the thing it actually returns you to. */
    "Exit to Desktop",
    "Watch a Recorded Battle",
};

static const char k_replays_label[] = "Replays";

/* HelpText widget rect from mainmenu.gui line 112: 172 441 296 31. */
static const SDL_Rect helptext_rect = { 172, 441, 296, 31 };
/* The Version widget's rect in mainmenu.gui. */
static const SDL_Rect version_rect = { 174, 408, 295, 14 };

/* ── Character animation state ──────────────────────────────────── */

/* One sheet entry, decoded once, with its hotspot. */
typedef struct {
    uint32_t *pixels;
    int w, h, ox, oy;
} SheetStill;

typedef struct {
    /* Drawn only when the clips cannot be played: entry 0 at rest and
     * entry 6, the open door, while hovered. */
    SheetStill rest_still, hover_still;

    /* Files 4 to 7, decoded once at init. */
    BinkPlayer *clips[BINK_CLIPS_PER_CHAR];
    BinkPlayer *active_player;   /* one of clips[], NULL at rest */
    int active_clip;       /* -1 = no video, 0-3 = clip index (maps to files 4-7) */
    uint8_t drew_clip;     /* the last frame drew this door from a clip, not its sheet */
    int has_video;
    /* Rests on clip 4's still. The snort does not: its still is redder
     * than the K it covers, and the original's resting K is the page's. */
    int rests_on_still;
    /* The snort's clips go onto the page as their change from clip 4's
     * still (D-059), so only the glow and the smoke show. */
    uint32_t *page_ref;
    /* The original's button states: 2 rest, 4 still after a click,
     * 5 enter clip, 6 hover clip looping, 7 leave clip. State n plays
     * clip n. */
    int state;
    int inside;            /* cursor was over the door last tick */
    int hovered_flag;      /* legacy +0x139: set on enter, cleared on leave */
} CharacterAnim;

static int g_debug_force_hover = -2;   /* -2 = follow the cursor */

/* The intro plays once a session, on the first Story click
 * (legacy:140763-140767). */
static int s_intro_played;

/* A folder for the player's files that could not be used is said once
 * a session, on the first menu, in the game's own box. */
static int s_files_told;

/* ── Menu state ─────────────────────────────────────────────────── */

static struct {
    int initialized;

    /* Background */
    uint32_t *bg_pixels;

    /* Character animations (skirmish, story, multi, credits/snort) */
    CharacterAnim characters[MENU_NUM_CHARACTERS];

    /* Static button sprites (options, exit) from mainscreen.gaf */
    uint32_t *options_pixels[3]; /* normal, hover, pressed */
    int options_w, options_h;
    uint32_t *exit_pixels[3];
    int exit_w, exit_h;

    /* Tooltip font (times new roman 100b) */
    Font *tooltip_font;

    /* The replay list is up over the menu and owns the input. */
    int replays_open;
    /* The press that closed it is not a press on the menu. */
    int swallow_release;
    /* The box saying where the player's files went is up. */
    int files_box;
    int prev_enter, prev_esc;

    /* Interaction */
    int hovered_button;  /* -1 = none */
    int pending_nextstate; /* set by click handlers; returned from Tick */
} menu;

/* The GAF helpers and offscreen surface have been moved to tak_ui.h —
 * call UI_LoadGAFWithPalette, UI_DecodeFrame, UI_DecodeEntryIdle,
 * UI_Offscreen(), UI_RGBAFormat(), UI_Present(). */

/* ── Init character animation ───────────────────────────────────── */

/* Adds each channel's change from ref to frame onto dst, so a pixel the
 * clip leaves as it was in its still shows the page beneath. */
static void blit_change(SDL_Surface *dst, int dst_x, int dst_y,
                        const uint32_t *frame, const uint32_t *ref,
                        int w, int h) {
    if (!dst || dst->format->BytesPerPixel != 4) return;
    if (SDL_LockSurface(dst) != 0) return;
    for (int y = 0; y < h; y++) {
        int dy = dst_y + y;
        if (dy < 0 || dy >= dst->h) continue;
        uint8_t *row = (uint8_t *)dst->pixels + (size_t)dy * dst->pitch;
        const uint8_t *f = (const uint8_t *)(frame + (size_t)y * w);
        const uint8_t *r = (const uint8_t *)(ref + (size_t)y * w);
        for (int x = 0; x < w; x++) {
            int dx = dst_x + x;
            if (dx < 0 || dx >= dst->w) continue;
            uint8_t *d = row + (size_t)dx * 4;
            for (int c = 0; c < 4; c++) {
                int v = d[c] + f[x * 4 + c] - r[x * 4 + c];
                d[c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
    }
    SDL_UnlockSurface(dst);
}

/* init_character(ch, gaf_name, bink_name)
 *   gaf_name — filename base under data/anims (NULL for Bink-only buttons
 *              like Credits that have no static sprite)
 *   bink_name — base for Movies/Gui/<name>{4-7}.bik (NULL = no hover video) */
static void init_character(CharacterAnim *ch, const char *gaf_name, const char *bink_name) {
    memset(ch, 0, sizeof(*ch));
    ch->active_clip = -1;
    ch->state = 2;

    if (bink_name) {
        /* The clips count only when the player can open them: a build
         * without the decoder falls back to the sheet. */
        for (int c = 0; c < BINK_CLIPS_PER_CHAR; c++) {
            char rel[64];
            snprintf(rel, sizeof(rel), "Movies/Gui/%s%d.bik", bink_name, c + 4);
            ch->clips[c] = BinkPlayer_OpenClip(rel);
        }
        ch->has_video = ch->clips[0] != NULL;
        if (ch->has_video)
            fprintf(stderr, "MainMenu: Bink videos available for %s\n", bink_name);
    }

    ch->rests_on_still = ch->has_video && gaf_name != NULL;
    if (ch->has_video && !gaf_name) {
        const uint32_t *still = BinkPlayer_GetPixels(ch->clips[0]);
        size_t n = (size_t)BinkPlayer_GetWidth(ch->clips[0]) *
                   (size_t)BinkPlayer_GetHeight(ch->clips[0]);
        if (still && n) {
            ch->page_ref = (uint32_t *)tak_malloc(n * sizeof(uint32_t));
            if (ch->page_ref) memcpy(ch->page_ref, still, n * sizeof(uint32_t));
        }
    }
    if (gaf_name && !ch->has_video) {
        char gaf_path[256], pcx_path[256];
        GAFFile *gaf = NULL;
        uint32_t rgba_table[256];
        snprintf(gaf_path, sizeof(gaf_path), "data/anims/%s.gaf", gaf_name);
        snprintf(pcx_path, sizeof(pcx_path), "data/anims/%s.pcx", gaf_name);
        if (UI_LoadGAFWithPalette(gaf_path, pcx_path, &gaf, rgba_table) != 0)
            return;
        SheetStill *rest = &ch->rest_still, *hover = &ch->hover_still;
        rest->pixels = UI_DecodeEntryIdle(gaf, 0, rgba_table,
                                          &rest->w, &rest->h, &rest->ox, &rest->oy);
        if (gaf->num_entries > 6)
            hover->pixels = UI_DecodeEntryIdle(gaf, 6, rgba_table, &hover->w,
                                               &hover->h, &hover->ox, &hover->oy);
        GAF_Close(gaf);
    }
}

/* Put clip clip_index (file clip_index + 4) on screen from its start. */
static void select_clip(CharacterAnim *ch, int clip_index) {
    ch->active_player = ch->clips[clip_index];
    ch->active_clip = ch->active_player ? clip_index : -1;
    BinkPlayer_Rewind(ch->active_player);
}

static void shutdown_character(CharacterAnim *ch) {
    if (ch->page_ref) tak_free(ch->page_ref);
    if (ch->rest_still.pixels) tak_free(ch->rest_still.pixels);
    if (ch->hover_still.pixels) tak_free(ch->hover_still.pixels);
    for (int c = 0; c < BINK_CLIPS_PER_CHAR; c++)
        if (ch->clips[c]) BinkPlayer_Close(ch->clips[c]);
    memset(ch, 0, sizeof(*ch));
}

/* ── Public API ─────────────────────────────────────────────────── */

/* Above the knight and right of the snort: nothing here is clickable,
 * so the browser page may put its own plate here. */
static const SDL_Rect plate_room = { 240, 0, 400, 128 };

SDL_Rect MainMenu_PlateRoom(void) { return plate_room; }

int MainMenu_DebugControlRects(SDL_Rect *out, int max) {
    int n = 0;
    for (int i = 0; i < MENUBTN_COUNT && n < max; i++) out[n++] = button_rects[i];
    for (int i = 0; i < MENU_NUM_CHARACTERS && n < max; i++) out[n++] = character_hit_rects[i];
    if (n < max) out[n++] = helptext_rect;
    /* The version line, full width, above the help text. */
    if (n < max) out[n++] = (SDL_Rect){ 0, version_rect.y, 640,
                                        helptext_rect.y - version_rect.y };
    return n;
}

const char *MainMenu_VersionText(void) {
    /* With a mod set mounted, the line says which. */
    static char line[160];
    if (TAK_ModSet_IsVanilla()) return "OpenKingdoms v " TAK_ENGINE_VERSION;
    snprintf(line, sizeof line, "OpenKingdoms v " TAK_ENGINE_VERSION " with %s",
             TAK_ModSet_ActiveName());
    return line;
}

int MainMenu_Init(TAK_Platform *platform) {
    memset(&menu, 0, sizeof(menu));
    menu.hovered_button = -1;

    /* The offscreen compositing surface is owned by the UI module now
     * (created once in main()). Just verify it's live. */
    if (!UI_Offscreen()) {
        fprintf(stderr, "MainMenu: UI_Init was not called before entering menu\n");
        return -1;
    }

    /* Load background from mainscreen.gaf */
    GAFFile *bg_gaf = NULL;
    uint32_t bg_table[256];
    if (UI_LoadGAFWithPalette("data/anims/mainscreen.gaf", "data/anims/mainscreen.pcx",
                              &bg_gaf, bg_table) != 0) {
        fprintf(stderr, "MainMenu: failed to load background\n");
        return -1;
    }

    int entry_off = GAF_FindSequence(bg_gaf, "MainBG");
    if (entry_off >= 0) {
        int w, h;
        menu.bg_pixels = UI_DecodeFrame(bg_gaf, entry_off, 0, bg_table, &w, &h);
    }

    /* Load options and exit button sprites (3 states each) */
    int opt_off = GAF_FindSequence(bg_gaf, "OptionsButton");
    if (opt_off >= 0) {
        for (int i = 0; i < 3; i++) {
            menu.options_pixels[i] = UI_DecodeFrame(bg_gaf, opt_off, i, bg_table,
                                                    &menu.options_w, &menu.options_h);
        }
    }
    int exit_off = GAF_FindSequence(bg_gaf, "ExitButton");
    if (exit_off >= 0) {
        for (int i = 0; i < 3; i++) {
            menu.exit_pixels[i] = UI_DecodeFrame(bg_gaf, exit_off, i, bg_table,
                                                 &menu.exit_w, &menu.exit_h);
        }
    }
    GAF_Close(bg_gaf);

    /* Load character animations. Credits (snort) has no GAF sprite — it's
     * invisible when idle and only shows its Bink clip on hover. */
    init_character(&menu.characters[0], "singlemachine", "machine");
    init_character(&menu.characters[1], "bodgirl",        "girl");
    init_character(&menu.characters[2], "multiknight",    "knight");
    init_character(&menu.characters[3], NULL,             "snort");

    /* Tooltip font — mainmenu.gui HelpText uses "times new roman (100b).gaf".
     * The matching .gaf/.pcx live under data/fonts/ with a "b_" prefix. */
    menu.tooltip_font = Font_Load("data/fonts/b_times new roman (100b)", UI_RGBAFormat());
    if (!menu.tooltip_font) {
        menu.tooltip_font = Font_Load("data/fonts/b_times new roman (100)", UI_RGBAFormat());
    }

    menu.pending_nextstate = MENU_NO_PENDING;
    menu.initialized = 1;
    if (!s_files_told && Paths_DataProblem()[0]) {
        s_files_told = 1;
        if (MessageBox_Open(Paths_DataProblem()) == 0 || MessageBox_IsOpen()) {
            menu.files_box = 1;
            menu.prev_enter = menu.prev_esc = 1;
        }
    }
    return 0;
}

int MainMenu_Tick(TAK_Platform *platform, float frame_dt) {
    if (!menu.initialized) return GAMESTATE_MENU;

    int wx, wy, mx, my;
    SDL_GetMouseState(&wx, &wy);
    int mouse_in_canvas = TAK_Platform_MapMouseToCanvas(platform, wx, wy, &mx, &my);
    if (!mouse_in_canvas) { mx = -1; my = -1; }
    /* TAK_FORCE_HOVER=<index> simulates hover on that button for headless
     * debugging (SDL mouse state is zeroed when the window isn't focused). */
    static int force_hover = -2;
    if (force_hover == -2) {
        const char *fh = getenv("TAK_FORCE_HOVER");
        force_hover = fh ? atoi(fh) : -1;
    }
    menu.hovered_button = -1;
    if (menu.replays_open || menu.files_box) {
        /* The dialog has the pointer, so no door answers it. */
    } else if (g_debug_force_hover != -2) {
        if (g_debug_force_hover >= 0 && g_debug_force_hover < MENUBTN_COUNT)
            menu.hovered_button = g_debug_force_hover;
    } else if (force_hover >= 0 && force_hover < MENUBTN_COUNT) {
        menu.hovered_button = force_hover;
    } else for (int i = 0; i < MENUBTN_COUNT; i++) {
        SDL_Point pt = { mx, my };
        /* Character buttons (0..3) use the tight body hit-rect. Others use
         * the .gui rect. Matches NetPlayerMap_Method28 behavior. */
        const SDL_Rect *hit = (i < MENU_NUM_CHARACTERS)
                              ? &character_hit_rects[i] : &button_rects[i];
        if (SDL_PointInRect(&pt, hit)) {
            menu.hovered_button = i;
            break;
        }
    }

    /* The doors run the original's button states (legacy:148022-148076
     * per tick, legacy:148064 on enter). A clip only hands over once
     * it has played to its end; 6 loops until the cursor leaves, as
     * the decoder wraps a clip nobody stops (legacy:35341). Enter
     * counts on the crossing, as the original's cursor-widget change
     * does. */
    for (int i = 0; i < MENU_NUM_CHARACTERS; i++) {
        CharacterAnim *ch = &menu.characters[i];
        int inside = (menu.hovered_button == i);
        int entered = inside && !ch->inside;
        ch->inside = inside;
        if (!ch->has_video) continue;
        int next = ch->state;
        if (entered) ch->hovered_flag = 1;
        /* Rest follows the cursor being there, not the crossing onto it:
         * a crossing during the leave clip has nowhere to be recorded. */
        if (inside && ch->state == 2) next = 5;
        if (ch->hovered_flag && !inside && ch->state == 6) {
            ch->hovered_flag = 0;
            next = 7;
        }
        if (next == ch->state) {
            int finished = 1;
            if (ch->active_player) {
                BinkPlayer_Advance(ch->active_player, frame_dt);
                finished = BinkPlayer_IsFinished(ch->active_player);
            }
            if (finished) {
                switch (ch->state) {
                case 4: next = ch->hovered_flag ? 6 : 2; break;
                case 5: next = 6; break;
                case 6: BinkPlayer_Rewind(ch->active_player); break;
                case 7: next = 2; break;
                default: break;
                }
            }
        }
        if (next != ch->state) {
            ch->state = next;
            if (next >= 4 && next <= 7) {
                select_clip(ch, next - 4);
            } else {
                ch->active_player = NULL;
                ch->active_clip = -1;
            }
        }
    }

    /* Handle click (on mouse button release over a hovered button). */
    static int prev_mouse_down = 0;
    int mouse_down = SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_LEFT);
    int pressed = (!mouse_down && prev_mouse_down) ? menu.hovered_button : -1;
    if (menu.swallow_release) {
        pressed = -1;
        if (!mouse_down) menu.swallow_release = 0;
    }
    if (menu.replays_open || menu.files_box) pressed = -1;
    if (s_debug_press > 0) { pressed = s_debug_press - 1; s_debug_press = 0; }
    if (pressed >= 0) {
        if (pressed < MENU_NUM_CHARACTERS &&
            menu.characters[pressed].has_video) {
            /* A click drops the door to its still (legacy:148002). */
            CharacterAnim *ch = &menu.characters[pressed];
            ch->state = 4;
            select_clip(ch, 0);
        }
        switch (pressed) {
        case MENUBTN_EXIT: {
            menu.pending_nextstate = GAMESTATE_QUIT;
            break;
        }
        case MENUBTN_SKIRMISH:
            fprintf(stderr, "MainMenu: Skirmish clicked — TODO: open battle setup\n");
            menu.pending_nextstate = GAMESTATE_BATTLE_SETUP;
            /* TODO: transition to GAMESTATE_BATTLE_SETUP (battlemenusingle.gui) */
            break;
        case MENUBTN_STORY:
            if (!s_intro_played && BinkPlayer_ClipExists("Movies/intro.bik")) {
                s_intro_played = 1;
                Credits_Request("Movies/intro.bik", GAMESTATE_CAMPAIGN);
                menu.pending_nextstate = GAMESTATE_CREDITS;
            } else {
                menu.pending_nextstate = GAMESTATE_CAMPAIGN;
            }
            break;
        case MENUBTN_MULTI:
            /* The original went to Select Game first, and a battle
             * room you have not chosen is not a room. */
            menu.pending_nextstate = GAMESTATE_SELECT_GAME;
            break;
        case MENUBTN_CREDITS:
            menu.pending_nextstate = GAMESTATE_CREDITS;
            break;
        case MENUBTN_OPTIONS:
            Options_SetReturnState(GAMESTATE_MENU);
            menu.pending_nextstate = GAMESTATE_OPTIONS;
            break;
        case MENUBTN_REPLAYS:
            /* The original's own load dialog, listing replays. */
            if (SaveBrowser_Open(SAVEBROWSER_REPLAYS) == 0) menu.replays_open = 1;
            break;
        }
    }
    prev_mouse_down = mouse_down;

    /* ── Render to offscreen RGBA surface ────────────────────────── */

    SDL_Surface *offscreen = UI_Offscreen();

    /* Background (opaque, fills entire surface) */
    if (menu.bg_pixels) {
        Blit_RGBA(offscreen, 0, 0, menu.bg_pixels, 640, 480);
    }

    /* Character sprites -- use Bink video frames when available, else GAF */
    for (int i = 0; i < MENU_NUM_CHARACTERS; i++) {
        CharacterAnim *ch = &menu.characters[i];

        /* With clips a door is always drawn from one, at the .gui rect's
         * corner at the clip's own size (legacy:35248). At rest that is
         * clip 4's still: the original's resting doors match it and not
         * the sheet, which is a larger render of the same art. */
        if (ch->has_video) {
            BinkPlayer *bp = ch->active_player ? ch->active_player
                           : ch->rests_on_still ? ch->clips[0] : NULL;
            const uint32_t *vpixels = BinkPlayer_GetPixels(bp);
            int vw = BinkPlayer_GetWidth(bp);
            int vh = BinkPlayer_GetHeight(bp);
            ch->drew_clip = vpixels && vw > 0 && vh > 0;
            if (ch->drew_clip && ch->page_ref &&
                vw == BinkPlayer_GetWidth(ch->clips[0]) &&
                vh == BinkPlayer_GetHeight(ch->clips[0]))
                blit_change(offscreen, button_rects[i].x, button_rects[i].y,
                            vpixels, ch->page_ref, vw, vh);
            else if (ch->drew_clip)
                Blit_RGBA(offscreen, button_rects[i].x, button_rects[i].y,
                          vpixels, vw, vh);
            continue;
        }

        /* Without clips the sheet's hotspot goes on the hit rect's corner
         * (legacy:140378-140424). */
        ch->drew_clip = 0;
        const SheetStill *st = (menu.hovered_button == i && ch->hover_still.pixels)
                               ? &ch->hover_still : &ch->rest_still;
        if (st->pixels) {
            const SDL_Rect *hr = &character_hit_rects[i];
            Blit_RGBA(offscreen, hr->x - st->ox, hr->y - st->oy,
                      st->pixels, st->w, st->h);
        }
    }

    /* Options and Exit: frame 1 is the pressed art, where the button face is
     * pushed in. The original only shows it while the button is actually held
     * down — a hover alone leaves the button at rest. */
    int held = mouse_down != 0;

    /* Options button */
    if (menu.options_pixels[0]) {
        int state = (held && menu.hovered_button == MENUBTN_OPTIONS) ? 1 : 0;
        if (menu.options_pixels[state]) {
            Blit_RGBA(offscreen, 524, 406,
                      menu.options_pixels[state], menu.options_w, menu.options_h);
        }
    }

    /* Exit button */
    if (menu.exit_pixels[0]) {
        int state = (held && menu.hovered_button == MENUBTN_EXIT) ? 1 : 0;
        if (menu.exit_pixels[state]) {
            Blit_RGBA(offscreen, 68, 407,
                      menu.exit_pixels[state], menu.exit_w, menu.exit_h);
        }
    }

    /* Replays, on the version line's row beside Exit, in the same face. */
    if (menu.tooltip_font) {
        const SDL_Rect *r = &button_rects[MENUBTN_REPLAYS];
        int w = Font_MeasureString(menu.tooltip_font, k_replays_label);
        Font_DrawString(menu.tooltip_font, offscreen, r->x + (r->w - w) / 2,
                        Font_CenterY(menu.tooltip_font, version_rect.y,
                                     version_rect.h), k_replays_label);
    }

    /* Version line, centred in the .gui's Version widget like the
     * original's own. */
    if (menu.tooltip_font) {
        const char *version = MainMenu_VersionText();
        int vw = Font_MeasureString(menu.tooltip_font, version);
        int vx = version_rect.x + (version_rect.w - vw) / 2;
        int vy = Font_CenterY(menu.tooltip_font, version_rect.y, version_rect.h);
        Font_DrawString(menu.tooltip_font, offscreen, vx, vy, version);
    }

    /* Tooltip text — centered horizontally in the HelpText rect. Mirrors the
     * original's behavior of showing the hovered button's help string in the
     * bottom strip (mainmenu.gui HelpText at 172,441,296,31). */
    if (menu.tooltip_font && menu.hovered_button >= 0 &&
        menu.hovered_button < MENUBTN_COUNT) {
        const char *text = button_tooltips[menu.hovered_button];
        int tw = Font_MeasureString(menu.tooltip_font, text);
        int tx = helptext_rect.x + (helptext_rect.w - tw) / 2;
        int ty = Font_CenterY(menu.tooltip_font, helptext_rect.y,
                              helptext_rect.h);
        Font_DrawString(menu.tooltip_font, offscreen, tx, ty, text);
    }

    /* The replay list, over the menu it opened from. */
    if (menu.replays_open) {
        SaveBrowserResult r = SaveBrowser_Tick(platform);
        if (r == SAVEBROWSER_REPLAY_READY) {
            /* The world first: closing the dialog lets go of a replay
             * that has not begun. */
            if (Replay_BeginWorld(platform) == 0) {
                menu.pending_nextstate = GAMESTATE_GAME_LOADING;
            } else {
                fprintf(stderr, "MainMenu: the replay's battle could not begin\n");
                WebStats_Error("a replay could not begin");
            }
        }
        if (r != SAVEBROWSER_OPEN) {
            SaveBrowser_Close();
            menu.replays_open = 0;
            menu.swallow_release = 1;
        }
    }

    if (menu.files_box) {
        const Uint8 *keys = SDL_GetKeyboardState(NULL);
        int enter = keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER];
        int esc = keys[SDL_SCANCODE_ESCAPE] != 0;
        int read = MessageBox_Tick(mx, my, mouse_down != 0,
                                   enter && !menu.prev_enter, esc && !menu.prev_esc);
        menu.prev_enter = enter;
        menu.prev_esc = esc;
        if (read) {
            menu.files_box = 0;
            menu.swallow_release = 1;
        }
    }

    /* Hand the composited surface to the window. */
    UI_Present(platform);

    int next = (menu.pending_nextstate != MENU_NO_PENDING) ? menu.pending_nextstate : GAMESTATE_MENU;
    menu.pending_nextstate = MENU_NO_PENDING;
    return next;
}

void MainMenu_DebugPress(int button) { s_debug_press = button + 1; }

void MainMenu_DebugForceHover(int button) {
    g_debug_force_hover = button;
}

int MainMenu_DebugCharacterState(int character) {
    if (!menu.initialized) return -1;
    if (character < 0 || character >= MENU_NUM_CHARACTERS) return -1;
    if (!menu.characters[character].has_video) return -1;
    return menu.characters[character].state;
}

int MainMenu_DebugCharacterDrawsClip(int character) {
    if (MainMenu_DebugCharacterState(character) < 0) return -1;
    return menu.characters[character].drew_clip ? 1 : 0;
}

int MainMenu_DebugCharacterFrame(int character) {
    if (MainMenu_DebugCharacterState(character) < 0) return -1;
    return BinkPlayer_CurrentFrame(menu.characters[character].active_player);
}

int MainMenu_ReplaysOpen(void) { return menu.initialized && menu.replays_open; }

void MainMenu_Shutdown(void) {
    if (!menu.initialized) return;
    if (menu.replays_open) SaveBrowser_Close();
    if (menu.files_box) MessageBox_Close();

    /* The offscreen surface is owned by the UI module; main() frees it. */
    if (menu.bg_pixels) tak_free(menu.bg_pixels);

    for (int i = 0; i < MENU_NUM_CHARACTERS; i++) {
        shutdown_character(&menu.characters[i]);
    }
    for (int i = 0; i < 3; i++) {
        if (menu.options_pixels[i]) tak_free(menu.options_pixels[i]);
        if (menu.exit_pixels[i]) tak_free(menu.exit_pixels[i]);
    }

    if (menu.tooltip_font) Font_Free(menu.tooltip_font);

    memset(&menu, 0, sizeof(menu));
}
