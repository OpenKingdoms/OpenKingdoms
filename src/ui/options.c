/*
 * options.c -- Options screen (GAMESTATE_OPTIONS).
 *
 * Tabbed dialog (options.gui) whose four stage-buttons — Interface,
 * Music, Sound, Visual — each load a sub-dialog into the groupbox:
 *   Interface → data/guis/interfaceoptions.gui
 *   Music     → data/guis/musicoptions.gui
 *   Sound     → data/guis/soundoptions.gui
 *   Visual    → data/guis/visualoptions.gui
 *
 * Clicking Cancel / OK / ESC returns to whichever screen pushed Options
 * (main menu or battle setup, tracked via Options_SetReturnState).
 */

#include "tak_options.h"
#include "tak_view.h"
#include "tak_settings.h"
#include "tak_unit.h"
#include "tak_music.h"
#include "tak_sound.h"
#include "tak_game_sound.h"
#include "tak_gameloop.h"
#include "tak_gui.h"
#include "tak_gui_render.h"
#include "tak_font.h"
#include "tak_blit.h"
#include "tak_hud.h"
#include "tak_ui.h"
#include "tak_memory.h"
#include "tak_util.h"
#include "tak_hud_layout.h"
#include "tak_keybinds.h"
#include "tak_keybinds_screen.h"
#include "tak_message_box.h"
#include "tak_paths.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#  include <emscripten.h>
#endif

typedef enum {
    TAB_INTERFACE = 0,
    TAB_MUSIC,
    TAB_SOUND,
    TAB_VISUAL,
    TAB_COUNT
} OptionsTab;

static const char *tab_gui[TAB_COUNT] = {
    "data/guis/interfaceoptions.gui",
    "data/guis/musicoptions.gui",
    "data/guis/soundoptions.gui",
    "data/guis/visualoptions.gui",
};
static const char *tab_widget_name[TAB_COUNT] = {
    "Interface", "Music", "Sound", "Visual"
};
static const char *tab_label[TAB_COUNT] = {
    "Interface", "Music", "Sound", "Visual"
};

/* Keep defaults, checkbox frames and Cancel in sync. */
static const struct VisualOption {
    const char *widget, *key;
    int initial;
} visual[] = {
    {"ShowDamage", "DisplayDamageBars", 0},
    {"Shadows", "DrawShadows", 1},
    {"Shading", TAK_SETTING_SHADING, 1},
    {"AntiAliasing", TAK_SETTING_AA, 0},
    {"HardwareCursor", TAK_SETTING_CURSOR, 0},
    {"ShowBlood", TAK_SETTING_BLOOD, 1},
    {"VolumetricFog", TAK_SETTING_VOLUME, 1},
    {"RollingFog", TAK_SETTING_FOG_MIST, 1},
};
enum { VISUAL_COUNT = sizeof visual / sizeof visual[0] };

static struct {
    int          initialized;
    GUIDialog    shell;           /* options.gui — the outer panel + tabs */
    GUIRuntime  *shell_rt;
    GUIDialog    sub;
    GUIRuntime  *sub_rt;
    int          sub_loaded;      /* 1 when `sub` holds a valid dialog */
    int          off_x;           /* the panel stands in the middle of the area */
    int          off_y;
    int          active_tab;

    /* The volume slider of whichever page is up. Indices into opts.sub,
     * -1 on a page that has none. */
    int          idx_vol_track, idx_vol_thumb, idx_vol_label;
    int          dragging_volume;

    /* Everything the pages edit, as the dialog opened. Cancel puts it
     * back, the way the help strip promises (`#enter#Ok#esc#Cancel` in
     * options.gui), so nothing is written until Ok. The two volumes are
     * in percent, as the dialog shows them. */
    int          snap_music_vol, snap_sound_vol, snap_music_on;
    int          snap_sound_on, snap_unit_voices;
    int          snap_visual[VISUAL_COUNT];
    Font        *tooltip_font;
    /* The Key Binds plate on the Interface page, and the dialog it
     * opens, which takes the frame while it is up (D-057). */
    Font        *line_font;
    int          keys_open;
    int          keys_saved;
    /* Enter, Escape and the button as the last frame left them. */
    int          prev_enter, prev_esc, prev_mouse;
    /* A press began here, so its release is a click on the plate. */
    int          press_seen;
    int          return_state;
    int          pending_nextstate;
    /* The main screen the dialog sits on when opened from the menu: the
     * menu's own button handler creates the dialog in place
     * (legacy:137341-137349), so the screen stays beneath. The panel art
     * is smaller than the screen and its button notches are cut to the
     * art, so whatever lies beneath shows through them. */
    uint32_t    *backdrop;

    /* The Visual page's Resolution slider. Stop 0 is Fit, the rest are
     * res[0..res_n-1]. -1 indices on any other page. */
    TAK_Platform  *platform;
    TAK_Resolution res[48];
    int          res_n;
    int          res_stop;
    int          idx_res_track, idx_res_thumb, idx_res_label;
    int          idx_res_dec, idx_res_inc;
    int          dragging_res;
    char         res_text[24];
    /* Shown in the help strip when nothing is hovered, "" for none. */
    const char  *res_note;
    /* The scale as the dialog opened, for Cancel. */
    int          snap_scale_mode, snap_pixel_size, snap_win_w, snap_win_h;
    char         snap_scale_name[16];
    int          snap_pixel_setting, snap_screen_w, snap_screen_h;
    /* A box the profile's export or import put up: 1 to read, 2 a
     * question, 3 to read before the page reloads, and 4 for no box while
     * the page writes an import, when nothing here may write either. */
    int          profile_box;
    int          profile_hover;
} opts;

/* Paint one menu sprite (rest frame) into the backdrop buffer. */
static void composite_menu_sprite(uint32_t *bg, GAFFile *gaf,
                                  const uint32_t *table, const char *name,
                                  int at_x, int at_y) {
    int entry = GAF_FindSequence(gaf, name);
    if (entry < 0) return;
    int w = 0, h = 0;
    uint32_t *sp = UI_DecodeFrame(gaf, entry, 0, table, &w, &h);
    if (!sp) return;
    for (int y = 0; y < h; y++) {
        int dy = at_y + y;
        if (dy < 0 || dy >= 480) continue;
        for (int x = 0; x < w; x++) {
            int dx = at_x + x;
            if (dx < 0 || dx >= 640) continue;
            uint8_t r, g, b, a;
            SDL_GetRGBA(sp[y * w + x], UI_RGBAFormat(), &r, &g, &b, &a);
            if (a) bg[dy * 640 + dx] = sp[y * w + x];
        }
    }
    tak_free(sp);
}

static uint32_t *load_menu_backdrop(void) {
    GAFFile *gaf = NULL;
    uint32_t table[256];
    if (UI_LoadGAFWithPalette("data/anims/mainscreen.gaf",
                              "data/anims/mainscreen.pcx", &gaf, table) != 0)
        return NULL;
    uint32_t *px = NULL;
    int entry = GAF_FindSequence(gaf, "MainBG");
    if (entry >= 0) {
        int w = 0, h = 0;
        px = UI_DecodeFrame(gaf, entry, 0, table, &w, &h);
        if (px && (w != 640 || h != 480)) { tak_free(px); px = NULL; }
    }
    /* The screen art has holes where the menu draws its own two
     * buttons; fill them the way the live menu does. */
    if (px) {
        composite_menu_sprite(px, gaf, table, "OptionsButton", 524, 406);
        composite_menu_sprite(px, gaf, table, "ExitButton",    68, 407);
    }
    GAF_Close(gaf);
    return px;
}

void Options_SetReturnState(int state) { opts.return_state = state; }

/* The Visual page reflects the settings it edits: checkbox frame 3 is
 * off and 4 is on (the sheet the setup screen uses too). */
static void sync_visual_checkboxes(void) {
    if (!opts.sub_rt || opts.active_tab != TAB_VISUAL) return;
    for (int i = 0; i < VISUAL_COUNT; ++i)
        GUIRuntime_SetFrameOverride(opts.sub_rt, visual[i].widget,
            Settings_GetInt(visual[i].key, visual[i].initial) ? 4 : 3);
}

static void visual_set(int i, int on) {
    Settings_SetInt(visual[i].key, on);
    if (!strcmp(visual[i].key, TAK_SETTING_FOG_MIST)) View_ClassicSetMist(on);
    if (!strcmp(visual[i].key, "DrawShadows")) Units_SetShadowsOn(on);
    if (!strcmp(visual[i].key, "DisplayDamageBars")) Units_SetHealthBarsOn(on);
}

/* Music On reflects the mode the mixer is in; there is no getter for it,
 * so the setting is the record. Off takes the level with it, the way the
 * original greys the slider out: the scrollbar sheets carry that art on
 * frame 0. */
static const char *const MUSIC_LEVEL_WIDGETS[] = {
    "MusicVolume", "sbutton", "incbutton", "decbutton", "MusicVolumeVal",
};

/* Sound On is the top switch of its page: off greys the level and the
 * Unit Sounds box under it. Unit Sounds itself only silences the voices
 * and leaves the level alone. Neither touches the music. */
static const char *const SOUND_LEVEL_WIDGETS[] = {
    "SoundVolume", "sbutton", "incbutton", "decbutton", "SoundVolumeVal",
};

/* 3 is unticked and 4 is ticked. The .gui gives a checkbox five frames
 * of the six on the sheet, and of those only frame 0 is the greyed art,
 * so a locked box shows that whichever way it is set. */
static int checkbox_frame(int ticked, int live) {
    return live ? (ticked ? 4 : 3) : 0;
}

static int music_is_on(void) { return Settings_GetInt("MusicOn", 1) != 0; }
static int sound_is_on(void) { return Settings_GetInt("SoundOn", 1) != 0; }

static void grey_level(const char *const *names, size_t n, int on) {
    for (size_t i = 0; i < n; i++)
        GUIRuntime_SetFrameOverride(opts.sub_rt, names[i], on ? -1 : 0);
}

static void sync_music_checkbox(void) {
    if (!opts.sub_rt || opts.active_tab != TAB_MUSIC) return;
    int on = music_is_on();
    GUIRuntime_SetFrameOverride(opts.sub_rt, "MusicOn", on ? 4 : 3);
    grey_level(MUSIC_LEVEL_WIDGETS,
               sizeof(MUSIC_LEVEL_WIDGETS) / sizeof(*MUSIC_LEVEL_WIDGETS), on);
}

static void sync_sound_checkboxes(void) {
    if (!opts.sub_rt || opts.active_tab != TAB_SOUND) return;
    int on = sound_is_on();
    GUIRuntime_SetFrameOverride(opts.sub_rt, "SoundOn", on ? 4 : 3);
    GUIRuntime_SetFrameOverride(opts.sub_rt, "UnitSounds",
                                checkbox_frame(GameSound_UnitVoicesOn(), on));
    grey_level(SOUND_LEVEL_WIDGETS,
               sizeof(SOUND_LEVEL_WIDGETS) / sizeof(*SOUND_LEVEL_WIDGETS), on);
}

/* The level control lives further down; the arrows are clicked here. */
static int  res_live(void);
static void res_step(int step);
static void res_apply(int stop);
static void res_sync_widgets(void);
static int  volume_slider_live(void);
static int  volume_get(void);
static void volume_set(int percent);
static void sync_volume_widgets(void);

/* A click on the current page. Show Damage flips DisplayDamageBars on
 * the spot (legacy:157728); every page applies its change at once but
 * leaves the keeping to Ok. */
static int handle_sub_click(const char *name) {
    if (tak_stricmp(name, "MusicOn") == 0) {
        int on = !Settings_GetInt("MusicOn", 1);
        Settings_SetInt("MusicOn", on);   /* kept by Ok, undone by Cancel */
        TAK_Music_SetMode(on ? TAK_MUSIC_SEQUENTIAL : TAK_MUSIC_OFF);
        sync_music_checkbox();
        return 1;
    }
    if (tak_stricmp(name, "SoundOn") == 0) {
        int on = !sound_is_on();
        Settings_SetInt("SoundOn", on);   /* kept by Ok, undone by Cancel */
        TAK_Sound_SetEnabled(on);
        sync_sound_checkboxes();
        return 1;
    }
    if (tak_stricmp(name, "UnitSounds") == 0) {
        if (!sound_is_on()) return 1;   /* greyed out under Sound On */
        int on = !GameSound_UnitVoicesOn();
        Settings_SetInt("UnitSounds", on);
        GameSound_SetUnitVoicesOn(on);
        sync_sound_checkboxes();
        return 1;
    }
    /* The arrows either side of the track step the level by one, as the
     * original steps it, and take the same gate as a drag. Every page
     * names its arrows the same way and the Interface page has four
     * sliders of its own, so a page without a level leaves them alone
     * and lets the unhandled report stand. */
    if (tak_stricmp(name, "incbutton") == 0 ||
        tak_stricmp(name, "decbutton") == 0) {
        if (res_live()) {
            res_step(tak_stricmp(name, "incbutton") == 0 ? 1 : -1);
            return 1;
        }
        if (opts.idx_vol_track < 0) return 0;
        if (!volume_slider_live()) return 1;
        int step = (tak_stricmp(name, "incbutton") == 0) ? 1 : -1;
        volume_set(volume_get() + step);
        sync_volume_widgets();
        return 1;
    }
    if (opts.active_tab == TAB_VISUAL) {
        if (tak_stricmp(name, "SetDefaults") == 0) {
            for (int i = 0; i < VISUAL_COUNT; ++i)
                visual_set(i, visual[i].initial);
            opts.res_stop = 0;
            res_apply(0);
            res_sync_widgets();
            sync_visual_checkboxes();
            return 1;
        }
        for (int i = 0; i < VISUAL_COUNT; ++i) {
            if (tak_stricmp(name, visual[i].widget) != 0) continue;
            visual_set(i, !Settings_GetInt(visual[i].key, visual[i].initial));
            sync_visual_checkboxes();
            return 1;
        }
    }
    return 0;
}

/* ── The volume sliders on the Sound and Music pages ─────────────────
 * Each page carries a track, an `sbutton` thumb and a "##" label, one
 * slider per page, so the names are unambiguous within a page. */

static int volume_is_music(void) { return opts.active_tab == TAB_MUSIC; }

/* The mixer works in 0-127, the Miles range the original used, and the
 * dialog shows 0-100 the way the original shows it. The rounding makes
 * the ends land exactly: 100 gives 127 and 0 gives 0. */
#define VOL_MAX 127

static int volume_to_percent(int v) { return (v * 100 + VOL_MAX / 2) / VOL_MAX; }
static int percent_to_volume(int p) { return (p * VOL_MAX + 50) / 100; }

static int volume_get(void) {
    return volume_to_percent(volume_is_music() ? TAK_Music_GetVolume()
                                               : TAK_Sound_GetMasterVolume());
}

static void volume_set(int percent) {
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    int music = volume_is_music();
    int was   = volume_get();        /* before the mixer moves */
    if (music) TAK_Music_SetVolume(percent_to_volume(percent));
    else       TAK_Sound_SetMasterVolume(percent_to_volume(percent));
    Settings_SetInt(music ? "MusicVolume" : "SoundVolume", percent);

    /* Silence is off, so the slider drives the Music On box, but only
     * where it crosses zero: a level that is already audible says nothing
     * about a box the player unticked. Unticking leaves the level alone,
     * so ticking again restores what was set. */
    if (music && (percent == 0 || was == 0)) {
        int on = percent > 0;
        if (on != (Settings_GetInt("MusicOn", 1) != 0)) {
            Settings_SetInt("MusicOn", on);
            TAK_Music_SetMode(on ? TAK_MUSIC_SEQUENTIAL : TAK_MUSIC_OFF);
            sync_music_checkbox();
        }
    }
    /* No save here: a drag calls this every frame, and a save rewrites
     * the whole settings file (and, in the browser, copies it out of a
     * filesystem that dies with the tab). Ok is what writes. */
}

/* What the dialog opened on, and putting it back. Every page applies a
 * change at once so it can be heard or seen, but only Ok keeps it, so
 * nothing reaches the file in between. */
static void settings_snapshot(void) {
    opts.snap_music_vol   = volume_to_percent(TAK_Music_GetVolume());
    opts.snap_sound_vol   = volume_to_percent(TAK_Sound_GetMasterVolume());
    opts.snap_music_on    = Settings_GetInt("MusicOn", 1) ? 1 : 0;
    opts.snap_sound_on    = sound_is_on();
    opts.snap_unit_voices = GameSound_UnitVoicesOn() ? 1 : 0;
    for (int i = 0; i < VISUAL_COUNT; ++i)
        opts.snap_visual[i] = Settings_GetInt(visual[i].key, visual[i].initial);
    snprintf(opts.snap_scale_name, sizeof(opts.snap_scale_name), "%s",
             Settings_GetStr(TAK_SETTING_SCALE, "original"));
    opts.snap_pixel_setting = Settings_GetInt(TAK_SETTING_PIXEL_SIZE, 0);
    opts.snap_screen_w      = Settings_GetInt(TAK_SETTING_SCREEN_W, 0);
    opts.snap_screen_h      = Settings_GetInt(TAK_SETTING_SCREEN_H, 0);
    if (opts.platform) {
        opts.snap_scale_mode = opts.platform->scale_mode;
        opts.snap_pixel_size = opts.platform->pixel_size;
        TAK_Platform_HeldSize(opts.platform, &opts.snap_win_w, &opts.snap_win_h);
    }
}

static void settings_revert(void) {
    TAK_Music_SetVolume(percent_to_volume(opts.snap_music_vol));
    TAK_Sound_SetMasterVolume(percent_to_volume(opts.snap_sound_vol));
    TAK_Music_SetMode(opts.snap_music_on ? TAK_MUSIC_SEQUENTIAL
                                         : TAK_MUSIC_OFF);
    TAK_Sound_SetEnabled(opts.snap_sound_on);
    GameSound_SetUnitVoicesOn(opts.snap_unit_voices);
    for (int i = 0; i < VISUAL_COUNT; ++i) visual_set(i, opts.snap_visual[i]);

    Settings_SetInt("MusicVolume",       opts.snap_music_vol);
    Settings_SetInt("SoundVolume",       opts.snap_sound_vol);
    Settings_SetInt("MusicOn",           opts.snap_music_on);
    Settings_SetInt("SoundOn",           opts.snap_sound_on);
    Settings_SetInt("UnitSounds",        opts.snap_unit_voices);

    Settings_SetStr(TAK_SETTING_SCALE,      opts.snap_scale_name);
    Settings_SetInt(TAK_SETTING_PIXEL_SIZE, opts.snap_pixel_setting);
    Settings_SetInt(TAK_SETTING_SCREEN_W,   opts.snap_screen_w);
    Settings_SetInt(TAK_SETTING_SCREEN_H,   opts.snap_screen_h);
    TAK_Platform *p = opts.platform;
    if (p && (p->scale_mode != opts.snap_scale_mode ||
              p->pixel_size != opts.snap_pixel_size))
        TAK_Platform_SetScaleMode(p, opts.snap_scale_mode, opts.snap_pixel_size);
    int hw = 0, hh = 0;
    TAK_Platform_HeldSize(p, &hw, &hh);
    if (p && (hw != opts.snap_win_w || hh != opts.snap_win_h))
        (void)TAK_Platform_SetWindowSize(p, opts.snap_win_w, opts.snap_win_h);
    /* Only the key dialog's Ok writes the file while this one is up, and
     * options_cancel writes these back after it. */
}

/* Cache the slider's widgets for the page just loaded. */
static void find_volume_widgets(int tab) {
    opts.idx_vol_track = opts.idx_vol_thumb = opts.idx_vol_label = -1;
    const char *track = (tab == TAB_MUSIC) ? "MusicVolume"
                      : (tab == TAB_SOUND) ? "SoundVolume" : NULL;
    const char *label = (tab == TAB_MUSIC) ? "MusicVolumeVal"
                      : (tab == TAB_SOUND) ? "SoundVolumeVal" : NULL;
    if (!track || !opts.sub_loaded) return;
    for (int i = 0; i < opts.sub.num_children; i++) {
        const GUIWidget *w = &opts.sub.children[i];
        if (!w->name[0]) continue;
        if (tak_stricmp(w->name, track) == 0 && w->type == GUI_WT_SLIDER)
            opts.idx_vol_track = i;
        else if (tak_stricmp(w->name, "sbutton") == 0)
            opts.idx_vol_thumb = i;
        else if (tak_stricmp(w->name, label) == 0)
            opts.idx_vol_label = i;
    }
}

/* Mouse X along the track as a percentage, measured from the thumb's
 * centre so the grab point does not jump. */
static int volume_from_mouse_x(int mx) {
    SDL_Rect bar, thumb;
    if (opts.idx_vol_track < 0 ||
        GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_vol_track, &bar) != 0)
        return volume_get();
    int tw = 0;
    if (opts.idx_vol_thumb >= 0 &&
        GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_vol_thumb, &thumb) == 0)
        tw = thumb.w;
    int travel = bar.w - tw;
    if (travel < 1) travel = 1;
    int rel = mx - bar.x - tw / 2;
    if (rel < 0) rel = 0;
    if (rel > travel) rel = travel;
    return 100 * rel / travel;
}

/* Put the thumb where the value says and write the value into the label. */
static void sync_volume_widgets(void) {
    if (!opts.sub_loaded || opts.idx_vol_track < 0) return;
    int v = volume_get();

    if (opts.idx_vol_thumb >= 0) {
        SDL_Rect bar, thumb;
        if (GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_vol_track, &bar) == 0 &&
            GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_vol_thumb, &thumb) == 0) {
            int travel = bar.w - thumb.w;
            if (travel < 1) travel = 1;
            GUIWidget *w = &opts.sub.children[opts.idx_vol_thumb];
            /* Rect, not draw position: the renderer re-applies the hotspot. */
            w->rect.x = bar.x + travel * v / 100 + (w->rect.x - thumb.x);
        }
    }
    if (opts.idx_vol_label >= 0) {
        GUIWidget *w = &opts.sub.children[opts.idx_vol_label];
        snprintf(w->display_text, sizeof(w->display_text), "%d", v);
    }
}

/* A slider that will answer: the page has one and it is not the music
 * level with the music switched off. */
static int volume_slider_live(void) {
    if (!opts.sub_rt || opts.idx_vol_track < 0) return 0;
    return volume_is_music() ? music_is_on() : sound_is_on();
}

/* ── The Resolution slider on the Visual page ────────────────────────
 * The original fills it with the display's modes from 640x480 up and
 * keeps the one picked for the battle (legacy:157541-157590,
 * legacy:157711-157721). Here the first stop is Fit, the 640x480 battle
 * screen stretched over the window, and the rest are the sizes the
 * Original scale can run at: the desktop's modes, which size the window,
 * or in a browser the page at one, two, three or four screen pixels to
 * a game pixel, and the desktop's usual sizes, scaled to fit the page. */

static int res_live(void) {
    return opts.sub_rt && opts.active_tab == TAB_VISUAL && opts.idx_res_track >= 0;
}

static int res_stops(void) { return opts.res_n + 1; }

/* A stop is current when the platform stands on it: a page stop by its
 * pixel size, or any stop by the size last asked for. A held size the
 * page happens to match stands on the page's stop, which won the list. */
static int res_is_current(const TAK_Resolution *r) {
    TAK_Platform *p = opts.platform;
    int hw = 0, hh = 0;
    TAK_Platform_HeldSize(p, &hw, &hh);
    if (r->pixel_size > 0 && r->pixel_size == TAK_Platform_PixelSize(p)) return 1;
    return r->w == hw && r->h == hh;
}

static int res_current_stop(void) {
    TAK_Platform *p = opts.platform;
    if (!p || p->scale_mode == HUD_SCALE_FIT || opts.res_n <= 0) return 0;
    for (int i = 0; i < opts.res_n; i++)
        if (res_is_current(&opts.res[i])) return i + 1;
    return 1;
}

static void res_sync_widgets(void) {
    if (!res_live()) return;
    int stops = res_stops();
    if (opts.res_stop <= 0)
        snprintf(opts.res_text, sizeof(opts.res_text), "Fit");
    else
        snprintf(opts.res_text, sizeof(opts.res_text), "%dx%d",
                 opts.res[opts.res_stop - 1].w, opts.res[opts.res_stop - 1].h);
    if (opts.idx_res_label >= 0) {
        GUIWidget *w = &opts.sub.children[opts.idx_res_label];
        snprintf(w->display_text, sizeof(w->display_text), "%s", opts.res_text);
    }
    SDL_Rect bar, thumb;
    if (opts.idx_res_thumb >= 0 &&
        GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_track, &bar) == 0 &&
        GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_thumb, &thumb) == 0) {
        int travel = bar.w - thumb.w;
        if (travel < 1) travel = 1;
        int x = stops > 1 ? travel * opts.res_stop / (stops - 1) : 0;
        GUIWidget *w = &opts.sub.children[opts.idx_res_thumb];
        w->rect.x = bar.x + x + (w->rect.x - thumb.x);
    }
}

/* Take a stop: the platform follows at once, the file only on Ok. */
static void res_apply(int stop) {
    TAK_Platform *p = opts.platform;
    if (!p) return;
    /* Windows fixes a window's DPI awareness when it opens, so on a
     * scaled display the other scale is only whole after a restart. */
    int mode = stop <= 0 ? HUD_SCALE_FIT : HUD_SCALE_ORIGINAL;
    opts.res_note = (p->started_scale >= 0 && mode != p->started_scale)
        ? "On a scaled Windows display this\ntakes full effect after a restart"
        : NULL;
    if (stop <= 0) {
        TAK_Platform_SetScaleMode(p, HUD_SCALE_FIT, p->pixel_size);
        Settings_SetStr(TAK_SETTING_SCALE, HUD_ScaleModeName(HUD_SCALE_FIT));
        return;
    }
    if (stop > opts.res_n) return;
    const TAK_Resolution r = opts.res[stop - 1];
    TAK_Platform_SetScaleMode(p, HUD_SCALE_ORIGINAL,
                              r.pixel_size > 0 ? r.pixel_size : p->pixel_size);
    Settings_SetStr(TAK_SETTING_SCALE, HUD_ScaleModeName(HUD_SCALE_ORIGINAL));
    if (r.pixel_size > 0) {
        /* A browser page stop: the page's size again, not a held one. */
        int hw = 0, hh = 0;
        TAK_Platform_HeldSize(p, &hw, &hh);
        if (hw > 0) (void)TAK_Platform_SetWindowSize(p, 0, 0);
        Settings_SetInt(TAK_SETTING_PIXEL_SIZE, r.pixel_size);
        Settings_SetInt(TAK_SETTING_SCREEN_W, 0);
        Settings_SetInt(TAK_SETTING_SCREEN_H, 0);
    } else if (res_is_current(&r) ||
               TAK_Platform_SetWindowSize(p, r.w, r.h) == 0) {
        Settings_SetInt(TAK_SETTING_SCREEN_W, r.w);
        Settings_SetInt(TAK_SETTING_SCREEN_H, r.h);
    }
}

static void res_step(int step) {
    int stop = opts.res_stop + step;
    if (stop < 0) stop = 0;
    if (stop > res_stops() - 1) stop = res_stops() - 1;
    if (stop == opts.res_stop) return;
    opts.res_stop = stop;
    res_apply(stop);
    res_sync_widgets();
}

static int res_stop_from_mouse_x(int mx) {
    SDL_Rect bar, thumb;
    int stops = res_stops();
    if (stops <= 1 ||
        GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_track, &bar) != 0)
        return opts.res_stop;
    int tw = 0;
    if (opts.idx_res_thumb >= 0 &&
        GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_thumb, &thumb) == 0)
        tw = thumb.w;
    int travel = bar.w - tw;
    if (travel < 1) travel = 1;
    int rel = mx - bar.x - tw / 2;
    if (rel < 0) rel = 0;
    if (rel > travel) rel = travel;
    return (rel * (stops - 1) + travel / 2) / travel;
}

static void find_res_widgets(int tab) {
    opts.idx_res_track = opts.idx_res_thumb = opts.idx_res_label = -1;
    opts.idx_res_dec = opts.idx_res_inc = -1;
    opts.dragging_res = 0;
    if (tab != TAB_VISUAL || !opts.sub_loaded) return;
    for (int i = 0; i < opts.sub.num_children; i++) {
        const GUIWidget *w = &opts.sub.children[i];
        if (tak_stricmp(w->name, "ScreenSizeSlider") == 0 && w->type == GUI_WT_SLIDER)
            opts.idx_res_track = i;
        else if (tak_stricmp(w->name, "sbutton") == 0)
            opts.idx_res_thumb = i;
        else if (tak_stricmp(w->name, "ScreenSizeVal") == 0)
            opts.idx_res_label = i;
        else if (tak_stricmp(w->name, "decbutton") == 0)
            opts.idx_res_dec = i;
        else if (tak_stricmp(w->name, "incbutton") == 0)
            opts.idx_res_inc = i;
    }
    opts.res_n = TAK_Platform_Resolutions(opts.platform, opts.res,
                                          (int)(sizeof(opts.res) / sizeof(opts.res[0])));
    opts.res_stop = res_current_stop();
    res_sync_widgets();
}

/* Leaving the dialog. Ok keeps what the pages did, Cancel puts back what
 * they found. Both the buttons and the keys come through here. */
static void options_confirm(void) {
    Settings_Save();
    opts.pending_nextstate = opts.return_state;
}

static void options_cancel(void) {
    settings_revert();
    /* The key dialog's Ok wrote the file with this dialog's changes in
     * it, so what was put back has to be written too. */
    if (opts.keys_saved) Settings_Save();
    opts.pending_nextstate = opts.return_state;
}

/* The placeholder travels with the shell, so a tab does too. */
static void place_sub(void) {
    if (!opts.sub_rt) return;
    int dx = 0, dy = 0;
    GUIWidget *slot = GUIDialog_FindByName(&opts.shell,
                                           "PlaceHolderForOptionPages");
    if (slot) {
        dx = slot->rect.x - opts.sub.root.rect.x;
        dy = slot->rect.y - opts.sub.root.rect.y;
    }
    GUIRuntime_SetOffset(opts.sub_rt, dx + opts.off_x, dy + opts.off_y);
}

/* Opened from a battle the panel stands in the middle of the play area,
 * opened from the menu in the middle of the screen. The play area moves
 * with the battle's size, so every frame places it again. */
static void place_dialog(void) {
    SDL_Rect area;
    HUD_DialogArea(&area);
    GUI_CenterOffset(&opts.shell, area, &opts.off_x, &opts.off_y);
    GUIRuntime_SetOffset(opts.shell_rt, opts.off_x, opts.off_y);
    place_sub();
}

/* Load the sub-dialog for the given tab. Replaces any previous sub.
 * The sub uses coordinates relative to its own root (e.g. its widgets
 * live at x=52..363 with root at (52,49)). Shift them so they draw
 * inside the outer shell's content area by applying a runtime offset
 * equal to the shell's root origin. */
static int load_tab(int tab) {
    if (tab < 0 || tab >= TAB_COUNT) return -1;
    if (opts.sub_rt) { GUIRuntime_Destroy(opts.sub_rt); opts.sub_rt = NULL; }
    if (opts.sub_loaded) { GUIDialog_Free(&opts.sub); opts.sub_loaded = 0; }

    if (GUIDialog_Load(&opts.sub, tab_gui[tab]) != 0) {
        fprintf(stderr, "Options: sub-dialog %s missing (tab renders as blank panel)\n",
                tab_gui[tab]);
        return -1;
    }
    if (tab == TAB_VISUAL) {
        const char *const rows[] = {"Shading", "Shadows", "AntiAliasing"};
        const char *const right[] = {"ShowDamage", "ShowBlood", "HardwareCursor"};
        if (!GUIDialog_FindByName(&opts.sub, "RollingFog"))
            GUIDialog_AddOptionRow(&opts.sub, right, 3, "RollingFog", "Rolling Fog",
                                    "Drifting clouds over explored ground in Classic and 3D.");
        if (!GUIDialog_FindByName(&opts.sub, "VolumetricFog"))
            GUIDialog_AddOptionRow(&opts.sub, rows, 3, "VolumetricFog", "Volumetric Fog",
                                    "Layer mist over the 3D fog of war. Sight stays the same.");
    }
    opts.sub_loaded = 1;
    opts.sub_rt = GUIRuntime_Create(&opts.sub);

    /* Each sub-dialog is authored at its own place on the screen, but all
     * four are the size of the shell's PlaceHolderForOptionPages widget
     * (311x172) and belong inside it. Shift each one by the difference
     * between where the placeholder sits and where the sub-dialog's root
     * was authored, so every tab lands in the same frame.
     *
     * Observed in the shipped data: the placeholder is at 165,187 and the
     * roots are Interface 52,49 / Music 167,148 / Sound 88,119, which is
     * why a fixed offset cannot serve them all. */
    place_sub();

    opts.active_tab = tab;

    /* The chosen tab stays pushed in: frame 1 is the selected art, and the
     * others go back to the plain frame 2 by clearing their override. */
    for (int t = 0; t < TAB_COUNT; t++) {
        GUIRuntime_SetFrameOverride(opts.shell_rt, tab_widget_name[t],
                                    t == tab ? 1 : -1);
    }

    find_volume_widgets(tab);
    sync_volume_widgets();
    opts.dragging_volume = 0;
    find_res_widgets(tab);
    sync_music_checkbox();
    sync_sound_checkboxes();

    sync_visual_checkboxes();
    return 0;
}

/* Where the Key Binds plate stands: on the parchment under the pane,
 * right of the Interface page's shield. A dark plate, since the game's
 * small fonts are all light. */
#define KEY_LINE_TEXT "Key Binds"

static int key_line_rect(SDL_Rect *out) {
    if (opts.active_tab != TAB_INTERFACE || !opts.line_font) return 0;
    const GUIWidget *slot = GUIDialog_FindByName(&opts.shell,
                                                 "PlaceHolderForOptionPages");
    if (!slot) return 0;
    out->x = slot->rect.x + opts.off_x + 198;
    out->y = slot->rect.y + opts.off_y + 136;
    out->w = Font_MeasureString(opts.line_font, KEY_LINE_TEXT) + 16;
    out->h = 18;
    return 1;
}

static void open_key_binds(void) {
    if (KeyScreen_Open() == 0) opts.keys_open = 1;
}

/* Where the player's files are, read only, under the Key Binds plate.
 * Our own addition: the original kept them in its install folder. A
 * browser keeps them in the page and has no folder to show. */
#define FILES_LINE_LABEL "Files: "
#define FILES_LINE_W     312
#define FILES_X          0

static int files_line_rect(SDL_Rect *out) {
#ifdef __EMSCRIPTEN__
    (void)out;
    return 0;
#else
    SDL_Rect keys;
    if (!key_line_rect(&keys)) return 0;
    const GUIWidget *slot = GUIDialog_FindByName(&opts.shell,
                                                 "PlaceHolderForOptionPages");
    out->x = slot->rect.x + opts.off_x + FILES_X;
    out->y = keys.y + keys.h + 6;
    out->w = FILES_LINE_W;
    out->h = 18;
    return 1;
#endif
}

static const char *files_line_full(void) {
    static char line[1200];
    snprintf(line, sizeof line, FILES_LINE_LABEL "%s", Paths_PrefDir());
    return line;
}

/* The line as drawn: a path too wide loses its start, not its end,
 * since the end names the folder. Whole folders go first. */
static const char *files_line_fitted(int max_w) {
    static char fit[1200];
    const char *path = Paths_PrefDir();
    snprintf(fit, sizeof fit, "%s", files_line_full());
    for (int whole = 1; whole >= 0; whole--) {
        for (size_t cut = 0; path[cut] &&
             Font_MeasureString(opts.line_font, fit) > max_w; cut++) {
            if (whole && ((path[cut] != '/' && path[cut] != '\\') ||
                          !path[cut + 1])) continue;
            if (((unsigned char)path[cut] & 0xC0) == 0x80) continue;
            snprintf(fit, sizeof fit, FILES_LINE_LABEL "...%s", path + cut);
        }
    }
    return fit;
}

/* The browser's counterpart, two plates where the line would be: the
 * whole profile out to one file, and one read back in. The page does
 * the files (web/shell.html), the game's own boxes say what happens. */
static const char *const k_profile_text[2] = { "Export Profile", "Import Profile" };

static int profile_plate_rect(int which, SDL_Rect *out) {
#ifdef __EMSCRIPTEN__
    SDL_Rect keys;
    if (!key_line_rect(&keys)) return 0;
    /* An import reloads the page, which a battle or a room would not
     * survive, so it is offered from the main menu only. */
    if (which == 1 && opts.return_state != GAMESTATE_MENU) return 0;
    const GUIWidget *slot = GUIDialog_FindByName(&opts.shell,
                                                 "PlaceHolderForOptionPages");
    out->x = slot->rect.x + opts.off_x;
    out->y = keys.y + keys.h + 6;
    out->h = 18;
    for (int i = 0; i <= which; i++) {
        if (i) out->x += out->w + 8;
        out->w = Font_MeasureString(opts.line_font, k_profile_text[i]) + 16;
    }
    return 1;
#else
    (void)which; (void)out;
    return 0;
#endif
}

#ifdef __EMSCRIPTEN__
EM_JS(void, web_profile_start, (int inward), {
    if (typeof Module !== 'undefined' && Module.okProfile) Module.okProfile(inward ? 'import' : 'export');
});
/* What the page has to say: 0 nothing, 1 a note, 2 a question, 3 a
 * note before the page reloads into an imported profile. */
EM_JS(int, web_profile_poll, (char *out, int cap), {
    var s = (typeof Module !== 'undefined') && Module.okProfileSay;
    if (!s || !s.text) return 0;
    Module.okProfileSay = null;
    stringToUTF8(s.text, out, cap);
    return s.ask ? 2 : s.reload ? 3 : 1;
});
EM_JS(void, web_profile_answer, (int yes), {
    if (typeof Module !== 'undefined' && Module.okProfileAnswer) Module.okProfileAnswer(!!yes);
});
EM_JS(void, web_profile_reload, (void), {
    if (typeof Module !== 'undefined' && Module.okProfileReload) Module.okProfileReload();
    else location.reload();
});
/* Which plate the pointer is on, so the page can open the file chooser
 * inside the browser's own release event, which Safari insists on. */
EM_JS(void, web_profile_hover, (int which), {
    if (typeof Module !== 'undefined') Module.okProfileHover = which;
});
#endif

static void profile_hover(int which) {
    if (which == opts.profile_hover) return;
    opts.profile_hover = which;
#ifdef __EMSCRIPTEN__
    web_profile_hover(which);
#endif
}

/* Put up whatever the page has to say, once nothing else is up. */
static void profile_take_word(void) {
#ifdef __EMSCRIPTEN__
    if ((opts.profile_box && opts.profile_box != 4) || opts.keys_open) return;
    char say[256];
    int kind = web_profile_poll(say, (int)sizeof say);
    if (kind == 0) return;
    if (kind == 3) {
        /* The files under the game changed, so nothing older in memory
         * may be written over them before the reload. */
        Settings_Load();
        Keybinds_Init();
        settings_snapshot();
    }
    int rc = kind == 2 ? MessageBox_OpenYesNo(say) : MessageBox_Open(say);
    if (rc == 0 || MessageBox_IsOpen()) opts.profile_box = kind;
    else if (opts.profile_box == 4) opts.profile_box = 0;
#endif
}

static void profile_answered(int answer) {
    int box = opts.profile_box;
    opts.profile_box = 0;
#ifdef __EMSCRIPTEN__
    if (box == 2) web_profile_answer(answer == 1);
    /* Nothing is written until the page says the import is in, and
     * nothing after: the page reloads. */
    if ((box == 2 && answer == 1) || box == 3) opts.profile_box = 4;
    if (box == 3) web_profile_reload();
#else
    (void)answer; (void)box;
#endif
}

static void profile_press(int which) {
#ifdef __EMSCRIPTEN__
    web_profile_start(which);
#else
    (void)which;
#endif
}

static const char *files_line_help(void) {
    switch (Paths_DataFrom()) {
    case PATHS_DATA_PORTABLE: return "Saves, settings and progress, as portable.ini says";
    case PATHS_DATA_ARG:      return "Saves, settings and progress, as --data-dir says";
    case PATHS_DATA_PLATFORM: return "Saves, settings and progress. Put portable.ini\n"
                                     "beside the game to keep them with it (README)";
    default:                  return "Saves, settings and progress";
    }
}

int Options_Init(TAK_Platform *platform) {
    int prev_return = opts.return_state;
    memset(&opts, 0, sizeof(opts));
    opts.platform = platform;
    opts.return_state = prev_return > 0 ? prev_return : GAMESTATE_MENU;
    opts.pending_nextstate = -1;
    opts.active_tab = -1;
    opts.profile_hover = -2;

    if (GUIDialog_Load(&opts.shell, "data/guis/options.gui") != 0) {
        fprintf(stderr, "Options: failed to parse options.gui\n");
        return -1;
    }
    opts.shell_rt = GUIRuntime_Create(&opts.shell);
    if (!opts.shell_rt) { GUIDialog_Free(&opts.shell); return -1; }

    place_dialog();

    settings_snapshot();

    opts.tooltip_font = Font_Load("data/fonts/b_times new roman (100b)",
                                   UI_RGBAFormat());
    opts.line_font = Font_Load("data/fonts/b_times new roman (100)", UI_RGBAFormat());
    /* A key held from the press that opened the dialog is not a press. */
    opts.prev_enter = opts.prev_esc = opts.prev_mouse = 1;

    if (opts.return_state == GAMESTATE_MENU)
        opts.backdrop = load_menu_backdrop();

    /* Default tab: Interface. */
    load_tab(TAB_INTERFACE);

    opts.initialized = 1;
    return 0;
}

void Options_Shutdown(void) {
    if (!opts.initialized) return;
    if (opts.profile_box && opts.profile_box != 4) {
        MessageBox_Close();
#ifdef __EMSCRIPTEN__
        if (opts.profile_box == 2) web_profile_answer(0);
#endif
    }
    profile_hover(-1);
    if (opts.keys_open)    KeyScreen_Close();
    if (opts.line_font)    Font_Free(opts.line_font);
    if (opts.sub_rt)       GUIRuntime_Destroy(opts.sub_rt);
    if (opts.shell_rt)     GUIRuntime_Destroy(opts.shell_rt);
    if (opts.tooltip_font) Font_Free(opts.tooltip_font);
    if (opts.sub_loaded)   GUIDialog_Free(&opts.sub);
    if (opts.backdrop)     tak_free(opts.backdrop);
    GUIDialog_Free(&opts.shell);
    int saved = opts.return_state;
    memset(&opts, 0, sizeof(opts));
    opts.return_state = saved;
}

int Options_Tick(TAK_Platform *platform, float frame_dt) {
    (void)frame_dt;
    if (!opts.initialized) return GAMESTATE_OPTIONS;
    place_dialog();

    int wx, wy, mx, my;
    SDL_GetMouseState(&wx, &wy);
    if (!TAK_Platform_MapMouseToCanvas(platform, wx, wy, &mx, &my)) {
        mx = -1; my = -1;
    }
    int mouse_down = SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_LEFT);
    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    int enter = keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER];
    int esc = keys[SDL_SCANCODE_ESCAPE] != 0;

    /* The key dialog stands where this one does and owns the frame. The
     * frame it closes on is drawn here with no input, so the press that
     * closed it presses nothing of this dialog's. */
    if (opts.keys_open) {
        SDL_Surface *under = UI_Offscreen();
        if (opts.backdrop) Blit_RGBA(under, 0, 0, opts.backdrop, 640, 480);
        if (KeyScreen_Tick(platform) && KeyScreen_IsOpen()) {
            UI_Present(platform);
            return GAMESTATE_OPTIONS;
        }
        opts.keys_open = 0;
        if (KeyScreen_Kept()) opts.keys_saved = 1;
        mx = -1; my = -1;
        mouse_down = 0;
        opts.prev_enter = opts.prev_esc = 1;
        opts.prev_mouse = 0;
    }
    int enter_edge = enter && !opts.prev_enter;
    int esc_edge = esc && !opts.prev_esc;
    if (mouse_down && !opts.prev_mouse) opts.press_seen = 1;
    int release = !mouse_down && opts.prev_mouse && opts.press_seen;
    if (!mouse_down) opts.press_seen = 0;
    opts.prev_enter = enter;
    opts.prev_esc = esc;
    opts.prev_mouse = mouse_down != 0;

    /* A box over the dialog has the input, and the dialog draws under it. */
    profile_take_word();
    int box_mx = mx, box_my = my, box_down = mouse_down;
    int box_enter = enter_edge, box_esc = esc_edge;
    if (opts.profile_box) {
        mx = my = -1;
        mouse_down = 0;
        enter_edge = esc_edge = release = 0;
    }

    /* Volume slider: grabbing the track drags the value, and it follows
     * the pointer until the button comes up. The zone is a few pixels
     * proud of the track so the grab does not need pixel accuracy. */
    if (volume_slider_live()) {
        SDL_Rect bar;
        if (GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_vol_track, &bar) == 0) {
            SDL_Point pt = { mx, my };
            SDL_Rect zone = { bar.x - 4, bar.y - 4, bar.w + 8, bar.h + 8 };
            if (mouse_down && !opts.dragging_volume && SDL_PointInRect(&pt, &zone))
                opts.dragging_volume = 1;
            if (!mouse_down) opts.dragging_volume = 0;
            if (opts.dragging_volume) {
                volume_set(volume_from_mouse_x(mx));
                sync_volume_widgets();
            }
        }
    }

    /* The Resolution slider drags the same way, but a desktop window
     * only takes the size when the button comes up. */
    if (res_live()) {
        SDL_Rect bar;
        if (GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_track, &bar) == 0) {
            SDL_Point pt = { mx, my };
            SDL_Rect zone = { bar.x - 4, bar.y - 4, bar.w + 8, bar.h + 8 };
            /* The arrows sit on the track and step it on their own. */
            SDL_Rect arrow;
            int on_arrow = 0;
            if (opts.idx_res_dec >= 0 &&
                GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_dec, &arrow) == 0 &&
                SDL_PointInRect(&pt, &arrow)) on_arrow = 1;
            if (opts.idx_res_inc >= 0 &&
                GUIRuntime_WidgetDrawRect(opts.sub_rt, opts.idx_res_inc, &arrow) == 0 &&
                SDL_PointInRect(&pt, &arrow)) on_arrow = 1;
            if (mouse_down && !opts.dragging_res && !on_arrow &&
                SDL_PointInRect(&pt, &zone))
                opts.dragging_res = 1;
            if (opts.dragging_res && mouse_down) {
                opts.res_stop = res_stop_from_mouse_x(mx);
                res_sync_widgets();
            } else if (opts.dragging_res) {
                opts.dragging_res = 0;
                if (opts.res_stop != res_current_stop()) res_apply(opts.res_stop);
                opts.res_stop = res_current_stop();
                res_sync_widgets();
            }
        }
    }

    /* ── Shell clicks first (tab buttons + Cancel/OK) ────────────── */
    char shell_click[64];
    int s_got = GUIRuntime_Update(opts.shell_rt, mx, my, mouse_down,
                                    shell_click, sizeof(shell_click));
    if (s_got) {
        if (tak_stricmp(shell_click, "Ok") == 0) {
            options_confirm();
        } else if (tak_stricmp(shell_click, "Cancel")   == 0 ||
                   tak_stricmp(shell_click, "Previous") == 0) {
            options_cancel();
        } else {
            for (int t = 0; t < TAB_COUNT; t++) {
                if (tak_stricmp(shell_click, tab_widget_name[t]) == 0) {
                    load_tab(t);
                    break;
                }
            }
        }
    }

    /* ── Sub-dialog clicks (volume sliders, checkboxes, etc.) ───── */
    if (opts.sub_rt) {
        char sub_click[64];
        int sub_got = GUIRuntime_Update(opts.sub_rt, mx, my, mouse_down,
                                         sub_click, sizeof(sub_click));
        if (sub_got && !handle_sub_click(sub_click)) {
            fprintf(stderr, "Options[%s]: '%s' not wired\n",
                    tab_label[opts.active_tab], sub_click);
        }
    }

    /* The Key Binds plate is no widget, so it is a rect and a release. */
    SDL_Rect key_line;
    int on_key_line = 0;
    if (key_line_rect(&key_line)) {
        SDL_Point pt = { mx, my };
        on_key_line = SDL_PointInRect(&pt, &key_line);
        if (on_key_line && release && !opts.dragging_volume && !opts.dragging_res)
            open_key_binds();
    }
    SDL_Rect files_line;
    int on_files_line = 0;
    if (files_line_rect(&files_line)) {
        SDL_Point pt = { mx, my };
        on_files_line = SDL_PointInRect(&pt, &files_line);
    }
    SDL_Rect profile_plate[2];
    int on_profile = -1;
    for (int i = 0; i < 2; i++) {
        if (!profile_plate_rect(i, &profile_plate[i])) break;
        SDL_Point pt = { mx, my };
        if (SDL_PointInRect(&pt, &profile_plate[i])) on_profile = i;
    }
    profile_hover(on_profile);
    if (on_profile >= 0 && release && !opts.dragging_volume && !opts.dragging_res)
        profile_press(on_profile);

    /* The help strip spells the keys out: `#enter#Ok#esc#Cancel`. They
     * answer on the press, and a dialog over this one takes it first. */
    if (opts.keys_open)  { /* its first frame is the next one */ }
    else if (esc_edge)   options_cancel();
    else if (enter_edge) options_confirm();

    /* ── Render ──────────────────────────────────────────────────── */
    SDL_Surface *off = UI_Offscreen();
    if (opts.backdrop) {
        Blit_RGBA(off, 0, 0, opts.backdrop, 640, 480);
    } else if (opts.return_state == GAMESTATE_MENU) {
        SDL_Rect full = { 0, 0, 640, 480 };
        SDL_FillRect(off, &full, SDL_MapRGBA(off->format, 24, 24, 32, 255));
    }
    /* Opened from a battle or the lobby the panel is created in place
     * over it and paints no backdrop of its own (legacy:157830-157836,
     * legacy:137340-137347). */

    GUIRuntime_Render(opts.shell_rt);
    if (opts.sub_rt) GUIRuntime_Render(opts.sub_rt);
    if (key_line_rect(&key_line)) {
        SDL_Rect face = { key_line.x + 1, key_line.y + 1, key_line.w - 2, key_line.h - 2 };
        SDL_FillRect(off, &key_line, SDL_MapRGBA(off->format, 84, 78, 58, 255));
        SDL_FillRect(off, &face, on_key_line ? SDL_MapRGBA(off->format, 74, 62, 40, 255)
                                             : SDL_MapRGBA(off->format, 33, 28, 18, 255));
        Font_DrawString(opts.line_font, off, key_line.x + 8,
                        Font_CenterY(opts.line_font, key_line.y, key_line.h), KEY_LINE_TEXT);
    }
    for (int i = 0; i < 2; i++) {
        SDL_Rect r;
        if (!profile_plate_rect(i, &r)) break;
        SDL_Rect face = { r.x + 1, r.y + 1, r.w - 2, r.h - 2 };
        SDL_FillRect(off, &r, SDL_MapRGBA(off->format, 84, 78, 58, 255));
        SDL_FillRect(off, &face, on_profile == i ? SDL_MapRGBA(off->format, 74, 62, 40, 255)
                                                 : SDL_MapRGBA(off->format, 33, 28, 18, 255));
        Font_DrawString(opts.line_font, off, r.x + 8,
                        Font_CenterY(opts.line_font, r.y, r.h), k_profile_text[i]);
    }
    if (files_line_rect(&files_line)) {
        /* The plate's face without its rim: read, never pressed. */
        SDL_FillRect(off, &files_line, SDL_MapRGBA(off->format, 33, 28, 18, 255));
        Font_DrawString(opts.line_font, off, files_line.x + 8,
                        Font_CenterY(opts.line_font, files_line.y, files_line.h),
                        files_line_fitted(files_line.w - 16));
    }

    /* Tooltip for hovered widget on whichever layer. It goes in the dialog's
     * own HelpText widget, centred in it, the way the main menu does it — the
     * panel already has the dark strip painted, so nothing is drawn behind the
     * text. */
    if (opts.tooltip_font) {
        const GUIWidget *hw = GUIRuntime_HoveredWidget(opts.sub_rt);
        if (!hw || !hw->tooltip[0]) hw = GUIRuntime_HoveredWidget(opts.shell_rt);
        const char *help = (hw && hw->tooltip[0]) ? hw->tooltip
                         : (opts.active_tab == TAB_VISUAL ? opts.res_note : NULL);
        if (on_key_line) help = "Choose the keys of the battle";
        if (on_files_line) help = files_line_help();
        if (on_profile == 0) help = "Saves, settings and progress to one file,\nto keep or to carry to another browser";
        if (on_profile == 1) help = "Load a profile file made by Export Profile\nin this or another browser";
        if (opts.profile_box == 4) help = "Loading the profile";
        if (help && help[0]) {
            const GUIWidget *slot = GUIDialog_FindByName(&opts.shell, "HelpText");
            /* A line at a time, each centred, the block centred too. */
            char text[128];
            snprintf(text, sizeof(text), "%s", help);
            int lines = 1;
            for (const char *c = text; *c; c++) lines += *c == '\n';
            int lh = Font_LineHeight(opts.tooltip_font);
            int cy = slot ? slot->rect.y + opts.off_y : 390;
            int ch = slot ? slot->rect.h : 28;
            int ty = Font_CenterY(opts.tooltip_font, cy, ch) - (lines - 1) * lh / 2;
            SDL_Rect strip = slot ? (SDL_Rect){ slot->rect.x + opts.off_x, cy,
                                                slot->rect.w, ch }
                                  : (SDL_Rect){ 0, cy, 640, ch };
            for (char *line = text; line; ) {
                char *next = strchr(line, '\n');
                if (next) *next++ = 0;
                Font_DrawLineInBox(opts.tooltip_font, off, strip, ty, 1, line);
                ty += lh;
                line = next;
            }
        }
    }

    if (opts.profile_box && opts.profile_box != 4) {
        int answer = MessageBox_Tick(box_mx, box_my, box_down != 0, box_enter, box_esc);
        if (answer) profile_answered(answer);
    }

    UI_Present(platform);

    int next = (opts.pending_nextstate >= 0) ? opts.pending_nextstate
                                             : GAMESTATE_OPTIONS;
    opts.pending_nextstate = -1;
    return next;
}

int Options_ClickWidget(const char *name) {
    if (!opts.initialized || !name) return 0;
    for (int i = 0; i < TAB_COUNT; i++) {
        if (tak_stricmp(name, tab_widget_name[i]) == 0) {
            load_tab(i);
            return 1;
        }
    }
    if (tak_stricmp(name, "Ok") == 0)     { options_confirm(); return 1; }
    if (tak_stricmp(name, "Cancel") == 0) { options_cancel();  return 1; }
    return handle_sub_click(name);
}

const char *Options_DebugFilesLine(void) {
    SDL_Rect r;
    return opts.initialized && files_line_rect(&r) ? files_line_full() : "";
}

const char *Options_DebugHelpNote(void) {
    return opts.res_note ? opts.res_note : "";
}

int Options_DebugVolume(void) {
    if (!opts.initialized || opts.idx_vol_track < 0) return -1;
    return volume_get();
}

int Options_DebugSetVolume(int percent) {
    if (!opts.initialized || !volume_slider_live()) return 0;
    volume_set(percent);
    sync_volume_widgets();
    return 1;
}
