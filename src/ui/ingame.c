/*
 * ingame.c -- In-game screen (GAMESTATE_IN_GAME).
 *
 * Phase B scope: renders terrain at the GameWorld's current camera
 * position. ESC exits to menu. No simulation, no HUD, no mouse scroll
 * yet (step 9 adds camera input).
 */

#include "tak_ingame.h"
#include "tak_savegame.h"
#include "tak_settings.h"
#include "tak_cursor.h"
#include "tak_gameloop.h"
#include "tak_game_speed.h"
#include "tak_ingame_debug.h"
#include "tak_ingame_keys.h"
#include "tak_keybinds.h"
#include "tak_translate.h"
#include "tak_world.h"
#include "tak_ai.h"
#include "tak_terrain.h"
#include "tak_unit.h"
#include "tak_tex_atlas.h"
#include "tak_minimap.h"
#include "tak_message_box.h"
#include "tak_camera.h"
#include "tak_ui.h"
#include "tak_debug_panel.h"
#include "tak_hud.h"
#include "tak_hud_cursor.h"
#include "tak_click_map.h"
#include "tak_command_emit.h"
#include "tak_command_queue.h"
#include "tak_sim_hash.h"
#include "tak_net_session.h"
#include "tak_net_match.h"
#include "tak_replay_session.h"
#include "tak_fog.h"
#include "tak_features.h"
#include "tak_font.h"
#include "tak_hud_text.h"
#include "tak_game_sound.h"
#include "tak_ambient.h"
#include "tak_end_screen.h"
#include "tak_ingame_menu.h"
#include "tak_chat.h"
#include "tak_console_cmd.h"
#include "tak_gui.h"
#include "tak_blit.h"
#include "tak_perf_probe.h"
#include "tak_view.h"
#include "tak_view3d.h"
#include "tak_view_shake.h"
#include "tak_mission_script.h"
#include "tak_map_scenario.h"
#include "tak_briefing.h"
#include "tak_music.h"
#include "tak_order_overlay.h"
#include "tak_build_line.h"
#include "tak_story.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    int initialized;
    /* Edge-detected key state for the M4 debug hotkeys. SDL's
     * GetKeyboardState gives us "currently down"; we want "just
     * pressed this frame" so a single tap doesn't fire 60 times.
     * One byte per scancode we care about, snapshotted last frame. */
    uint8_t prev_keys[SDL_NUM_SCANCODES];
    uint8_t prev_left;
    uint8_t prev_right;
    /* Marquee drag-select state. Tracking starts on a left press over
     * the game world; it becomes an active marquee once the cursor
     * moves past a small threshold (so plain clicks stay clicks). The
     * anchor is stored in WORLD space so camera scroll mid-drag keeps
     * the box pinned to the terrain, like legacy. */
    uint8_t drag_tracking;
    uint8_t drag_active;
    int     drag_start_wx, drag_start_wy;     /* window coords, threshold test */
    int32_t drag_world_x, drag_world_y;       /* world-space anchor corner */
    uint8_t drag_no_monarch;                  /* M was down on some frame of it */
    /* Load kept armed by an order given with Shift held, until Shift
     * is let go (legacy:243768-243771). */
    uint8_t shift_hold;
    /* The button a look through the minimap is held on, 0 for none. */
    uint8_t mm_look;
    /* A dialog is up and the clock has stopped. */
    uint8_t paused;
    /* What the briefing found when F2 raised it, to leave as it was. */
    uint8_t brief_resume_paused;
    /* Camera bookmarks, F5 to F8. They last the battle and are not saved. */
    struct { int32_t x, y; uint8_t set; } bookmark[4];
    /* Ctrl+D's question is up, and whether the clock ran before it. */
    uint8_t sd_ask;
    uint8_t sd_was_paused;
    uint8_t sd_prev_enter, sd_prev_esc;
    uint8_t catching_up;   /* this frame ran extra ticks to catch the match up */
    /* Rebuilt by a resync and replaying behind a plate, at least to the
     * tick the old world had reached. */
    uint8_t rejoining;
    uint32_t rejoin_until;
    uint32_t seat_gone_ticks;
    /* Who played each seat at the last tick, and the line that says a
     * seat changed hands, with the tick it changed on. */
    uint8_t  seat_kind[TAK_MAX_PLAYERS];
    uint8_t  seat_kind_known;
    char     seat_notice[96];
    uint32_t seat_notice_tick;
    /* The banner: the label of victorytext.gui / defeattext.gui in
     * its 48 px face, centred over the play area. */
    Font *banner_font;
    char  banner_victory[32];
    char  banner_defeat[32];
    /* A skirmish the local seat lost, played on for it to watch. */
    uint8_t play_on;
    /* The local seat was beaten and watches the battle run on, from
     * this tick. */
    uint8_t beaten;
    int beaten_tick;
    /* The seat this machine plays, whichever view Tab shows. */
    int own_seat;
    /* Each player had units on the map at the last look, for the line
     * that says they have fallen. */
    uint8_t had_units[TAK_MAX_PLAYERS + 1];
    /* The view that draws the world and maps the pointer: the classic
     * renderer, or the 3D view while it is toggled on. */
    const TAK_View *view;
    uint8_t view3d;
    /* When the notice shown on entering the 3D view expires,
     * in SDL ticks. Wall time, so the frame rate cannot change
     * how long it is readable. */
    uint32_t view3d_notice_until;
    TAK_Platform *platform;
    /* The play area the last frame had, 0 before the first. */
    int32_t last_view_w, last_view_h;
} ig;

/* A battle asked to open in the 3D view (the --view3d flag). */
static int g_request_view3d;

/* InGame_Tick left the battle for a resync, not for good. */
static int ig_resync;

int InGame_TakeResync(void) {
    int r = ig_resync;
    ig_resync = 0;
    return r;
}

/* InGame_Tick left the battle because the link to the relay went. */
static int ig_reconnect;
/* This frame runs because animation frames stopped. */
static int ig_frames_stalled;

void InGame_SetFramesStalled(int on) { ig_frames_stalled = on; }

int InGame_TakeReconnect(void) {
    int r = ig_reconnect;
    ig_reconnect = 0;
    return r;
}

/* The link went under a battle still being played, not one the server
 * refused, halted or saw out. */
static int ig_link_lost(const GameWorld *world) {
    const TAK_NetClient *c = NetSession_Client();
    if (!c || NetSession_State() != NET_SESSION_FAILED) return 0;
    if (c->state == TAK_NC_REFUSED || c->pace.reason == TAK_PACE_DESYNC_HALT) return 0;
    return !world->skirmish_game_over && !world->skirmish_stats_open;
}

/* A link that keeps going is not chased forever: three times in five
 * minutes, then the battle says the connection was lost. */
#define IG_RECONNECTS     3
#define IG_RECONNECT_MS   (5u * 60u * 1000u)
static uint64_t ig_reconnected_ms[IG_RECONNECTS];

static int ig_may_reconnect(uint64_t now_ms) {
    uint64_t oldest = ig_reconnected_ms[0];
    if (oldest && now_ms - oldest < IG_RECONNECT_MS) return 0;
    memmove(ig_reconnected_ms, ig_reconnected_ms + 1,
            (IG_RECONNECTS - 1) * sizeof ig_reconnected_ms[0]);
    ig_reconnected_ms[IG_RECONNECTS - 1] = now_ms ? now_ms : 1;
    return 1;
}

void InGame_SetRejoining(uint32_t until_tick) {
    ig.rejoining = 1;
    ig.rejoin_until = until_tick;
}

static const TAK_View *ig_view(void) {
    if (!ig.view) ig.view = View_Classic();
    return ig.view;
}

/* Long enough to read twice, in milliseconds. */
#define IG_VIEW3D_NOTICE_MS 6000u

/* What the play area says while the notice stands. */
static const char *g_view3d_notice_text;
static const char k_view3d_entered[] =
    "3D view, experimental. Press V for the classic view.";
static const char k_view3d_refused[] =
    "The 3D view needs OpenGL, which this machine could not provide.";

/* Switch views in place. The world, the selection and every order in
 * flight are untouched: only what draws it and what the pointer maps
 * through change. Returns 1 when the view asked for is the one up. */
int InGame_SetView3D(int on) {
    GameWorld *world = World_Get();
    on = on ? 1 : 0;
    if (on == ig.view3d) return 1;
    if (on) {
        const TAK_View *v3 = View_3D();
        if (!View3D_IsReady() && v3->init(ig.platform) != 0) {
            g_view3d_notice_text = k_view3d_refused;
            ig.view3d_notice_until =
                SDL_GetTicks() + IG_VIEW3D_NOTICE_MS;
            return 0;
        }
        View3D_EnterFrom(world);
        ig.view = v3;
        ig.view3d = 1;
        HUD_SetBuildGhostHook(View3D_SetBuildGhost);
        HUD_SetBuildTurning(1);
        g_view3d_notice_text = k_view3d_entered;
        ig.view3d_notice_until = SDL_GetTicks() + IG_VIEW3D_NOTICE_MS;
    } else {
        View3D_LeaveTo(world);
        ig.view = View_Classic();
        ig.view3d = 0;
        HUD_SetBuildGhostHook(NULL);
        /* No camera turns in 2D, so neither does the ghost. */
        HUD_SetBuildTurning(0);
        g_view3d_notice_text = NULL;
        ig.view3d_notice_until = 0;
    }
    fprintf(stderr, "View: %s\n", ig.view->name);
    return 1;
}

int InGame_IsView3D(void) { return ig.view3d; }

void InGame_RequestView3D(int on) { g_request_view3d = on ? 1 : 0; }

/* Order-ack voice: legacy Unit_PlayOrderAck (legacy:221247-221281)
 * plays a sound class action on every player-issued order: attack,
 * guard, patrol, Move, select, anything else "default". It is a flat
 * centre-panned play, never positioned. The unit voiced is the first
 * of the selection that takes the order (legacy:238647). */
static void ig_play_order_ack(const GameWorld *world, const char *action) {
    int n = 0;
    (void)Units_GetSelection(&n);
    if (n <= 0 || !world) return;
    const UnitDef *def = Units_GetSelectedDef();
    if (!def || !def->soundclass[0]) return;
    GameSound_UnitVoice(def->soundclass, action);
}

/* A box select voices the last unit it took (legacy:237800-237806). */
static void ig_play_box_select_ack(void) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    if (n <= 0) return;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    int h = sel[n - 1];
    if (h < 0 || h >= count) return;
    const UnitDef *def = Units_GetDef(units[h].def_idx);
    if (!def || !def->soundclass[0]) return;
    GameSound_UnitVoice(def->soundclass, "select");
}

/* The FBI commander flag (legacy:163074), the same test the original's
 * death handler makes (legacy:227174). */
static int unit_is_commander_def(const UnitDef *def) {
    return def && def->commander;
}

static int player_team_id(const GameWorld *world, int player_id) {
    (void)world;
    /* One resolver for every lane: a team-less slot is its own side,
     * numbered past the team range (units.c). */
    return Units_PlayerTeamId(player_id);
}

static int player_slot_active(const GameWorld *world, int player_id) {
    if (!world || player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    return world->cfg.players[player_id - 1].kind != TAK_SLOT_CLOSED;
}

/* Units a player still has on the map. A dying unit counts until its
 * death sequence ends: the original's live count only drops when the
 * record is freed (legacy:227378). An eliminated player counts as none
 * (legacy:227541). */
static int player_units_present(const GameWorld *world, int player_id,
                                const Unit *units, int unit_count) {
    if (world->stats[player_id].eliminated) return 0;
    int n = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->player_id != player_id) continue;
        if (u->alive == UNIT_ALIVE_DEAD) continue;
        n++;
    }
    return n;
}

/* What a typed +IWin or +ILose makes of `seat`: its own call, or a
 * win called by an ally (1) or an enemy (-1). Another seat's +ILose
 * leaves it to fight on, unless `losses` asks, as a mission does. */
static int InGame_CalledResult(const GameWorld *world, int seat, int losses) {
    if (seat >= 1 && seat <= TAK_MAX_PLAYERS && world->console.called[seat])
        return world->console.called[seat];
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        int c = world->console.called[p];
        if (c == 0 || (c < 0 && !losses)) continue;
        return Units_PlayersAreEnemies(seat, p) ? -c : c;
    }
    return 0;
}

/* Beaten while the battle runs on: watch the whole of it as a watcher
 * does (#357), with Tab through the players' views, and give no
 * further order. Presentation only. */
static void ig_watch_beaten(int tick) {
    if (ig.beaten) return;
    ig.beaten = 1;
    ig.beaten_tick = tick;
    TAK_Match_SetBeaten();
    Fog_SetSeeAll(1);
    Units_SelectSingle(-1);
}

static int ig_spectating(void) { return TAK_Match_IsWatching() || ig.beaten; }

/* How the local seat reads the verdict (legacy:206655-206662): defeat
 * once it built something and has nothing left (legacy:240018-240028),
 * victory when the battle ends with it standing (legacy:239992-240013).
 * Presentation only, and read once. */
static void InGame_ReadVerdict(GameWorld *world, const int *present) {
    /* A watcher looks through a seat's eyes and wins or loses nothing. */
    if (TAK_Match_IsWatching()) return;
    int local = Units_LocalPlayer();
    if (!player_slot_active(world, local)) return;
    if (world->skirmish_local_result != 0) return;
    /* A typed +IWin or +ILose decides, whatever the seat has left. */
    int result = InGame_CalledResult(world, local, 0);
    if (result == 0 && present[local] == 0 && world->stats[local].units_built > 0)
        result = -1;
    else if (result == 0 && world->skirmish_game_over && present[local] > 0)
        result = 1;
    if (result == 0) return;
    world->skirmish_local_result = result;
    strncpy(world->skirmish_end_reason, result > 0 ? "Victory" : "Defeat",
            sizeof(world->skirmish_end_reason) - 1);
    fprintf(stderr, "Skirmish: %s for seat %d at tick %d\n",
            world->skirmish_end_reason, local,
            world->skirmish_elapsed_ticks);
    if (result < 0 && TAK_Match_IsLive() && !world->skirmish_game_over)
        ig_watch_beaten(world->skirmish_elapsed_ticks);
}

/* In a match the verdict goes to the server for the leaderboard: the
 * end screen's columns for every seat, and which seats still stood.
 * `present` is by player, 1 to TAK_MAX_PLAYERS, zero for a resigned one. */
void InGame_ReportMatchResult(GameWorld *world, const int *present) {
    if (!world || !TAK_Match_IsLive() || TAK_Match_Reported()) return;
    /* Decided: a reload goes to the lobby, not back into this battle. */
    Settings_SetStr("RejoinMatch", "");
    Settings_Save();
    TAK_MsgMatchResult m;
    memset(&m, 0, sizeof m);
    m.end_tick = (uint32_t)world->skirmish_end_tick;
    for (int p = 1; p <= TAK_MAX_PLAYERS && m.count < TAK_NET_SEATS; p++) {
        if (world->cfg.players[p - 1].kind == TAK_SLOT_CLOSED) continue;
        const PlayerBattleStats *st = &world->stats[p];
        m.entry[m.count].seat = (uint8_t)(p - 1);
        m.entry[m.count].standing = (uint8_t)(present[p] > 0 ? 1 : 0);
        m.entry[m.count].eliminated = (uint8_t)(st->eliminated ? 1 : 0);
        m.entry[m.count].units_built = st->units_built;
        m.entry[m.count].kills = st->kills;
        m.entry[m.count].losses = st->losses;
        m.entry[m.count].score = st->score;
        m.entry[m.count].last_alive_tick = st->last_alive_tick;
        m.count++;
    }
    /* A watcher's report is not evidence, so it has no record to show. */
    if (TAK_Match_ReportResult(&m) == 0 && TAK_Match_Seat() < TAK_NET_SEATS)
        NetSession_OfferLeaderboard();
}

/* The DEATHn lines a fallen player is announced with, read before the
 * battle runs. */
static TranslateTable g_death_lines;

/* A player whose last unit is gone is announced in the message list
 * with one DEATHn line, the player's name in it, in a skirmish or a
 * match (legacy:206939-207005, legacy:227378-227387). The original
 * picks the line with the C library's rand. Ours takes the tick and
 * the seat, so every machine shows the same line. */
static void InGame_AnnounceFallen(const GameWorld *world, int player_id) {
    char key[16];
    int lines = 0;
    for (;;) {
        snprintf(key, sizeof key, "DEATH%d", lines + 1);
        if (!Translate_Find(&g_death_lines, key)) break;
        lines++;
    }
    if (lines == 0) return;
    snprintf(key, sizeof key, "DEATH%d",
             1 + (int)(((uint32_t)world->skirmish_elapsed_ticks +
                        (uint32_t)player_id) % (uint32_t)lines));
    const char *form = Translate_Find(&g_death_lines, key);
    const char *name = world->cfg.players[player_id - 1].name;
    if (!name[0]) name = "Player";
    /* The line names the player where it says %s. */
    char line[CHAT_TEXT_MAX];
    const char *at = strstr(form, "%s");
    if (at) snprintf(line, sizeof line, "%.*s%s%s", (int)(at - form), form,
                     name, at + 2);
    else snprintf(line, sizeof line, "%s", form);
    Chat_Push(line, CHAT_TYPE_MINE, player_id, SDL_GetTicks());
    /* Every fall is heard, our own cue (D-043), but not the old ones a
     * catch up replays. */
    if (TAK_Match_TicksBehind() <= SIM_TICKS_PER_SECOND) GameSound_PlayFallen();
}

/* The verdict belongs to the simulation and is the same on every
 * machine. The battle is over when no two seats still standing are
 * enemies, or when no human seat still stands. A seat that resigned
 * counts as gone. The original decided from the local player's record
 * alone, which lockstep cannot allow: one player beaten while the
 * others fight on now sees the defeat and stops nobody's battle. There
 * is no grace period. The 30 s one belongs to the Boneyards branch
 * (legacy:240032-240063). */
/* A match with no human seat is over by the rule above. A measuring
 * run between computer seats asks for it to be played out instead. */
static int g_debug_play_without_humans;

void InGame_DebugPlayWithoutHumans(int on) { g_debug_play_without_humans = on ? 1 : 0; }

static int InGame_StandingAtWar(const int *standing, int n_standing) {
    for (int i = 0; i < n_standing; i++)
        for (int j = i + 1; j < n_standing; j++)
            if (Units_PlayersAreEnemies(standing[i], standing[j])) return 1;
    return 0;
}

/* A match's rules, live or in its replay. */
static int ig_in_match(void) {
    const TAK_ReplayHeader *h = Replay_IsPlaying() ? Replay_Header() : NULL;
    return TAK_Match_IsLive() || (h && h->turn_ticks != 0);
}

/* A lost skirmish goes on while two seats still standing are at war, for
 * the player to watch with the fog lifted (D-034). The first end keeps
 * its verdict and cue. */
static int ig_play_on(GameWorld *world) {
    if (ig.play_on) return 1;
    if (!world || !world->loaded || !world->skirmish_game_over) return 0;
    if (world->skirmish_local_result >= 0) return 0;
    if (world->mission.objective_count > 0 || world->mission.placement_count > 0) return 0;
    if (ig_in_match()) return 0;
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int standing[TAK_MAX_PLAYERS];
    int n_standing = 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (world->resigned[p]) continue;
        if (player_units_present(world, p, units, unit_count) > 0) standing[n_standing++] = p;
    }
    if (!InGame_StandingAtWar(standing, n_standing)) return 0;
    world->skirmish_game_over = 0;
    world->skirmish_stats_open = 0;
    ig.play_on = 1;
    ig_watch_beaten(world->skirmish_end_tick);
    return 1;
}

int InGame_PlayOn(void) {
    if (Replay_IsPlaying()) return ig.play_on;
    return ig_play_on(World_Get());
}

int InGame_PlayingOn(void) { return ig.play_on; }

/* Every player still standing is stamped with the tick, in any battle,
 * and the end screen prints the stamp as Time (legacy:206617-206620). */
static void InGame_StampStanding(GameWorld *world, int tick) {
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (world->cfg.players[p - 1].kind == TAK_SLOT_CLOSED) continue;
        if (world->resigned[p]) continue;
        if (player_units_present(world, p, units, unit_count) <= 0) continue;
        world->stats[p].last_alive_tick = tick;
    }
}

/* Under a scripted map a seat stands until its rules or an enemy's win
 * call it, whatever it has left: the original skips its own checks
 * while the map's script runs (legacy:206645). */
static int scenario_standing(const GameWorld *world, int p) {
    if (!player_slot_active(world, p) || world->stats[p].eliminated) return 0;
    if (world->console.called[p] < 0) return 0;
    for (int q = 1; q <= TAK_MAX_PLAYERS; q++)
        if (world->console.called[q] > 0 && Units_PlayersAreEnemies(p, q)) return 0;
    return 1;
}

static void InGame_EvaluateSkirmishRules(GameWorld *world) {
    if (!world) return;
    if (world->mission.objective_count > 0 ||
        world->mission.placement_count > 0) {
        return;
    }
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int have[TAK_MAX_PLAYERS + 1] = { 0 };
    /* A player is named the tick their army goes, whatever the battle's
     * state. */
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        have[p] = MapScenario_Active() ? scenario_standing(world, p)
                                       : player_units_present(world, p, units, unit_count);
        if (ig.had_units[p] && have[p] <= 0) InGame_AnnounceFallen(world, p);
        ig.had_units[p] = (uint8_t)(have[p] > 0);
    }
    /* The relay gave this seat to the computer after its world kept
     * parting from the others. Held five seconds, since a seat coming
     * back after a drop is the computer's for a turn or two. */
    int gone = TAK_Match_IsLive() && !ig.beaten && !ig.rejoining &&
               ig.own_seat >= 1 && ig.own_seat <= TAK_MAX_PLAYERS &&
               TAK_Match_TicksBehind() <= SIM_TICKS_PER_SECOND &&
               (world->resigned[ig.own_seat] ||
                world->cfg.players[ig.own_seat - 1].kind == TAK_SLOT_AI);
    ig.seat_gone_ticks = gone ? ig.seat_gone_ticks + 1 : 0;
    if (ig.seat_gone_ticks > 5u * SIM_TICKS_PER_SECOND) {
        ig_watch_beaten(world->skirmish_elapsed_ticks);
        Chat_Push("Your battle kept going out of step, so the computer plays your "
                  "army and you watch.", CHAT_TYPE_NOTICE, CHAT_OWNER_SYSTEM,
                  SDL_GetTicks());
    }
    if (world->skirmish_game_over) return;
    int built = 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        built += world->stats[p].units_built;
    }
    if (built <= 0) return;

    int present[TAK_MAX_PLAYERS + 1] = { 0 };
    int standing[TAK_MAX_PLAYERS];
    int n_standing = 0, human_standing = 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        present[p] = world->resigned[p] ? 0 : have[p];
        if (present[p] <= 0) continue;
        /* The stamp the end screen prints as Time (legacy:206617). */
        world->stats[p].last_alive_tick = world->skirmish_elapsed_ticks;
        standing[n_standing++] = p;
        /* Outside a match the seat this machine plays counts though +AI
         * gave it to the computer, which only changes who plays it
         * (legacy:36211-36215). */
        if (world->cfg.players[p - 1].kind == TAK_SLOT_HUMAN ||
            (!ig_in_match() && p == Units_LocalPlayer())) {
            human_standing = 1;
        }
    }
    int split = InGame_StandingAtWar(standing, n_standing);
    if (split && (human_standing || g_debug_play_without_humans || ig.play_on)) {
        InGame_ReadVerdict(world, present);
        return;
    }
    if (ig.play_on) {
        ig.play_on = 0;
        world->skirmish_game_over = 1;
        return;
    }

    world->skirmish_game_over = 1;
    world->skirmish_end_tick = world->skirmish_elapsed_ticks;
    InGame_ReportMatchResult(world, present);
    /* One cue for any outcome (legacy:240280). */
    GameSound_PlayUI("Victory Condition");
    world->skirmish_winner_team = (!split && n_standing > 0)
                                ? player_team_id(world, standing[0]) : 0;
    InGame_ReadVerdict(world, present);
    fprintf(stderr, "Skirmish ended: winner_team=%d tick=%d\n",
            world->skirmish_winner_team, world->skirmish_end_tick);
}

/* The verdict for a campaign mission. The original reads the victory
 * list first and only then the defeat list, so a tick that satisfies
 * both is a win (legacy:206655-206672). */
static void InGame_ReadMissionVerdict(GameWorld *world, int victory, int defeat,
                                      int tick) {
    if (world->skirmish_game_over) return;
    if (!victory && !defeat) return;
    world->skirmish_game_over = 1;
    world->skirmish_end_tick = tick;
    world->skirmish_winner_team = 0;
    world->skirmish_local_result = victory ? 1 : -1;
    strncpy(world->skirmish_end_reason, victory ? "Victory" : "Defeat",
            sizeof(world->skirmish_end_reason) - 1);
    /* One cue for any outcome (legacy:240280). */
    GameSound_PlayUI("Victory Condition");
    fprintf(stderr, "Mission: %s at tick %d\n", world->skirmish_end_reason,
            world->mission_elapsed_ticks);
}

/* +IWin and +ILose call a mission outright, whatever its objectives
 * say. A skirmish reads them in its own verdict instead, the beaten
 * seats counted out, so one seat's +ILose ends no one else's battle. */
static void InGame_ReadCalledMission(GameWorld *world, int tick) {
    if (world->mission.objective_count <= 0 && world->mission.placement_count <= 0 &&
        !MissionScript_HasScript())
        return;
    int called = InGame_CalledResult(world, Units_LocalPlayer(), 1);
    InGame_ReadMissionVerdict(world, called > 0, called < 0, tick);
}

static void InGame_EvaluateMissionObjectives(GameWorld *world) {
    int unit_count = 0;
    const Unit *units;
    MissionUnitSnapshot *snapshots;
    int satisfied = 0;

    if (!world || world->mission.objective_count <= 0) return;
    units = Units_GetActive(&unit_count);
    if (!units || unit_count <= 0) return;

    snapshots = (MissionUnitSnapshot *)malloc(
        (size_t)unit_count * sizeof(MissionUnitSnapshot));
    if (!snapshots) return;

    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        const UnitDef *def = Units_GetDef((int)u->def_idx);
        memset(&snapshots[i], 0, sizeof(snapshots[i]));
        if (def) {
            strncpy(snapshots[i].unitname, def->unitname,
                    sizeof(snapshots[i].unitname) - 1);
        }
        snapshots[i].player = (int)u->player_id;
        snapshots[i].x = u->world_x / 16;
        snapshots[i].z = u->world_y / 16;
        snapshots[i].alive = u->alive == UNIT_ALIVE_ACTIVE ||
                             u->alive == UNIT_ALIVE_TRANSPORTED;
        snapshots[i].carried = u->alive == UNIT_ALIVE_TRANSPORTED;
        snapshots[i].mobile = (def && def->max_velocity > 0.0f) ? 1 : 0;
        snapshots[i].commander = unit_is_commander_def(def);
        snapshots[i].frame = u->under_construction ? 1 : 0;
        snapshots[i].held = !MissionOrders_Selectable(i);
        snapshots[i].wall = (def && def->is_feature) ? 1 : 0;
    }

    /* Neither list is read before the player has had a unit that is no
     * wall (legacy:239932, legacy:239975). */
    int had_unit = 0;
    for (int i = 0; i < unit_count && !had_unit; i++)
        had_unit = snapshots[i].player == 1 && !snapshots[i].wall;
    if (!had_unit) {
        free(snapshots);
        return;
    }

    uint8_t held[TAK_MISSION_MAX_CONDITIONS];
    memset(held, 0, sizeof(held));
    for (int i = 0; i < world->mission.objective_count; i++) {
        const MissionObjective *obj = &world->mission.objectives[i];
        int met = Mission_ObjectiveSatisfied(obj, snapshots, unit_count, 1,
                                             world->mission_elapsed_seconds);
        if (i >= TAK_MISSION_MAX_CONDITIONS) continue;
        /* Met once stays met, and the line goes out once. */
        if (met) {
            world->mission_cond_met[i] = 1;
            if (!world->mission_cond_celebrated[i]) {
                world->mission_cond_celebrated[i] = 1;
                fprintf(stderr, "Mission condition met: %s\n", obj->key);
            }
        }
        held[i] = (uint8_t)(met || (world->mission_cond_met[i] &&
                                    Mission_ConditionLatches(obj->type)));
        if (held[i] && obj->role == MISSION_ROLE_VICTORY) satisfied++;
    }
    world->mission_objectives_satisfied = satisfied;
    world->mission_victory = Mission_RoleHeld(&world->mission, held,
                                              MISSION_ROLE_VICTORY);
    world->mission_defeat = Mission_RoleHeld(&world->mission, held,
                                             MISSION_ROLE_DEFEAT);
    free(snapshots);
    InGame_ReadMissionVerdict(world, world->mission_victory,
                              world->mission_defeat, world->mission_elapsed_ticks);
}

/* Per-subsystem sim timing (ms, cumulative): 0 ai, 1 engines,
 * 2 economy, 3 fog. Read+reset by the perf probe. */
double g_sim_prof_ms[4];

static double prof_now_ms(void) {
    return (double)SDL_GetPerformanceCounter() * 1000.0 /
           (double)SDL_GetPerformanceFrequency();
}

/* Banner time before the statistics screen: 90 ticks at the original's
 * 30 Hz (legacy:206566), 180 here. */
#define IG_BANNER_TICKS 180

/* The banner holds over the running battle and then the statistics
 * screen takes over, on whichever clock the battle counts. */
static void InGame_OpenStatsAfterBanner(GameWorld *world, int elapsed) {
    if (!world->skirmish_game_over || world->skirmish_stats_open) return;
    if (elapsed - world->skirmish_end_tick >= IG_BANNER_TICKS) {
        /* A skirmish the player lost plays on while two sides still
         * fight, and the statistics wait for its end (D-034). */
        if (ig_play_on(world)) return;
        world->skirmish_stats_open = 1;
    }
}

/* A seat's name for the line: the room's, where a match keeps who sits
 * there now. The battle's own name for a seat the computer had is the
 * computer's, so that one reads as a player. */
static const char *ig_seat_name(const GameWorld *world, int seat, int was_computer) {
    TAK_NetClient *c = NetSession_Client();
    if (TAK_Match_IsLive() && c && seat < TAK_NET_SEATS && c->room.slot[seat].name[0])
        return c->room.slot[seat].name;
    if (was_computer || !world->cfg.players[seat].name[0]) return "A player";
    return world->cfg.players[seat].name;
}

/* A player dropped in and took a computer seat, or one left and the
 * computer plays on. Read from the battle after its orders, so the line
 * comes on the tick the seat changed hands on every machine. */
static void ig_watch_seats(const GameWorld *world) {
    for (int p = 0; p < TAK_MAX_PLAYERS; p++) {
        uint8_t kind = (uint8_t)world->cfg.players[p].kind;
        uint8_t was = ig.seat_kind[p];
        ig.seat_kind[p] = kind;
        if (!ig.seat_kind_known || kind == was) continue;
        if (was == TAK_SLOT_AI && kind == TAK_SLOT_HUMAN)
            snprintf(ig.seat_notice, sizeof ig.seat_notice,
                     "%s takes over from the computer.", ig_seat_name(world, p, 1));
        else if (was == TAK_SLOT_HUMAN && kind == TAK_SLOT_AI)
            snprintf(ig.seat_notice, sizeof ig.seat_notice,
                     "The computer takes over from %s.", ig_seat_name(world, p, 0));
        else continue;
        ig.seat_notice_tick = TAK_CmdQueue_Tick();
    }
    ig.seat_kind_known = 1;
}

const char *InGame_SeatNotice(void) {
    if (!ig.seat_notice[0]) return NULL;
    /* Five seconds of battle, on the battle's own clock. */
    if (TAK_CmdQueue_Tick() - ig.seat_notice_tick > 5u * SIM_TICKS_PER_SECOND) return NULL;
    return ig.seat_notice;
}

static void ig_mouse_away(const TAK_Platform *platform);

/* The battle hidden while it rejoins the others. */
static void ig_rejoin_plate(TAK_Platform *platform, SDL_Surface *off) {
    if (off) SDL_FillRect(off, NULL, SDL_MapRGBA(off->format, 0, 0, 0, 255));
    HUD_DrawMessageLine(platform, "Rejoining the battle...");
    UI_Present(platform);
    memcpy(ig.prev_keys, SDL_GetKeyboardState(NULL), sizeof(ig.prev_keys));
    ig_mouse_away(platform);
}

/* The relay asked for this world to rebuild one that parted. It goes
 * between two ticks on a hashed one, the way a save is taken. */
static void ig_give_snapshot(int stalled) {
    if (!TAK_Match_SnapshotAsked()) return;
    uint32_t tick = TAK_CmdQueue_Tick();
    /* A battle waiting for its next turn, as a paused match's does, gives
     * it where it stands, which is always a turn's end. */
    if (tick % TAK_NET_HASH_TICKS != 0 && !(stalled && tick == TAK_Match_TickLimit()))
        return;
    char err[160];
    size_t len = 0;
    double t0 = prof_now_ms();
    uint8_t *bytes = Save_WriteMemory(&len, err, sizeof err);
    if (!bytes) fprintf(stderr, "Match: no snapshot of this world: %s\n", err);
    else fprintf(stderr, "Match: snapshot of tick %u, %u bytes in %.1f ms\n",
                 (unsigned)tick, (unsigned)len, prof_now_ms() - t0);
    TAK_Match_SnapshotGive(bytes, (uint32_t)len, tick);
}

static void InGame_SimulationStep(GameWorld *world) {
    if (!world || !world->loaded) return;
    /* A dialog is up: the clock stops and the battle holds where it
     * stands (legacy:242962, legacy:242986). */
    if (ig.paused) return;
    /* In a match the simulation runs on the server's turns and never
     * past the ones it holds, which is the whole of lockstep. Outside
     * one this is always true, so a skirmish runs the same code. */
    if (!TAK_Match_CanAdvance()) return;
    /* A replay stops at the last tick it recorded. */
    if (!Replay_CanAdvance()) return;
    /* The battle keeps running under the banner; it stops when the
     * statistics screen opens (legacy:244081). */
    if (world->skirmish_stats_open) return;

    /* Scenario work for --perf-probe, outside the tick measure. */
    PerfProbe_BeforeTick(world);

    /* Orders first: every player action waits in the queue for its
     * tick, and a tick applies them before anything moves. A replay
     * puts the orders recorded for this tick in first. */
    Replay_BeforeOrders();
    TAK_CmdQueue_Run();
    ig_watch_seats(world);
    /* The tick is done as far as orders go, so the turn it completes
     * is acknowledged and the state hash goes with it on the ticks the
     * protocol asks for one. Outside a match this does nothing. A
     * replay records the same hash, or checks it, on the same ticks. */
    uint32_t done_tick = TAK_CmdQueue_Tick();
    int match_hash = TAK_Match_WantsHash(done_tick);
    int replay_hash = Replay_WantsHash(done_tick);
    uint32_t state_hash = (match_hash || replay_hash) ? TAK_SimHash() : 0;
    TAK_Match_TickDone(done_tick, match_hash ? state_hash : 0);
    if (replay_hash) Replay_NoteHash(done_tick, state_hash);

    /* Current prototype sim systems still live in render/ui modules.
     * Keep the fixed-step boundary here until those systems move under
     * src/game/SimulationState. Nothing gameplay-owned should tick from
     * raw frame_dt. */
    /* The pool first, from the units as the tick finds them: the
     * original sums its players' units at the top of its frame
     * (legacy:235842). */
    Units_RecomputeEconomy(world);
    /* A scripted map's second, on the pool just summed: a held income
     * stays held for everything that reads it this tick. */
    MapScenario_Tick();
    double t0 = prof_now_ms();
    TAK_AI_TickSkirmish(world);
    double t1 = prof_now_ms();
    /* A mission's script and order lists give their orders before the
     * units act on them. */
    MissionScript_Tick();
    Units_TickEngines();
    Ambient_Tick(world);
    double t2 = prof_now_ms();
    Economy_Tick(&world->economy);
    Economy_ShareManaWith(&world->economy,
                          (const uint8_t (*)[TAK_MAX_PLAYERS + 1])world->share_mana,
                          world->console.share_limit, world->console.share_pct);
    double t3 = prof_now_ms();
    g_sim_prof_ms[0] += t1 - t0;
    g_sim_prof_ms[1] += t2 - t1;
    g_sim_prof_ms[2] += t3 - t2;
    /* Fog recompute is the hottest sim pass (per-cell LOS raycasts per
     * unit — 95% of the browser perf trace). Staggered 5Hz per player
     * is visually identical to per-tick. */
    {
        uint32_t t = (uint32_t)(world->skirmish_elapsed_ticks
                              + world->mission_elapsed_ticks);
        double f0 = prof_now_ms();
        uint32_t owners = Units_PlayersWithUnits();
        for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
            /* A closed slot can still own units, as mission armies do,
             * and they pick targets through their side's sight. */
            if (world->cfg.players[p - 1].kind == TAK_SLOT_CLOSED &&
                !(owners & (1u << p))) continue;
            if (((t + (uint32_t)p) % 12u) != 0u) continue;
            Fog_Update(world, p);
        }
        g_sim_prof_ms[3] += prof_now_ms() - f0;
    }
    if (world->mission.objective_count > 0 || MissionScript_HasScript()) {
        world->mission_elapsed_ticks++;
        world->mission_elapsed_seconds = world->mission_elapsed_ticks / 60;
        InGame_StampStanding(world, world->mission_elapsed_ticks);
        /* A typed call ends the battle before anything else is read. */
        InGame_ReadCalledMission(world, world->mission_elapsed_ticks);
        InGame_EvaluateMissionObjectives(world);
        /* The map script may call the mission itself (legacy:178706). */
        int called = MissionScript_Verdict();
        InGame_ReadMissionVerdict(world, called > 0, called < 0,
                                  world->mission_elapsed_ticks);
        int shake_by = 0, shake_for = 0;
        if (MissionScript_TakeShake(&shake_by, &shake_for)) {
            ViewShake_Start(shake_by, shake_for);
        }
        InGame_OpenStatsAfterBanner(world, world->mission_elapsed_ticks);
    } else {
        world->skirmish_elapsed_ticks++;
        InGame_EvaluateSkirmishRules(world);
        InGame_ReadCalledMission(world, world->skirmish_elapsed_ticks);
        InGame_OpenStatsAfterBanner(world, world->skirmish_elapsed_ticks);
    }
    /* What an end screen tells beyond the tallies. It reads the tick
     * as it ends and changes nothing. */
    BattleRecord_Tick(world);
    PerfProbe_AfterTick(world, prof_now_ms() - t0);
    ig_give_snapshot(0);
}

void InGame_DebugRunSimTicks(int ticks) {
    GameWorld *world = World_Get();
    for (int i = 0; i < ticks; i++) {
        InGame_SimulationStep(world);
    }
}

/* A campaign mission with something to say opens paused under its
 * briefing (legacy:153071-153079). */
static void InGame_OpenBriefing(const GameWorld *world) {
    Briefing_Close();
    if (!world || !world->mission.path[0]) return;
    char text[2048], chapter[64], title[128];
    if (!Briefing_LoadText(world->map_name, text, sizeof(text))) return;
    chapter[0] = 0;
    if (!Story_BriefingLines(world->map_name, chapter, sizeof(chapter),
                             title, sizeof(title))) {
        snprintf(title, sizeof(title), "%s", world->mission.mission_name);
    }
    if (Briefing_Open(chapter, title, text) == 0) InGame_SetPaused(1);
}

int InGame_Init(TAK_Platform *platform) {
    memset(&ig, 0, sizeof(ig));
    ig.platform = platform;
    ig.view = View_Classic();
    ig.own_seat = TAK_Match_IsWatching() ? 0 : Units_LocalPlayer();
    /* Who stands as the battle opens, so a fall before its first tick is
     * named too, and one a saved battle already holds is not. */
    if (World_Get()) {
        int n = 0;
        const Unit *u = Units_GetActive(&n);
        for (int p = 1; p <= TAK_MAX_PLAYERS; p++)
            ig.had_units[p] = (uint8_t)(player_units_present(World_Get(), p, u, n) > 0);
    }
    /* A battle starts in the classic view, where buildings never turn and
     * the classic preview draws the ghost. */
    HUD_SetBuildTurning(0);
    HUD_SetBuildGhostHook(NULL);
    Ambient_Reset();
    ViewShake_Reset();
    /* Visual Options: Show Damage (legacy:157728), off until set. */
    Units_SetHealthBarsOn(Settings_GetInt("DisplayDamageBars", 0));
    /* Visual Options: Shadows (legacy:197182), on unless turned off. */
    Units_SetShadowsOn(Settings_GetInt("DrawShadows", 1));
    View_ClassicSetMist(Settings_GetInt(TAK_SETTING_FOG_MIST, 1));
    ConsoleCmd_ApplySettings();

    GameWorld *world = World_Get();
    if (!world || !world->loaded) {
        fprintf(stderr, "InGame_Init: no loaded world; bailing to menu\n");
        return -1;
    }
    fprintf(stderr, "InGame_Init: world=%dx%d tiles (%dx%d px), cam=(%d, %d)\n",
            world->tnt.width_tiles, world->tnt.height_tiles,
            world->map_pixels_w, world->map_pixels_h,
            world->cam_x, world->cam_y);

    /* Game speed. Every battle starts at normal (legacy:131713-131715).
     * Skirmish and story have the control, a networked battle does not:
     * the original broadcast a speed change to its peers
     * (legacy:131795-131800) and we do not route one through the turn
     * clock, so it is off there rather than wrong there. */
    GameSpeed_Reset();
    /* A replay has speeds of its own and takes the same keys. */
    GameSpeed_SetAvailable(!world->network_battle && !Replay_IsPlaying());
    /* How long a message line stays up, the original's option, range
     * 0 to 20 (legacy:131695). */
    GameSpeed_SetMessageSeconds((double)Settings_GetInt("TextScrollTime", 5));
    {
        /* Both strings are translated (legacy:131766, legacy:131786),
         * and a lookup that misses hands back the key (legacy:267931),
         * which is what the module already holds. */
        TranslateTable tt;
        memset(&tt, 0, sizeof(tt));
        Translate_Load(&tt, "english/translate/gui_text.tdf");
        GameSpeed_SetStrings(Translate_Find(&tt, "Game Speed Normal"),
                             Translate_Find(&tt, "Game Speed"));
        Translate_Free(&tt);
    }
    Translate_Free(&g_death_lines);
    Translate_Load(&g_death_lines, "english/translate/death.tdf");

    /* The sidebar belongs to the screen's entry, not to the first frame
     * drawn. The original builds <nameprefix>ingame.gui from the local
     * player's side and loads it right here (legacy:243412-243468,
     * legacy:153034), ahead of the desktop, the bottom bar and the
     * minimap (legacy:153044, legacy:153058, legacy:153061). Choosing it
     * a frame later leaves the previous game's sidebar standing, so a
     * Creon player reads Aramon's. */
    HUD_Init(platform, world);

    /* Non-fatal: if minimap fails to init (no overview image on this
     * map, or GPU upload fails), the screen still runs. */
    (void)Minimap_Init(platform);

    /* Debug overlay (TAK_DEBUG only — release builds get inline no-ops). */
    DebugPanel_Init(platform);

    /* The chat console is created once at load, in every mode, single
     * player included (legacy:243251). A missing font is not fatal: the
     * battle runs, Enter just paints nothing. */
    (void)Chat_Init();
    Chat_Reset();
    InGame_OpenBriefing(world);
    /* The battle's music is the local player's side's own list
     * (legacy:243484). */
    {
        int me = Units_LocalPlayer();
        int side = (me >= 1 && me <= TAK_MAX_PLAYERS) ? world->cfg.players[me - 1].side : 0;
        TAK_Music_UseSideList(side);
    }
    {
        /* Signed by the seat this machine plays, with the name the room
         * gave it when there is one. */
        const GameWorld *cw = World_Get();
        int me = Units_LocalPlayer();
        const char *who = "Player";
        if (cw && me >= 1 && me <= TAK_MAX_PLAYERS &&
            cw->cfg.players[me - 1].name[0]) {
            who = cw->cfg.players[me - 1].name;
        }
        /* A watcher holds no seat and speaks as one. */
        if (TAK_Match_IsWatching()) {
            const char *self = Settings_GetStr("PlayerName", "");
            Chat_SetLocalPlayer(CHAT_OWNER_SYSTEM, self && self[0] ? self : "Player");
        } else {
            Chat_SetLocalPlayer(me, who);
        }
        /* A match carries the lines, beside its turns and never in them. */
        Chat_SetSender(TAK_Match_IsLive() ? TAK_Match_SendChat : NULL, NULL);
    }

    /* The banner dialogs are one label each in font48
     * (legacy:152731, legacy:152762). */
    ig.banner_font = Font_Load("data/fonts/font48", UI_RGBAFormat());
    strncpy(ig.banner_victory, "Victory", sizeof(ig.banner_victory) - 1);
    strncpy(ig.banner_defeat, "Defeat", sizeof(ig.banner_defeat) - 1);
    {
        static const char *const files[2] = {
            "data/guis/victorytext.gui", "data/guis/defeattext.gui"
        };
        for (int k = 0; k < 2; k++) {
            GUIDialog d;
            if (GUIDialog_Load(&d, files[k]) != 0) continue;
            const GUIWidget *label = NULL;
            if (d.root.type == GUI_WT_LABEL && d.root.display_text[0]) {
                label = &d.root;
            }
            for (int i = 0; !label && i < d.num_children; i++) {
                if (d.children[i].display_text[0]) label = &d.children[i];
            }
            if (label) {
                char *dst = k == 0 ? ig.banner_victory : ig.banner_defeat;
                strncpy(dst, label->display_text, sizeof(ig.banner_victory) - 1);
                dst[sizeof(ig.banner_victory) - 1] = '\0';
            }
            GUIDialog_Free(&d);
        }
    }

    ig.initialized = 1;
    if (g_request_view3d) (void)InGame_SetView3D(1);
    return 0;
}

static int ig_build_line_shown(void);

/* Marquee rectangle. Legacy draws a plain white outline box (four
 * quads off the solid-white texture, caller alpha — the legacy reference
 * :125401-125540); one SDL outline rect matches that look. */
static void InGame_DrawMarquee(TAK_Platform *platform,
                               const GameWorld *world) {
    if (!ig.drag_active || !platform || !platform->renderer || !world) return;
    /* A line of buildings shows its ghosts in place of the box. */
    if (ig_build_line_shown()) return;
    int mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    int ax = (int)(ig.drag_world_x - world->cam_x);
    int ay = (int)(ig.drag_world_y - world->cam_y);
    SDL_Rect box = { ax < mx ? ax : mx, ay < my ? ay : my,
                     abs(mx - ax) + 1, abs(my - ay) + 1 };
    SDL_Renderer *r = platform->renderer;
    SDL_BlendMode prev_blend;
    SDL_GetRenderDrawBlendMode(r, &prev_blend);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 220);
    SDL_RenderDrawRect(r, &box);
    SDL_SetRenderDrawBlendMode(r, prev_blend);
}

/* The banner: the original parents a 512x72 label dialog to the in-game
 * desktop and centres it over the play area, the screen less the 128 px
 * sidebar and the 48 px bottom strip (legacy:145740-145744). It stays
 * over the running battle until the statistics screen opens. */
static void InGame_DrawSkirmishBanner(const GameWorld *world) {
    if (!world || world->skirmish_stats_open) return;
    if (!world->skirmish_game_over && world->skirmish_local_result >= 0) return;
    /* A beaten seat sees its defeat for as long as an end would show
     * it, then the battle it is watching. */
    if (!world->skirmish_game_over && ig_spectating() &&
        world->skirmish_elapsed_ticks - ig.beaten_tick >= IG_BANNER_TICKS) return;
    if (!ig.banner_font) return;
    SDL_Surface *off = UI_Offscreen();
    if (!off) return;
    SDL_Rect play = { 0, 0, 512, 432 };
    (void)HUD_GetViewportCanvasRect(&play);
    const char *text = world->skirmish_local_result > 0 ? ig.banner_victory
                     : world->skirmish_local_result < 0 ? ig.banner_defeat
                     : world->skirmish_end_reason;   /* a load-time setup error */
    int tw = Font_MeasureString(ig.banner_font, text);
    int top = 0, bottom = 0;
    if (Font_InkExtent(ig.banner_font, text, &top, &bottom) != 0) return;
    Font_DrawString(ig.banner_font, off,
                    play.x + (play.w - tw) / 2,
                    play.y + (play.h - (bottom - top)) / 2 - top, text);
}

/* A watcher's Tab: the whole map, then each player in the battle through
 * their own eyes. Presentation only, like the seat a player plays. */
static void ig_watch_next(const GameWorld *world) {
    uint32_t open = 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++)
        if (world->cfg.players[p - 1].kind != TAK_SLOT_CLOSED) open |= 1u << p;
    int next = InGame_WatchNextView(open, Fog_SeesAll() ? 0 : Units_LocalPlayer());
    if (next == 0) {
        Fog_SetSeeAll(1);
        return;
    }
    Fog_SetSeeAll(0);
    Units_SetLocalPlayer(next);
}

/* What a watcher is looking at, over the play area. */
static int ig_watch_line(const GameWorld *world, char *out, size_t cap) {
    if (!ig_spectating()) return 0;
    if (Fog_SeesAll()) {
        snprintf(out, cap, "Watching the whole map. Tab shows each player's view.");
        return 1;
    }
    int me = Units_LocalPlayer();
    const char *name = (me >= 1 && me <= TAK_MAX_PLAYERS)
                     ? world->cfg.players[me - 1].name : "";
    if (name[0]) snprintf(out, cap, "Watching %s's view. Tab for the next.", name);
    else snprintf(out, cap, "Watching player %d's view. Tab for the next.", me);
    return 1;
}

/* The 3D view is not finished, so it says so on the way in and says
 * which key brings the classic view back. Six seconds, then it goes. */
static void InGame_DrawView3DNotice(TAK_Platform *platform) {
    if (!ig.view3d_notice_until || !g_view3d_notice_text) return;
    if (SDL_GetTicks() >= ig.view3d_notice_until) {
        ig.view3d_notice_until = 0;
        return;
    }
    HUD_DrawMessageLine(platform, g_view3d_notice_text);
}

/* ── A line of buildings: a Shift drag with one armed lays copies end
 * to end. */

/* The armed building a drag lays in a line, or -1. */
static int ig_build_line_def(int shift_held) {
    return shift_held ? HUD_GetBuildPlacementDefIdx() : -1;
}

/* The build centres a drag from (x0, y0) to (x1, y1) lays at the default
 * facing, on the ground under each end and snapped as a click's site is. */
static int ig_build_line_spots(int bdef, int32_t x0, int32_t y0,
                               int32_t x1, int32_t y1, BuildLineCell *out) {
    int fx = 0, fz = 0;
    Units_BuildSiteCells(bdef, 0, &fx, &fz);
    if (fx <= 0 || fz <= 0) return 0;
    Units_GroundUnderPoint(x0, y0, &x0, &y0);
    Units_GroundUnderPoint(x1, y1, &x1, &y1);
    Units_SnapBuildSiteFacing(bdef, 0, &x0, &y0);
    Units_SnapBuildSiteFacing(bdef, 0, &x1, &y1);
    /* A summons without end lays the press end alone, as a Shift click
     * does, since nothing queues behind it (legacy:39208-39219). */
    int max = HUD_BuildPlacementRepeats() ? 1 : BUILD_LINE_MAX;
    /* The snap puts a centre at cell * 16 + footprint * 8. */
    int n = BuildLine_Cells((x0 - fx * 8) / 16, (y0 - fz * 8) / 16,
                            (x1 - fx * 8) / 16, (y1 - fz * 8) / 16,
                            fx, fz, out, max);
    for (int i = 0; i < n; i++) {
        out[i].x = out[i].x * 16 + fx * 8;
        out[i].y = out[i].y * 16 + fz * 8;
    }
    return n;
}

/* Each spot the cursor's test passes is sent in order from the press, a
 * blocked one passed over, and with Ctrl too each goes in front, so the
 * release end is built first. 0 when the drag lays no line. */
static int ig_build_line_drag(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                              int mods) {
    int bdef = ig_build_line_def((mods & IG_CLICK_SHIFT) != 0);
    if (bdef < 0) return 0;
    int repeat = HUD_BuildPlacementRepeats();
    int front = (mods & IG_CLICK_CTRL) != 0;
    BuildLineCell spots[BUILD_LINE_MAX];
    int n = ig_build_line_spots(bdef, x0, y0, x1, y1, spots);
    int placed = 0;
    for (int i = 0; i < n; i++) {
        if (!Units_IsBuildSiteClearSeen(bdef, spots[i].x, spots[i].y, 0, Fog_Viewer()))
            continue;
        if (TAK_Cmd_EmitSelection(TAK_CMD_BUILD, spots[i].x, spots[i].y, -1,
                                  (uint16_t)bdef, BuildLine_OrderArg(front, repeat)) != 0)
            break;
        placed++;
    }
    GameSound_PlayUI(placed > 0 ? "oktobuild" : "notoktobuild");
    fprintf(stderr, "Build line: def=%d, %d of %d spots ordered\n", bdef, placed, n);
    /* As after a Shift click: armed while Shift is down, and a summons
     * without end is placed once (legacy:242531-242540). */
    if (repeat) HUD_ClearCommandMode();
    else ig.shift_hold = 1;
    return 1;
}

/* A drag in hand that lays a line of buildings on its release. */
static int ig_build_line_shown(void) {
    const Uint8 *ks = SDL_GetKeyboardState(NULL);
    int shift = ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT];
    return ig.drag_active && ig_build_line_def(shift) >= 0;
}

/* The line's ghosts in the classic view, from the press to the pointer at
 * (x1, y1), snapped where they will be placed and judged as the cursor's. */
static void ig_draw_build_line(TAK_Platform *platform, const GameWorld *world,
                               int32_t x1, int32_t y1) {
    if (ig.view3d || !ig_build_line_shown()) return;
    int bdef = HUD_GetBuildPlacementDefIdx();
    BuildLineCell spots[BUILD_LINE_MAX];
    int n = ig_build_line_spots(bdef, ig.drag_world_x, ig.drag_world_y, x1, y1, spots);
    /* The builder's colours, as the cursor's ghost takes them. */
    int color_idx = 0, n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    const Unit *active = Units_GetActive(NULL);
    if (sel && n_sel > 0 && active) color_idx = active[sel[0]].team_color_idx;
    for (int i = 0; i < n; i++) {
        int valid = Units_IsBuildSiteClearSeen(bdef, spots[i].x, spots[i].y, 0,
                                               Fog_Viewer());
        Units_RenderBuildGhostFacing(platform, world, bdef, color_idx,
                                     spots[i].x, spots[i].y, 140, valid, 0);
    }
}

/* A released drag box: with Load armed and one transport selected, a
 * pickup of every unit in it (legacy:238654-238692), else a box select. */
void InGame_WorldDrag(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                      int mods) {
    int shift_held = (mods & IG_CLICK_SHIFT) != 0;
    GameWorld *world = World_Get();
    if (!world || !world->loaded) return;
    /* With a building armed a Shift drag lays a line of it. */
    if (ig_build_line_drag(x0, y0, x1, y1, mods)) return;
    if (HUD_GetCommandMode() == HUD_CMD_LOAD &&
        TAK_Cmd_EmitLoadInRect(x0, y0, x1, y1, shift_held) >= 0) {
        if (shift_held) ig.shift_hold = 1;
        else HUD_ClearCommandMode();
        return;
    }
    /* A drag with the broom sweeps the box between the ground under its
     * two ends (legacy:238755-238767, legacy:243837-243841). */
    if (HUD_GetCommandMode() == HUD_CMD_CLEAR) {
        int32_t ax = x0, ay = y0, bx = x1, by = y1;
        Units_GroundUnderPoint(x0, y0, &ax, &ay);
        Units_GroundUnderPoint(x1, y1, &bx, &by);
        int hw = (abs(bx - ax) / 2 + 15) / 16, hh = (abs(by - ay) / 2 + 15) / 16;
        if (hw > 255) hw = 255;
        if (hh > 255) hh = 255;
        uint16_t q = !shift_held ? 0
                   : (mods & IG_CLICK_CTRL) ? (uint16_t)TAK_CMD_ARG_FRONT
                   : (uint16_t)TAK_CMD_ARG_QUEUE;
        if (TAK_Cmd_EmitSelection(TAK_CMD_RECLAIM_FEATURE, (ax + bx) / 2,
                                  (ay + by) / 2, -1,
                                  (uint16_t)(hw << 8 | hh),
                                  (uint16_t)(TAK_CMD_ARG_AREA | q)) >= 0) {
            if (shift_held) ig.shift_hold = 1;
            else HUD_ClearCommandMode();
            return;
        }
    }
    /* M held on the drag leaves out what Ctrl+M would take. Its press
     * also armed Move, which a box drag has no use for. */
    if ((mods & IG_DRAG_NO_MONARCH) && HUD_GetCommandMode() == HUD_CMD_MOVE)
        HUD_ClearCommandMode();
    int n = Units_SelectInRectExcept(x0, y0, x1, y1, shift_held,
                                     (mods & IG_DRAG_NO_MONARCH) ? "MONARCH" : NULL);
    /* Shift adds to the selection without a voice (legacy:237803). */
    if (n > 0 && !shift_held) ig_play_box_select_ack();
    fprintf(stderr, "Marquee select: %d units\n", n);
}

/* Whether a unit of the player's own in the selection can move. */
static int ig_selection_walks(void) {
    int n = 0, count = 0;
    const int *sel = Units_GetSelection(&n);
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; sel && units && i < n; i++)
        if (sel[i] >= 0 && sel[i] < count &&
            units[sel[i]].alive == UNIT_ALIVE_ACTIVE &&
            g_units_get_player(sel[i]) == Units_LocalPlayer() &&
            Units_CanWalk(sel[i]))
            return 1;
    return 0;
}

/* What the cursor pick reads: the selection, the unit under the pointer
 * and the ground under it. An armed order reads only what it needs. */
static void ig_cursor_facts(int mode, int hit, int32_t world_x, int32_t world_y,
                            HUDCursorFacts *f) {
    memset(f, 0, sizeof *f);
    f->armed = mode;
    f->own_selected = Units_SelectionOwnedCount() > 0;
    f->own_walker = mode == HUD_CMD_NONE && f->own_selected && ig_selection_walks();
    f->unit = hit >= 0;
    if (f->unit) {
        f->selectable = Units_IsSelectable(hit);
        f->enemy = Units_PlayersAreEnemies(Units_LocalPlayer(),
                                           g_units_get_player(hit));
        if (mode == HUD_CMD_NONE) f->mend = Units_SelectionCanRepair(hit);
        /* The best any one unit answers (legacy:238791-238838). */
        if (f->enemy && f->own_selected &&
            (mode == HUD_CMD_NONE || mode == HUD_CMD_ATTACK))
            f->weapons_take = Units_SelectionCanAttack(hit, &f->weapons);
        if (mode == HUD_CMD_LOAD) {
            int carrier = Units_SelectedTransport();
            f->load_refused = carrier >= 0 && !Units_CanCarry(carrier, hit);
        }
    }
    if (mode != HUD_CMD_NONE && mode != HUD_CMD_CLEAR) return;
    /* Bodies are looked up on the ground under the pointer, which the
     * terrain lift puts further down the map than the flat reading. */
    int32_t gx = world_x, gy = world_y;
    Units_GroundUnderPoint(world_x, world_y, &gx, &gy);
    f->raise = Units_SelectionRaiseModeAt(gx, gy) >= 0;
    if (mode == HUD_CMD_NONE) f->sweep = Units_SelectionCanReclaimAt(gx, gy);
}

/* The cursor the world shows under a point with no command armed: the
 * order a click there gives (HUD_PickCursor). */
int InGame_HoverCursorOn(int hover, int32_t world_x, int32_t world_y) {
    HUDCursorFacts f;
    ig_cursor_facts(HUD_CMD_NONE, hover, world_x, world_y, &f);
    return HUD_PickCursor(&f);
}

int InGame_HoverCursorAt(int32_t world_x, int32_t world_y) {
    return InGame_HoverCursorOn(Units_PickAt(world_x, world_y, 0),
                                world_x, world_y);
}

/* The cursor an armed command shows over a point. */
int InGame_CommandCursorAt(int mode, int32_t world_x, int32_t world_y) {
    return InGame_CommandCursorOn(mode, Units_PickAt(world_x, world_y, 0),
                                  world_x, world_y);
}

int InGame_CommandCursorOn(int mode, int hit, int32_t world_x, int32_t world_y) {
    HUDCursorFacts f;
    ig_cursor_facts(mode, hit, world_x, world_y, &f);
    return HUD_PickCursor(&f);
}

int InGame_MapCursorOn(int mode, int hit, int32_t map_x, int32_t map_y) {
    HUDCursorFacts f;
    ig_cursor_facts(mode, hit, map_x, map_y, &f);
    return HUD_PickMapCursor(&f);
}

/* One left click on the game world, in world coordinates. The tick
 * calls this on release and tests call it directly, so the pending
 * command, the pick and the order ack all resolve in one place
 * (manual section IV.2: a pending order executes, else a friendly is
 * selected, an enemy attacked, and bare ground is a Move). */
/* Ctrl+digit files the selection as a squad, a bare digit recalls it
 * and Ctrl+Shift+digit adds it, each with its cue (legacy:122211,
 * legacy:122226, legacy:122240; Keys.TDF CTRLSHIFT_0 to 9). */
enum { IG_GROUP_RECALL, IG_GROUP_ASSIGN, IG_GROUP_ADD };

static void ig_control_group(int d, int how) {
    if (how == IG_GROUP_ASSIGN) {
        Units_AssignControlGroup(d);
        GameSound_PlayUI("CreateSquad");
        fprintf(stderr, "Control group %d assigned\n", d);
    } else {
        int n = how == IG_GROUP_ADD ? Units_AddControlGroup(d)
                                    : Units_RecallControlGroup(d);
        GameSound_PlayUI("SelectSquad");
        fprintf(stderr, "Control group %d recalled (%d units)\n", d, n);
    }
}

void InGame_DebugControlGroup(int digit, int assign) {
    if (digit < 0 || digit > 9) return;
    ig_control_group(digit, assign ? IG_GROUP_ASSIGN : IG_GROUP_RECALL);
}

/* SelectUnitsOnScreen: your units the view shows, in place of the
 * selection (legacy:237503-237545). */
static int ig_select_on_screen(const GameWorld *world) {
    int32_t x0 = world->cam_x, y0 = world->cam_y;
    int32_t x1 = x0 + world->viewport_w, y1 = y0 + world->viewport_h;
    int32_t ax, ay, bx, by;
    if (ig.platform &&
        ig_view()->pointer_to_world(world, ig.platform, 0, 0, &ax, &ay) &&
        ig_view()->pointer_to_world(world, ig.platform, world->viewport_w - 1,
                                    world->viewport_h - 1, &bx, &by)) {
        x0 = ax; y0 = ay; x1 = bx; y1 = by;
    }
    return Units_SelectInRect(x0, y0, x1, y1, 0);
}

/* The select keys play no cue, as their commands play none. */
static void ig_select_key(const GameWorld *world, InGameSelectKey k) {
    int n;
    switch (k.kind) {
    case IG_SELECT_SAME_TYPE: n = Units_SelectSameType(); break;
    case IG_SELECT_ALL:       n = Units_SelectAllOwn(); break;
    case IG_SELECT_ON_SCREEN: n = ig_select_on_screen(world); break;
    case IG_SELECT_CATEGORY:  n = Units_SelectCategory(k.category, k.add); break;
    case IG_SELECT_NONE:
    default: return;
    }
    fprintf(stderr, "Select key: %d units\n", n);
}

/* Ctrl+D (legacy:122248-122294): the selection starts its self
 * destruct, or stops it when any of it counts down already, and a start
 * says so in the message list. */
static void ig_self_destruct_now(void) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    int counting = 0;
    for (int k = 0; k < n; k++)
        if (g_units_get_player(sel[k]) == Units_LocalPlayer() &&
            Units_SelfDestructing(sel[k])) counting = 1;
    if (TAK_Cmd_EmitSelection(TAK_CMD_SELF_DESTRUCT, 0, 0, -1, 0, 0) != 0) return;
    if (!counting)
        Chat_Push(HUD_MissionWords("SELF DESTRUCT ENGAGED"), CHAT_TYPE_ORDER,
                  Chat_LocalSlot(), SDL_GetTicks());
}

/* Our own addition: a start asks first, in the game's yes or no box,
 * and a stop does not. The clock stops under it where the in game menu
 * stops it, and a match runs on. */
static void ig_self_destruct(const uint8_t *keys) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    for (int k = 0; k < n; k++)
        if (g_units_get_player(sel[k]) == Units_LocalPlayer() &&
            Units_SelfDestructing(sel[k])) {
            ig_self_destruct_now();
            return;
        }
    if (Units_SelectionOwnedCount() == 0) return;
    if (MessageBox_OpenYesNo("Self destruct the selected units?") != 0 &&
        !MessageBox_IsOpen())
        return;
    ig.sd_ask = 1;
    /* A key already down when it opens answers nothing. */
    ig.sd_prev_enter = (uint8_t)(keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER]);
    ig.sd_prev_esc = keys[SDL_SCANCODE_ESCAPE];
    ig.sd_was_paused = ig.paused;
    if (!TAK_Match_IsLive()) ig.paused = 1;
}

/* The question takes a frame's keys and canvas mouse. Returns 1 while
 * it stands. */
static int ig_self_destruct_ask(const uint8_t *keys, int focus, int mx, int my,
                                int down) {
    if (!ig.sd_ask) return 0;
    int enter = focus && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER]);
    int esc = focus && keys[SDL_SCANCODE_ESCAPE];
    int enter_edge = enter && !ig.sd_prev_enter;
    int esc_edge = esc && !ig.sd_prev_esc;
    ig.sd_prev_enter = (uint8_t)enter;
    ig.sd_prev_esc = (uint8_t)esc;
    int answer = MessageBox_Tick(mx, my, down, enter_edge, esc_edge);
    if (!answer) return 1;
    ig.sd_ask = 0;
    if (!TAK_Match_IsLive()) ig.paused = ig.sd_was_paused;
    if (answer == 1) ig_self_destruct_now();
    /* The press that answered is not a click on the battle. */
    ig.prev_left = 1;
    return 0;
}

/* The same over the battle, with SDL's mouse. */
static int ig_self_destruct_ask_frame(TAK_Platform *platform, const Uint8 *keys) {
    if (!ig.sd_ask) return 0;
    int mx = -1, my = -1, down = 0;
    if (platform->has_focus) {
        int wx = 0, wy = 0;
        uint32_t buttons = SDL_GetMouseState(&wx, &wy);
        down = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
        if (!TAK_Platform_MapMouseToCanvas(platform, wx, wy, &mx, &my)) {
            mx = -1; my = -1;
        }
    }
    return ig_self_destruct_ask(keys, platform->has_focus, mx, my, down);
}

/* Cancel: an armed command goes first and the selection survives
 * (legacy:242517-242525), and with nothing armed the selection is
 * cleared instead (legacy:237360-237385). Escape and the right click
 * are the same act (legacy:242914-242921). */
static void ig_cancel(void) {
    if (HUD_GetCommandMode() != HUD_CMD_NONE) {
        HUD_ClearCommandMode();
    } else {
        Units_SelectSingle(-1);
    }
}

static void ig_battle_keys(int has_focus, const GameWorld *world,
                          const Uint8 *keys);

/* The direction the held keys ask the camera to move, one step an axis.
 * The tick scales it by the frame's scroll distance. */
static void ig_scroll_dir(const Uint8 *keys, int *out_dx, int *out_dy) {
    InGame_PanKeys(keys, out_dx, out_dy);
}

/* Move the camera through the active view, which keeps it on the map. */
/* A play area grown by a Resolution step or a resized window keeps the
 * view inside the far edges, where every scroll keeps it. */
static void ig_keep_view_on_map(GameWorld *world) {
    int grew = ig.last_view_w && (world->viewport_w > ig.last_view_w ||
                                  world->viewport_h > ig.last_view_h);
    ig.last_view_w = world->viewport_w;
    ig.last_view_h = world->viewport_h;
    if (!grew) return;
    int32_t max_x = World_CamMaxX(world);
    int32_t max_y = World_CamMaxY(world);
    if (max_x >= 0 && world->cam_x > max_x) world->cam_x = max_x;
    if (max_y >= 0 && world->cam_y > max_y) world->cam_y = max_y;
}

static void ig_move_camera(GameWorld *world, int32_t dx, int32_t dy) {
    if (!world || (!dx && !dy)) return;
    ig_view()->scroll(world, dx, dy);
}

/* The chat console's claim on one frame of keyboard. Enter opens the
 * line, Escape throws it away and Enter sends it (legacy:242892-242913,
 * legacy:154417-154425). Returns 1 while the console is open, which is
 * every key belonging to it and none reaching the battle.
 *
 * The console never pauses and never takes the frame. The battle keeps
 * running and keeps drawing behind it, because stopping the clock on a
 * chat line would desync a networked match. */
static int ig_console_keys(int has_focus, const Uint8 *keys,
                           const char *text_in) {
#define IG_HIT(sc) (keys[sc] && !ig.prev_keys[sc])
    if (!has_focus) return Chat_IsOpen();
    int alt = keys[SDL_SCANCODE_LALT] || keys[SDL_SCANCODE_RALT];
    int enter = IG_HIT(SDL_SCANCODE_RETURN) || IG_HIT(SDL_SCANCODE_KP_ENTER);

    if (!Chat_IsOpen()) {
        /* Alt+Enter is the fullscreen toggle, not a chat line. */
        if (enter && !alt) {
            Chat_Open();
            return 1;
        }
        return 0;
    }

    if (text_in && text_in[0]) Chat_TypeText(text_in);
    if (IG_HIT(SDL_SCANCODE_BACKSPACE)) Chat_Backspace();
    if (IG_HIT(SDL_SCANCODE_DELETE))    Chat_Delete();
    if (IG_HIT(SDL_SCANCODE_LEFT))      Chat_CaretLeft();
    if (IG_HIT(SDL_SCANCODE_RIGHT))     Chat_CaretRight();
    if (IG_HIT(SDL_SCANCODE_HOME))      Chat_CaretHome();
    if (IG_HIT(SDL_SCANCODE_END))       Chat_CaretEnd();
    if (IG_HIT(SDL_SCANCODE_ESCAPE))    Chat_Cancel();
    else if (enter)                     (void)Chat_Submit(SDL_GetTicks());
    return 1;
#undef IG_HIT
}

void InGame_SetPaused(int paused) { ig.paused = (uint8_t)(paused != 0); }
int  InGame_IsPaused(void) { return ig.paused; }

void InGame_DebugToggleMenu(void) {
    if (InGameMenu_IsOpen()) InGameMenu_Close();
    else (void)InGameMenu_Open(ig.platform);
}

void InGame_DebugEscape(int down) {
    /* An open chat console takes Escape first and the battle never sees
     * it, the same order the tick runs them in. */
    if (down && !ig.prev_keys[SDL_SCANCODE_ESCAPE]) {
        if (Chat_IsOpen()) Chat_Cancel();
        else ig_cancel();
    }
    ig.prev_keys[SDL_SCANCODE_ESCAPE] = (uint8_t)(down != 0);
}

/* Test seam: one frame of keyboard, given the one key that is down and
 * the characters the platform collected this frame. It runs the same
 * console gate and the same battle hotkeys the tick runs, so a test can
 * prove a letter typed into the console never reaches the hotkey that
 * shares it. SDL_GetKeyboardState cannot be driven from a test, which
 * is why this exists. */
/* 1 on the frame a key that puts the briefing away goes down. */
static int ig_briefing_keys(int has_focus, const uint8_t *keys) {
    static const int dismiss_keys[] = { SDL_SCANCODE_RETURN, SDL_SCANCODE_ESCAPE,
                                        SDL_SCANCODE_SPACE, SDL_SCANCODE_PAUSE };
    if (!has_focus || !keys) return 0;
    for (size_t k = 0; k < sizeof(dismiss_keys) / sizeof(dismiss_keys[0]); k++) {
        int sc = dismiss_keys[k];
        if (keys[sc] && !ig.prev_keys[sc]) return 1;
    }
    return 0;
}

static void ig_debug_keys(const uint8_t *frame_keys, const char *text_in);

static int g_dbg_mouse_on, g_dbg_mouse_x, g_dbg_mouse_y;
static uint32_t g_dbg_mouse_buttons;
void InGame_DebugMouse(int on, int win_x, int win_y, uint32_t buttons) {
    g_dbg_mouse_on = on; g_dbg_mouse_x = win_x; g_dbg_mouse_y = win_y;
    g_dbg_mouse_buttons = buttons;
}

/* A frame a dialog or a plate takes. Its buttons are no press on the
 * battle, and a drag in flight is cancelled, as a release elsewhere is. */
static void ig_mouse_away(const TAK_Platform *platform) {
    uint32_t b = (platform && platform->has_focus) ? SDL_GetMouseState(NULL, NULL) : 0u;
    if (g_dbg_mouse_on) b = g_dbg_mouse_buttons;
    ig.prev_left  = (uint8_t)((b & SDL_BUTTON_LMASK) != 0);
    ig.prev_right = (uint8_t)((b & SDL_BUTTON_RMASK) != 0);
    ig.drag_tracking = 0;
    ig.drag_active   = 0;
}

void InGame_DebugKeyFrame(int scancode, const char *text_in) {
    static uint8_t frame_keys[SDL_NUM_SCANCODES];
    memset(frame_keys, 0, sizeof(frame_keys));
    if (scancode > 0 && scancode < SDL_NUM_SCANCODES) {
        frame_keys[scancode] = 1;
    }
    ig_debug_keys(frame_keys, text_in);
}

void InGame_DebugKeyChord(int mods, int scancode) {
    static uint8_t frame_keys[SDL_NUM_SCANCODES];
    memset(frame_keys, 0, sizeof(frame_keys));
    if (mods & IG_CLICK_CTRL) frame_keys[SDL_SCANCODE_LCTRL] = 1;
    if (mods & IG_CLICK_SHIFT) frame_keys[SDL_SCANCODE_LSHIFT] = 1;
    if (scancode > 0 && scancode < SDL_NUM_SCANCODES) frame_keys[scancode] = 1;
    ig_debug_keys(frame_keys, NULL);
}

static void ig_debug_keys(const uint8_t *frame_keys, const char *text_in) {
    /* Ctrl+D's question owns the keys while it stands. */
    if (ig.sd_ask) {
        (void)ig_self_destruct_ask(frame_keys, 1, -1, -1, 0);
        memcpy(ig.prev_keys, frame_keys, sizeof(ig.prev_keys));
        return;
    }
    /* The briefing owns the keys while it is up, as it owns the frame. */
    if (Briefing_IsOpen()) {
        if (ig_briefing_keys(1, frame_keys)) {
            Briefing_Close();
            InGame_SetPaused(ig.brief_resume_paused);
        }
        memcpy(ig.prev_keys, frame_keys, sizeof(ig.prev_keys));
        return;
    }
    int console_keys = ig_console_keys(1, frame_keys, text_in);
    GameWorld *world = World_Get();
    if (!console_keys && world) {
        ig_battle_keys(1, world, frame_keys);
        /* The camera step is the seam's own, a fixed sixteen pixels,
         * because a test has no frame time to scale by. */
        int sx = 0, sy = 0;
        ig_scroll_dir(frame_keys, &sx, &sy);
        ig_move_camera(world, sx * 16, sy * 16);
    }
    memcpy(ig.prev_keys, frame_keys, sizeof(ig.prev_keys));
}

static void ig_world_click_rest(GameWorld *world, int32_t world_x, int32_t world_y,
                                int32_t gx, int32_t gy, int hit, int shift_held,
                                uint16_t q);

/* The frame a click lands on, for the filter of who walks instead. */
static int ig_click_frame = -1;

static int ig_walker_not_helper(int handle, int target) {
    (void)target;
    return Units_CanWalk(handle) && !Units_CanHelpBuild(handle, ig_click_frame);
}

void InGame_WorldClick(int32_t world_x, int32_t world_y, int shift_held) {
    if (!World_Get()) return;
    InGame_WorldClickOn(world_x, world_y, Units_PickAt(world_x, world_y, 0),
                        shift_held ? IG_CLICK_SHIFT : 0);
}

void InGame_WorldClickOn(int32_t world_x, int32_t world_y, int hit, int mods) {
    GameWorld *world = World_Get();
    if (!world || !world->loaded) return;
    int cmd = HUD_GetCommandMode();
    int shift_held = (mods & IG_CLICK_SHIFT) != 0;
    /* Shift puts the order behind the ones the units hold, Ctrl changes
     * the one in hand and keeps those (manual section IV), and Ctrl+Shift
     * puts it ahead of them all (legacy:181685-181689). */
    int ctrl_held = (mods & IG_CLICK_CTRL) != 0;
    const uint16_t q = shift_held && ctrl_held ? (uint16_t)TAK_CMD_ARG_FRONT
                     : shift_held ? (uint16_t)TAK_CMD_ARG_QUEUE
                     : ctrl_held ? (uint16_t)TAK_CMD_ARG_KEEP : 0;
    int repeat = cmd == HUD_CMD_PLACE_BUILD && HUD_BuildPlacementRepeats();
    /* Every order on the ground takes the cell under the pointer, the
     * one that projects there (legacy:212277). Units draw lifted by
     * half the ground's height, so the flat reading sits that far
     * above where the pointer is. */
    int32_t gx = world_x, gy = world_y;
    Units_GroundUnderPoint(world_x, world_y, &gx, &gy);
    int n_sel = 0;
    Units_GetSelection(&n_sel);
    if (HUD_IsTargetingMode(cmd)) {
        /* Pending targeting command: world-click executes it
         * and clears the mode. Mirrors legacy
         * Selection_IssueAttackOrder dispatch which routes by
         * the registered hotkey + click target. */
        switch (cmd) {
            case HUD_CMD_MOVE:
                TAK_Cmd_EmitSelection(TAK_CMD_MOVE, gx, gy, -1, 0, q);
                break;
            case HUD_CMD_PATROL:
                TAK_Cmd_EmitSelection(TAK_CMD_PATROL, gx, gy, -1, 0, q);
                break;
            case HUD_CMD_ATTACK:
                /* Armed attack on an ally's unit is refused the same
                 * way, and falls to the ground under it. On an enemy
                 * only a weapon that can take it is sent
                 * (legacy:186914-186960). */
                if (hit >= 0 &&
                    Units_PlayersAreEnemies(Units_LocalPlayer(),
                                            g_units_get_player(hit)))
                    TAK_Cmd_EmitSelectionWhere(TAK_CMD_ATTACK, world_x, world_y,
                                               hit, 0, q, Units_WeaponCanTake);
                else
                    TAK_Cmd_EmitSelection(TAK_CMD_ATTACK_GROUND,
                                          gx, gy, -1, 0, q);
                break;
            case HUD_CMD_HEAL:
                /* Heal and load reach only your own units. */
                if (hit >= 0 && g_units_get_player(hit) == Units_LocalPlayer())
                    TAK_Cmd_EmitSelection(TAK_CMD_REPAIR, world_x, world_y,
                                          hit, 0, q);
                break;
            case HUD_CMD_LOAD:
                if (hit >= 0 && g_units_get_player(hit) == Units_LocalPlayer())
                    TAK_Cmd_EmitSelection(TAK_CMD_LOAD, world_x, world_y,
                                          hit, 0, shift_held ? 1u : 0u);
                break;
            case HUD_CMD_CLEAR:
                /* Sweep cursor: legacy's CLEAR order resolves on
                 * the map cell, so a tree/rock/rubble under the
                 * click is the target (legacy:187128-187199). The
                 * unit under the click rides along and the executor
                 * takes it, per unit, only where the cell held
                 * nothing (deviation D-015). */
                TAK_Cmd_EmitSelection(TAK_CMD_RECLAIM_FEATURE,
                                      gx, gy, hit, 0, q);
                break;
            case HUD_CMD_RESURRECT:
                /* The order a plain click on a body gives, and nothing
                 * where there is no body to raise. */
                if (Units_SelectionRaiseModeAt(gx, gy) >= 0)
                    TAK_Cmd_EmitSelection(TAK_CMD_RESURRECT_FEATURE,
                                          gx, gy, -1, 0, q);
                break;
            case HUD_CMD_GUARD:
                if (hit >= 0 && g_units_get_player(hit) == Units_LocalPlayer())
                    TAK_Cmd_EmitSelection(TAK_CMD_GUARD, world_x, world_y,
                                          hit, 0, q);
                break;
            case HUD_CMD_UNLOAD:
                TAK_Cmd_EmitSelection(TAK_CMD_UNLOAD, gx, gy, -1, 0, q);
                break;
            case HUD_CMD_PLACE_BUILD: {
                /* Building placement: issue the selected builder
                 * a BUILD order. It walks to the site, the frame
                 * goes up there at 1 HP and it adds HP per tick
                 * (1.0/workertime of max, legacy:162905). */
                int bdef = HUD_GetBuildPlacementDefIdx();
                if (bdef >= 0) {
                    /* Same cell snap the ghost drew at, so the
                     * building lands where the preview was
                     * (legacy:184168). */
                    int32_t bx = gx, by = gy;
                    int facing = HUD_GetBuildFacing();
                    Units_SnapBuildSiteFacing(bdef, facing, &bx, &by);
                    /* A summons without end: Ctrl at the click drops
                     * Shift with it, so it replaces what the builder
                     * holds (legacy:39177-39180, 39237). */
                    uint16_t bq = q;
                    if (repeat)
                        bq = (uint16_t)(TAK_CMD_ARG_ENDLESS |
                             (shift_held && !(mods & IG_CLICK_CTRL)
                                  ? TAK_CMD_ARG_QUEUE : 0u));
                    /* The click is answered now
                     * (legacy:243684-243688), and a site the
                     * building cannot take answers no. That is the
                     * test the ghost is drawn with, what the player
                     * sees, read as presentation: the tick judges
                     * the site for real. */
                    if (!Units_IsBuildSiteClearSeen(bdef, bx, by, facing,
                                                    Fog_Viewer())) {
                        GameSound_PlayUI("notoktobuild");
                        fprintf(stderr, "Build: site refused at (%d,%d)\n",
                                bx, by);
                    } else if (TAK_Cmd_EmitSelection(TAK_CMD_BUILD, bx, by, -1,
                                                     (uint16_t)bdef,
                                                     (uint16_t)(facing | bq)) == 0) {
                        GameSound_PlayUI("oktobuild");
                        fprintf(stderr, "Build: ordered def=%d at (%d,%d)\n",
                                bdef, bx, by);
                    } else {
                        GameSound_PlayUI("notoktobuild");
                        fprintf(stderr, "Build: no unit of yours to build it\n");
                    }
                }
                break;
            }
        }
        if (cmd != HUD_CMD_PLACE_BUILD) {
            const char *ack = "default";
            switch (cmd) {
                case HUD_CMD_MOVE:   ack = "Move";   break;
                case HUD_CMD_ATTACK: ack = "attack"; break;
                case HUD_CMD_PATROL: ack = "patrol"; break;
                case HUD_CMD_GUARD:  ack = "guard";  break;
                default: break;
            }
            ig_play_order_ack(world, ack);
        }
        /* With Shift held the order stays armed for the next click
         * until Shift comes up (legacy:243644-243648, 243685). A
         * summons without end is placed once (legacy:242531-242540). */
        if (shift_held && !repeat) ig.shift_hold = 1;
        else HUD_ClearCommandMode();
    } else if (Units_SelectionCanRepair(hit)) {
        /* Each unit answers for itself (legacy:238458-238660): one that
         * can help joins the work (HelpBuild) and a walker that cannot
         * goes to the ground there. Shift queues both. */
        if (hit >= 0 && Units_IsUnderConstruction(hit)) {
            TAK_Cmd_EmitSelectionWhere(TAK_CMD_REPAIR, world_x, world_y, hit, 0, q,
                                       Units_CanHelpBuild);
            ig_click_frame = hit;
            TAK_Cmd_EmitSelectionWhere(TAK_CMD_MOVE, gx, gy, -1, 0, q,
                                       ig_walker_not_helper);
            ig_click_frame = -1;
        } else {
            TAK_Cmd_EmitSelection(TAK_CMD_REPAIR, world_x, world_y, hit, 0, q);
        }
        ig_play_order_ack(world, "default");
    } else {
        ig_world_click_rest(world, world_x, world_y, gx, gy, hit, shift_held, q);
    }
}

/* Centre the view on a map point, kept on the play area
 * (legacy:120800-120815, legacy:120384-120400). The 3D view follows the
 * classic camera. */
static void ig_set_camera(GameWorld *world, int32_t cx, int32_t cy) {
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cx > World_CamMaxX(world)) cx = World_CamMaxX(world);
    if (cy > World_CamMaxY(world)) cy = World_CamMaxY(world);
    world->cam_x = cx;
    world->cam_y = cy;
}

static void ig_center_camera(GameWorld *world, int32_t x, int32_t y) {
    ig_set_camera(world, x - world->viewport_w / 2, y - world->viewport_h / 2);
}

/* The minimap under the original's left click interface. The right
 * button looks whatever is selected, or disarms an armed command
 * (legacy:243703-243716). A look follows the pointer while its button
 * is held and ends on any other press (legacy:243774-243783). The left
 * button is a field click at the point, the armed command or the order
 * the cursor gives over what stands there (legacy:243640-243648,
 * legacy:243819), and with nothing of yours selected it looks (D-037).
 * Returns 1 when the minimap took the press. */
static int ig_minimap(GameWorld *world, TAK_Platform *platform, int wx, int wy,
                      int left, int right, int left_pressed, int right_pressed,
                      int mods) {
    int32_t px, py;
    if (ig.mm_look) {
        int right_look = ig.mm_look == SDL_BUTTON_RIGHT;
        int other = right_look ? left_pressed : right_pressed;
        if (!(right_look ? right : left) || other) {
            ig.mm_look = 0;
            return other;
        }
        if (Minimap_PointToWorld(platform, wx, wy, 1, &px, &py))
            ig_center_camera(world, px, py);
        return 1;
    }
    if (!(left_pressed || right_pressed) ||
        !Minimap_PointToWorld(platform, wx, wy, 0, &px, &py))
        return 0;
    if (right_pressed) {
        if (HUD_GetCommandMode() != HUD_CMD_NONE) {
            HUD_ClearCommandMode();
            return 1;
        }
        ig.mm_look = SDL_BUTTON_RIGHT;
    } else if (Units_SelectionOwnedCount() == 0) {
        ig.mm_look = SDL_BUTTON_LEFT;
    } else {
        /* The point walks to the ground as a field point does
         * (legacy:243979), and the unit whose blip is there, radar's
         * among them, is the target (legacy:238386-238401). */
        InGame_WorldClickOn(px, py, Minimap_UnitAt(platform, wx, wy), mods);
        return 1;
    }
    ig_center_camera(world, px, py);
    return 1;
}

static int ig_unarmed_walker(int handle, int target) {
    (void)target;
    return !Units_IsArmed(handle) && Units_CanWalk(handle);
}

static int ig_sweeper(int handle, int target) {
    (void)target;
    return Units_CanSweep(handle);
}

static int ig_walker_not_sweeper(int handle, int target) {
    (void)target;
    return Units_CanWalk(handle) && !Units_CanSweep(handle);
}

/* A click with nothing armed that resumes no frame. A frame not an
 * enemy's is no unit to select, so a click on it is a click on the
 * ground there (legacy:237815-237922 picks, and the original never
 * selects a frame). */
static void ig_world_click_rest(GameWorld *world, int32_t world_x, int32_t world_y,
                                int32_t gx, int32_t gy, int hit, int shift_held,
                                uint16_t q) {
    if (hit >= 0 && !Units_IsSelectable(hit) &&
        !Units_PlayersAreEnemies(Units_LocalPlayer(), g_units_get_player(hit)))
        hit = -1;
    if (hit >= 0 && g_units_get_player(hit) == Units_LocalPlayer()) {
        /* Friendly unit click: replace selection; shift-click
         * toggles the unit in/out of the selection. */
        /* A plain click voices the unit, a shift toggle does
         * not (legacy:237940-237950). */
        if (shift_held) {
            Units_SelectToggle(hit);
        } else {
            Units_SelectSingle(hit);
            ig_play_order_ack(world, "select");
        }
        fprintf(stderr, "Selected unit %d\n", hit);
    } else if (hit >= 0 &&
               (Units_SelectionOwnedCount() == 0 ||
                !Units_PlayersAreEnemies(Units_LocalPlayer(),
                                         g_units_get_player(hit)))) {
        /* A unit that takes no order from you is inspected: the
         * sidebar shows its portrait, name and health. That is any
         * unit when nothing of yours is selected, and an ally's unit
         * whatever is selected, since an ally is not a target. */
        Units_SelectForInspect(hit);
    } else if (Units_SelectionOwnedCount() > 0) {
        int armed = 0;
        int able = hit >= 0 ? Units_SelectionCanAttack(hit, &armed) : 0;
        if (hit >= 0 && armed > 0) {
            /* Each unit answers for itself (legacy:186660-186700,
             * legacy:186914-186960): a weapon that can take the enemy
             * attacks it, one that cannot is given nothing, and a
             * walker with no weapon goes to the ground there. */
            if (able > 0) {
                TAK_Cmd_EmitSelectionWhere(TAK_CMD_ATTACK, world_x, world_y,
                                           hit, 0, q, Units_WeaponCanTake);
                ig_play_order_ack(world, "attack");
                fprintf(stderr, "Attack -> unit %d\n", hit);
            }
            if (TAK_Cmd_EmitSelectionWhere(TAK_CMD_MOVE, gx, gy, -1, 0, q,
                                           ig_unarmed_walker) == 0 && able == 0)
                ig_play_order_ack(world, "Move");
        } else if (Units_SelectionRaiseModeAt(gx, gy) >= 0) {
            /* A click on a body the selection can raise raises it.
             * The revive cursor is drawn from the same local test,
             * so the screen sends the order and the tick that runs
             * it decides which unit takes the body. */
            TAK_Cmd_EmitSelection(TAK_CMD_RESURRECT_FEATURE,
                                  gx, gy, -1, 0, q);
            ig_play_order_ack(world, "default");
            fprintf(stderr, "Raise -> (%d,%d)\n", gx, gy);
        } else if (Units_SelectionCanReclaimAt(gx, gy)) {
            /* The sweepers sweep and the rest walk there, as a click
             * on a frame splits them. */
            TAK_Cmd_EmitSelectionWhere(TAK_CMD_RECLAIM_FEATURE, gx, gy, -1, 0, q,
                                       ig_sweeper);
            TAK_Cmd_EmitSelectionWhere(TAK_CMD_MOVE, gx, gy, -1, 0, q,
                                       ig_walker_not_sweeper);
            ig_play_order_ack(world, "default");
        } else {
            TAK_Cmd_EmitSelection(TAK_CMD_MOVE, gx, gy, -1, 0, q);
            ig_play_order_ack(world, "Move");
            fprintf(stderr, "Move -> (%d,%d)\n", gx, gy);
        }
    }
}

/* An order letter presses its sidebar button, so a key and a click cannot
 * differ. O presses whichever of the gate pair is not lit, as K does. */
static void ig_order_key(InGameOrderKey k) {
    int mode = HUD_CMD_NONE;
    switch (k) {
    case IG_ORDER_MOVE:   mode = HUD_CMD_MOVE;   break;
    case IG_ORDER_ATTACK: mode = HUD_CMD_ATTACK; break;
    case IG_ORDER_GUARD:  mode = HUD_CMD_GUARD;  break;
    case IG_ORDER_PATROL: mode = HUD_CMD_PATROL; break;
    case IG_ORDER_LOAD:   mode = HUD_CMD_LOAD;   break;
    case IG_ORDER_UNLOAD: mode = HUD_CMD_UNLOAD; break;
    case IG_ORDER_HEAL:   mode = HUD_CMD_HEAL;   break;
    case IG_ORDER_CLEAR:  mode = HUD_CMD_CLEAR;  break;
    case IG_ORDER_RESURRECT: mode = HUD_CMD_RESURRECT; break;
    case IG_ORDER_STOP:   mode = HUD_CMD_STOP;   break;
    case IG_ORDER_GATE:
        mode = Units_SelectedOnOffState() == 1 ? HUD_CMD_DEACTIVATE : HUD_CMD_ACTIVATE;
        break;
    case IG_ORDER_NONE:
    default: return;
    }
    (void)HUD_PressOrder(mode);
}

/* Keys.TDF's other keys. Pause is not bound in a live match (N-004), and
 * a replay keeps its own. */
static void ig_fn_keys(const GameWorld *world, const Uint8 *keys) {
    int live = TAK_Match_IsLive();
    switch (InGame_FnKey(keys, ig.prev_keys)) {
    case IG_FN_PAUSE:
        if (!live && !Replay_IsPlaying()) InGame_SetPaused(!InGame_IsPaused());
        break;
    case IG_FN_BRIEFING:
        if (!live && !Briefing_IsOpen()) {
            ig.brief_resume_paused = (uint8_t)InGame_IsPaused();
            InGame_OpenBriefing(world);
        }
        break;
    case IG_FN_CLEAR_CHAT:
        Chat_Reset();
        break;
    case IG_FN_SAVE:
        (void)InGameMenu_OpenBrowser(0);
        break;
    case IG_FN_LOAD:
        (void)InGameMenu_OpenBrowser(1);
        break;
    case IG_FN_NONE:
    default: break;
    }
    int w = InGame_WeaponKey(keys, ig.prev_keys);
    if (w >= 0) (void)HUD_PressOrder(HUD_CMD_W_PRIMARY + w);
    int store = 0;
    int b = InGame_BookmarkKey(keys, ig.prev_keys, &store);
    if (b >= 0 && b < 4) {
        GameWorld *mw = World_Get();
        if (store) {
            ig.bookmark[b].x = mw->cam_x;
            ig.bookmark[b].y = mw->cam_y;
            ig.bookmark[b].set = 1;
        } else if (ig.bookmark[b].set) {
            ig_set_camera(mw, ig.bookmark[b].x, ig.bookmark[b].y);
        }
    }
}

/* The battle hotkeys, as one frame of keyboard sees them. The chat
 * console gets first refusal: while it is open it owns every key,
 * so a player typing "attack" issues no orders and moves no camera
 * (legacy:242892-242913). */
static void ig_battle_keys(int has_focus, const GameWorld *world,
                          const Uint8 *keys) {
#define IG_PRESSED(sc) (keys[sc] && !ig.prev_keys[sc])
    /* Escape cancels. It never opens a menu, never pauses and never
     * quits (legacy:242914-242921), and a dialog that is up takes it
     * first (legacy:243003-243004). */
    if (has_focus && IG_PRESSED(SDL_SCANCODE_ESCAPE)) ig_cancel();
    int ig_alt = keys[SDL_SCANCODE_LALT] || keys[SDL_SCANCODE_RALT];
    /* Keys.TDF binds Tab to fsr, the full screen radar, which toggles
     * (legacy:208746-208770). A watcher's Tab walks the views. */
    if (has_focus && InGame_WatchKey(keys, ig.prev_keys)) {
        if (ig_spectating()) ig_watch_next(world);
        else Minimap_SetLarge(!Minimap_IsLarge());
    }

    /* Game speed, one step per press (legacy:131808-131825). The
     * bindings live in ingame_keys.c so a test can press them. */
    if (Replay_IsPlaying()) {
        if (has_focus) Replay_ApplyKeys(keys, ig.prev_keys);
    } else {
        InGame_ApplySpeedKeys(keys, ig.prev_keys);
    }

    /* The turn keys, in the 3D view only (ingame_keys.c). */
    if (has_focus) {
        int step = InGame_TurnKey(keys, ig.prev_keys, ig.view3d);
        if (step) (void)HUD_TurnBuild(step);
    }

    /* V switches between the classic view and the 3D view. The
     * original binds nothing to V (keys.tdf LOWER_V is empty). */
    if (has_focus && InGame_ViewKey(keys, ig.prev_keys)) {
        (void)InGame_SetView3D(!ig.view3d);
    }

    /* Toggle per-unit health bars on/off (keys.tdf SYMBOL_60 and
     * SYMBOL_7E, ToggleDamageBars, and manual section IV.2). */
    if (InGame_DamageBarsKey(keys, ig.prev_keys)) {
        Units_ToggleHealthBars();
        Settings_SetInt("DisplayDamageBars", Units_GetHealthBarsOn());
        Settings_Save();
    }

    /* Backslash runs the last console line again, where the pointer is
     * now (keys.tdf SYMBOL_5C, DebugRepeatLast). */
    if (has_focus && InGame_RepeatCommandKey(keys, ig.prev_keys))
        (void)Chat_RepeatCommand(SDL_GetTicks());

    /* Development tools. The decoder is compiled out of a shipped build
     * (tak_ingame_debug.h), so in a normal build this whole block is
     * gone and there is no key a player can press to reach any of it.
     * Two of these used to sit on the keys the original binds to the
     * speed control above. */
#ifdef TAK_DEBUG
    InGameDebugAction dbg = InGame_DebugHotkey(keys, ig.prev_keys);
    switch (dbg) {
    case IG_DEBUG_SPAWN_MONARCH: {
        int32_t wx = world->cam_x + world->viewport_w / 2;
        int32_t wy = world->cam_y + world->viewport_h / 2;
        Units_DebugSpawnMonarch("ARA", wx, wy);
        break;
    }
    case IG_DEBUG_ROTATE_HEAD:
        /* 30 degrees per press, 65536 to the turn. */
        Units_DebugRotateHead(5461);
        break;
    case IG_DEBUG_INVOKE_WALK:
        Units_DebugInvokeScript("walk");
        break;
    case IG_DEBUG_BUMP_VELOCITY:
        Units_DebugBumpVelocity(4 * 65536);
        break;
    case IG_DEBUG_KILL_FIRST:
        Units_DebugKillFirst();
        break;
    case IG_DEBUG_SPAWN_ENEMY: {
        /* Inside ARAKING's 232 pixel sight radius, so auto-acquire
         * fires straight away. */
        int32_t wx = world->cam_x + world->viewport_w / 2 + 120;
        int32_t wy = world->cam_y + world->viewport_h / 2 + 120;
        Units_DebugSpawnEnemy(wx, wy);
        break;
    }
    case IG_DEBUG_SPAWN_GRID_500:
    case IG_DEBUG_SPAWN_GRID_2000: {
        static const char *side_prefixes[] = { "ARA", "TAR", "VER", "ZON" };
        int side = Units_PlayerSide(Units_LocalPlayer());
        const char *prefix = (side >= 0 && side < 4) ? side_prefixes[side] : "ARA";
        int color = Units_PlayerColorIndex(Units_LocalPlayer());
        int32_t cx = world->cam_x + world->viewport_w / 2;
        int32_t cy = world->cam_y + world->viewport_h / 2;
        int n = (dbg == IG_DEBUG_SPAWN_GRID_500) ? 500 : 2000;
        Units_DebugSpawnGrid(n, prefix, 1, color, cx, cy, 64);
        break;
    }
    case IG_DEBUG_SCALE_DOWN:
        Units_SetTAScale(Units_GetTAScale() * 0.85f);
        fprintf(stderr, "TA_SCALE=%.6f  TAN_TILT=%.4f\n",
                (double)Units_GetTAScale(), (double)Units_GetTanTilt());
        break;
    case IG_DEBUG_SCALE_UP:
        Units_SetTAScale(Units_GetTAScale() / 0.85f);
        fprintf(stderr, "TA_SCALE=%.6f  TAN_TILT=%.4f\n",
                (double)Units_GetTAScale(), (double)Units_GetTanTilt());
        break;
    case IG_DEBUG_TILT_DOWN:
        Units_SetTanTilt(Units_GetTanTilt() - 0.05f);
        fprintf(stderr, "TA_SCALE=%.6f  TAN_TILT=%.4f\n",
                (double)Units_GetTAScale(), (double)Units_GetTanTilt());
        break;
    case IG_DEBUG_TILT_UP:
        Units_SetTanTilt(Units_GetTanTilt() + 0.05f);
        fprintf(stderr, "TA_SCALE=%.6f  TAN_TILT=%.4f\n",
                (double)Units_GetTAScale(), (double)Units_GetTanTilt());
        break;
    case IG_DEBUG_NONE:
    default:
        break;
    }
#endif

    /* Control groups: Ctrl+digit assigns the current selection to a
     * group, Ctrl+Shift+digit adds the group to it, a plain digit
     * recalls it (legacy squad hotkeys). */
    {
        static const SDL_Scancode ig_digits[10] = {
            SDL_SCANCODE_0, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3,
            SDL_SCANCODE_4, SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7,
            SDL_SCANCODE_8, SDL_SCANCODE_9
        };
        int ctrl = keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL];
        int shift = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
        int how = !ctrl ? IG_GROUP_RECALL : shift ? IG_GROUP_ADD : IG_GROUP_ASSIGN;
        if (!ig_alt) {
            for (int d = 0; d < 10; d++) {
                if (!IG_PRESSED(ig_digits[d])) continue;
                ig_control_group(d, how);
            }
        }
    }

    /* Ctrl+Z and the other select keys (ingame_keys.c). */
    if (has_focus) {
        InGameSelectKey sk = InGame_SelectKey(keys, ig.prev_keys);
        if (sk.kind != IG_SELECT_NONE) ig_select_key(world, sk);
        if (InGame_SelfDestructKey(keys, ig.prev_keys)) ig_self_destruct(keys);
        /* ToggleCloak presses Cloaked unless that is the lit one
         * (legacy:151278-151287). */
        if (InGame_CloakKey(keys, ig.prev_keys)) {
            int cloak = Units_SelectedCloakState();
            if (cloak >= 0)
                HUD_TriggerCommand(cloak == 1 ? HUD_CMD_CLOAK_OFF : HUD_CMD_CLOAK_ON);
        }
        ig_order_key(InGame_OrderKey(keys, ig.prev_keys));
        ig_fn_keys(world, keys);
    }
#undef IG_PRESSED
}

/* The unit drawn under the pointer over the world, -1 for none, and 1
 * when the pointer is over the world at all, at (x, y). */
static int ig_pointer_unit(TAK_Platform *platform, GameWorld *world,
                           int *unit, int32_t *x, int32_t *y) {
    int mx = 0, my = 0;
    *unit = -1;
    if (platform->has_focus) SDL_GetMouseState(&mx, &my);
    if (g_dbg_mouse_on) { mx = g_dbg_mouse_x; my = g_dbg_mouse_y; }
    if (!platform->has_focus || Minimap_IsLarge() || InGameMenu_IsOpen() ||
        Briefing_IsOpen() || ig.sd_ask || HUD_HitTest(mx, my, platform) ||
        !ig_view()->pointer_to_world(world, platform, mx, my, x, y))
        return 0;
    *unit = ig_view()->pointer_to_unit(world, platform, mx, my);
    return 1;
}

/* The unit, else the shown feature, under the pointer over the world,
 * for the info panel. A feature is named only where it is drawn. */
static void ig_info_pointer(TAK_Platform *platform, GameWorld *world) {
    int unit = -1, feature = -1;
    int32_t x = 0, y = 0;
    if (ig_pointer_unit(platform, world, &unit, &x, &y)) {
        /* A wall under the pointer is passed over (reported from play). */
        int n = 0;
        const Unit *units = Units_GetActive(&n);
        const UnitDef *d = (unit >= 0 && unit < n) ? Units_GetDef(units[unit].def_idx) : NULL;
        if (d && d->is_feature) unit = -1;
        if (unit < 0) {
            int32_t gx = x, gy = y;
            Units_GroundUnderPoint(x, y, &gx, &gy);
            feature = Features_InfoAt(world, gx, gy);
            if (feature >= 0 && !Features_InstanceShown(world, feature))
                feature = -1;
        }
    }
    HUD_SetPointerInfo(unit, feature);
}

/* HUD ids and cursors.gaf sequence numbers are different namespaces.
 * Building placement stays in the view because it has a world-space ghost. */
static int platform_cursor(int id) {
    CursorType type;
    switch (id) {
    case HUD_CUR_NORMAL: type = CURSOR_NORMAL; break;
    case HUD_CUR_SELECT: type = CURSOR_SELECT; break;
    case HUD_CUR_RED: type = CURSOR_RED; break;
    case HUD_CUR_TOOFAR: type = CURSOR_TOOFAR; break;
    case HUD_CUR_REVIVE:
    case HUD_CMD_RESURRECT: type = CURSOR_REVIVE; break;
    case HUD_CMD_MOVE: type = CURSOR_MOVE; break;
    case HUD_CMD_ATTACK: type = CURSOR_ATTACK; break;
    case HUD_CMD_GUARD: type = CURSOR_DEFEND; break;
    case HUD_CMD_PATROL: type = CURSOR_PATROL; break;
    case HUD_CMD_LOAD: type = CURSOR_LOAD; break;
    case HUD_CMD_UNLOAD: type = CURSOR_UNLOAD; break;
    case HUD_CMD_HEAL: type = CURSOR_REPAIR; break;
    case HUD_CMD_CLEAR: type = CURSOR_RECLAMATE; break;
    default: return 0;
    }
    return Cursor_TrySetType(type);
}

int InGame_Tick(TAK_Platform *platform, Timer *timer) {
    {
        static unsigned s_ticks;
        if ((++s_ticks % 60u) == 0u)
            fprintf(stderr, "InGame: tick entered %u times\n", s_ticks);
    }
    if (!ig.initialized) return GAMESTATE_MENU;
    if (!timer) return GAMESTATE_MENU;

    GameWorld *world = World_Get();
    if (!world || !world->loaded) return GAMESTATE_MENU;

    /* The battle draws on a canvas the size of the window under the
     * Original scale. The statistics screen is a 640x480 dialog like
     * the menus. */
    {
        int cw = 640, ch = 480;
        if (!world->skirmish_stats_open)
            TAK_Platform_BattleCanvasSize(platform, &cw, &ch);
        UI_SetCanvasSize(platform, cw, ch);
    }
    SDL_Surface *off = UI_Offscreen();
    /* Clear the UI canvas to fully transparent every frame. Anything
     * drawn onto it (debug panel, future HUD) overlays the 3D scene
     * via alpha compositing in TAK_Platform_Present. Without this,
     * old pixels from previous frames stick around — most visibly as
     * "ghost" trails when the debug panel is dragged. */
    /* UI_Offscreen owns an uncompressed RGBA32 surface. Transparent
     * black is zero in every byte, including the row padding. */
    if (off) memset(off->pixels, 0, (size_t)off->pitch * off->h);

    world->viewport_w = platform->window_w;
    world->viewport_h = platform->window_h;

    /* HUD reserves the right sidebar + bottom strip; viewport_w/h
     * shrink to the visible game area for camera bounds + math. */
    HUD_Init(platform, world);
    ig_keep_view_on_map(world);

    /* A match hears the wire before it runs a tick: the turns that
     * arrived this frame are what the next ticks are allowed to be.
     * Outside a match both calls do nothing. */
    NetSession_Tick(SDL_GetTicks64());
    /* The server restarts a world that parted from the others from its
     * turn log: the battle is built again and replays to the present. */
    {
        TAK_NetClient *rc = NetSession_Client();
        if (TAK_Match_IsLive() && rc && rc->resync) {
            ig_resync = 1;
            return GAMESTATE_GAME_LOADING;
        }
    }
    /* The link went. Select Game connects again and the relay hands the
     * match back, as it does to a reloaded page, rather than the battle
     * standing still. */
    if (TAK_Match_IsLive() && ig_link_lost(world) && ig_may_reconnect(SDL_GetTicks64())) {
        ig_reconnect = 1;
        return GAMESTATE_SELECT_GAME;
    }
    /* Gone after the verdict, the banner would wait for ticks that never
     * come. The statistics need none. */
    if (TAK_Match_IsLive() && NetSession_State() == NET_SESSION_FAILED &&
        world->skirmish_game_over && !world->skirmish_stats_open && !ig_play_on(world))
        world->skirmish_stats_open = 1;
    /* A snapshot is coming to replace this world, which stops behind the
     * plate until the GO that brings it. */
    if (TAK_Match_IsLive() && NetSession_SnapshotPending()) {
        ig_rejoin_plate(platform, off);
        return GAMESTATE_IN_GAME;
    }
    TAK_Match_Pump();
    /* The other players' chat, shown as it comes and never simulated. */
    {
        TAK_MsgChat said;
        while (TAK_Match_TakeChat(&said)) Chat_OnMessage(&said, SDL_GetTicks());
    }
    /* Whoever began or stopped watching, as a system line. */
    {
        const char *self = Settings_GetStr("PlayerName", "");
        char line[64];
        while (TAK_Match_WatcherNotice(self && self[0] ? self : "Player",
                                       line, sizeof line))
            Chat_Push(line, CHAT_TYPE_NOTICE, CHAT_OWNER_SYSTEM, SDL_GetTicks());
    }

    int sim_ticks = 0;
    while (Timer_ConsumeTick(timer)) {
        InGame_SimulationStep(world);
        sim_ticks++;
    }
    /* A rejoin holds every turn of the game so far, and a tab back from
     * the background holds its time away. Past a second behind, the
     * frame spends its budget catching up rather than the four ticks a
     * frame the clock allows. */
    ig.catching_up = 0;
    int far_behind = TAK_Match_TicksBehind() > SIM_TICKS_PER_SECOND;
    /* A frame the browser held back catches up whatever it holds. */
    if (TAK_Match_IsLive() && (ig.rejoining || far_behind ||
                               (ig_frames_stalled && TAK_Match_TicksBehind() > 0))) {
        ig.catching_up = ig.rejoining || far_behind;
        uint64_t until = SDL_GetTicks64() + (ig.rejoining ? 50 : 12);
        while (SDL_GetTicks64() < until) {
            /* The queue takes 128 turns at a time. */
            if (!TAK_Match_CanAdvance() && TAK_Match_Pump() == 0) break;
            InGame_SimulationStep(world);
            sim_ticks++;
        }
    }
    if (TAK_Match_IsLive() && !TAK_Match_CanAdvance()) ig_give_snapshot(1);
    PerfProbe_FrameTicks(sim_ticks, timer->max_ticks_per_frame);
    /* A frame that spent its whole budget threw simulation time away.
     * A run of them means the machine cannot hold the speed the player
     * asked for, and the effective level walks down until it can
     * (legacy:242401-242416). The number on screen does not move. */
    GameSpeed_NoteFrame(sim_ticks, timer->max_ticks_per_frame);
    GameSpeed_AgeMessage(Timer_GetFrameDT(timer));

    /* After a resync the replay runs behind a plate, not on the screen,
     * until the battle is back at the present. */
    if (ig.rejoining) {
        if (TAK_CmdQueue_Tick() >= ig.rejoin_until &&
            TAK_Match_TicksBehind() <= SIM_TICKS_PER_SECOND) {
            ig.rejoining = 0;
        } else {
            ig_rejoin_plate(platform, off);
            return GAMESTATE_IN_GAME;
        }
    }

    /* The statistics screen replaces the battle view and owns the
     * input until one of its buttons leaves (legacy:244079-244086).
     * main.c releases the world on the way out. */
    if (world->skirmish_stats_open) {
        /* The end is told from the player's own seat, whichever view
         * Tab left up. */
        if (!EndScreen_IsOpen() && ig.own_seat && Units_LocalPlayer() != ig.own_seat)
            Units_SetLocalPlayer(ig.own_seat);
        if (!EndScreen_IsOpen() && EndScreen_Open(platform, world) != 0) {
            return GAMESTATE_MENU;
        }
        if (off) SDL_FillRect(off, NULL, SDL_MapRGBA(off->format, 0, 0, 0, 255));
        int next = EndScreen_Tick(platform, world);
        Cursor_SetType(CURSOR_NORMAL);
        SDL_ShowCursor(SDL_ENABLE);
        UI_Present(platform);
        memcpy(ig.prev_keys, SDL_GetKeyboardState(NULL), sizeof(ig.prev_keys));
        return next;
    }

    /* Clip the world to the play area. Legacy draws terrain and scene
     * objects into the viewport and then paints the sidebar and bottom
     * frames over the top every frame (:210228-210273). Without the clip
     * a unit standing at the map edge draws across the sidebar. */
    SDL_Rect world_clip;
    int have_clip = HUD_GetViewportRect(platform, &world_clip);
    if (have_clip) SDL_RenderSetClipRect(platform->renderer, &world_clip);
    {
        static unsigned s_reach;
        if ((++s_reach % 60u) == 0u)
            fprintf(stderr, "InGame: reached render %u times, view=%s\n",
                    s_reach, ig_view()->name);
    }
    /* A shake moves the view for the length of the draw and no longer,
     * so where the camera is stays what the player set, and nothing
     * that reads it between frames sees the shake. The original adds
     * the step to the camera itself (legacy:120568-120594). */
    /* The selection's orders show while Shift is down and only then,
     * never while a chat line is being typed. */
    {
        const Uint8 *ks = SDL_GetKeyboardState(NULL);
        int shift = platform->has_focus && !Chat_IsOpen() &&
                    (ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT]);
        OrderOverlay_SetShift(shift);
        /* The unit under the pointer is in focus too (legacy:238326).
         * Only the classic view draws the overlay. */
        int hover = -1;
        int32_t hx = 0, hy = 0;
        if (shift && !ig.view3d) (void)ig_pointer_unit(platform, world, &hover, &hx, &hy);
        OrderOverlay_SetHover(hover);
    }
    int32_t shake_x = 0, shake_y = 0;
    ViewShake_Step(&shake_x, &shake_y);
    world->cam_x += shake_x;
    world->cam_y += shake_y;
    /* Model textures play by the game clock, in the original's 30 Hz
     * frames, so every display rate shows the same picture. */
    TexAtlas_Animate(Units_ViewFrame());
    ig_view()->render(world, platform, have_clip ? &world_clip : NULL);
    if (PerfProbe_Active()) {
        View3DDrawCounts drawn = {0};
        if (ig.view3d) drawn = View3D_DebugDrawCounts();
        PerfProbe_RecordView(drawn.completed, drawn.units);
    }
    world->cam_x -= shake_x;
    world->cam_y -= shake_y;
    if (have_clip) SDL_RenderSetClipRect(platform->renderer, NULL);

    ig_info_pointer(platform, world);
    HUD_Draw(platform, world);
    Minimap_Draw(platform);
    InGame_DrawMarquee(platform, world);
    /* The speed change line, over the play area, for as long as the
     * message option keeps it (legacy:131758-131789). */
    HUD_DrawMessageLine(platform, GameSpeed_Message());
    InGame_DrawView3DNotice(platform);
    /* The message line: catching up with a match, else whom its turns
     * are waiting on or slowing down for, while they are. */
    if (ig.catching_up) {
        HUD_DrawMessageLine(platform, "Catching up with the game...");
    } else if (Replay_IsPlaying()) {
        char line[160];
        if (Replay_StatusLine(line, sizeof line)) HUD_DrawMessageRow(platform, 0, line);
        if (Replay_DriftLine(line, sizeof line)) HUD_DrawMessageRow(platform, 1, line);
    } else {
        int row = 0;
        char watching[96], waiting[96];
        if (ig_watch_line(world, watching, sizeof watching))
            HUD_DrawMessageRow(platform, row++, watching);
        if (TAK_Match_Waiting(waiting, sizeof waiting))
            HUD_DrawMessageRow(platform, row++, waiting);
        const char *seat = InGame_SeatNotice();
        if (seat) HUD_DrawMessageRow(platform, row, seat);
    }
    InGame_DrawSkirmishBanner(world);

    /* Chat. The block sits in the top left of the whole screen and the
     * edit box over the bottom strip (legacy:205958-206051,
     * legacy:154381-154391). Both go in before the F1 block, so the
     * menu paints over them the way the original's rule that Enter does
     * nothing under another dialog implies. Expiry runs off the frame
     * clock, never off a simulation tick. */
    {
        SDL_Surface *chat_off = UI_Offscreen();
        Chat_Expire(SDL_GetTicks());
        Chat_Draw(chat_off);
        Chat_DrawInput(chat_off);
        if (ConsoleCmd_ClockOn() || MapScenario_ClockShown()) {
            char clock[48];
            ConsoleCmd_ClockText(clock, sizeof(clock), Units_SimTick());
            Chat_DrawClock(chat_off, clock);
        }
    }

    /* F1 opens the in game menu (keys.tdf:169 binds F1 to F2Menu,
     * loader legacy:122746-122785). While it is up it owns the frame:
     * the battle stays drawn behind it and every key and click goes to
     * the dialog (legacy:154694-154752). */
    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    /* A campaign mission opens under its briefing, and the clock waits
     * for the player to put it away (legacy:153077). It owns the keys
     * before the console and F1, as in ig_debug_keys. */
    if (Briefing_IsOpen()) {
        int bmx = 0, bmy = 0;
        uint32_t bbuttons = platform->has_focus ? SDL_GetMouseState(&bmx, &bmy) : 0u;
        if (g_dbg_mouse_on) { bmx = g_dbg_mouse_x; bmy = g_dbg_mouse_y; bbuttons = g_dbg_mouse_buttons; }
        int dismiss = ig_briefing_keys(platform->has_focus, keys);
        if (Briefing_Tick(bmx, bmy, (bbuttons & SDL_BUTTON_LMASK) != 0, dismiss)) {
            InGame_SetPaused(ig.brief_resume_paused);
        }
        ig_mouse_away(platform);
        Cursor_SetType(CURSOR_NORMAL);
        SDL_ShowCursor(SDL_ENABLE);
        UI_Present(platform);
        memcpy(ig.prev_keys, keys, sizeof(ig.prev_keys));
        return GAMESTATE_IN_GAME;
    }
    /* Ctrl+D's question takes Enter, which would open a chat line. */
    int console_keys = ig.sd_ask ? 0 : ig_console_keys(platform->has_focus, keys,
                                                       platform->text_in);
    if (platform->has_focus && !console_keys && InGame_MenuKey(keys, ig.prev_keys) &&
        !InGameMenu_IsOpen() && !ig.sd_ask) {
        (void)InGameMenu_Open(platform);
    }
    if (InGameMenu_IsOpen()) {
        int next = InGameMenu_Tick(platform);
        Cursor_SetType(CURSOR_NORMAL);
        SDL_ShowCursor(SDL_ENABLE);
        DebugPanel_TickFPS((float)Timer_GetFrameDT(timer));
        DebugPanel_Draw();
        UI_Present(platform);
        memcpy(ig.prev_keys, keys, sizeof(ig.prev_keys));
        ig_mouse_away(platform);
        return next;
    }
    /* Ctrl+D's question owns the keys and the mouse while it stands,
     * and the frame that answers it. */
    if (ig.sd_ask) {
        (void)ig_self_destruct_ask_frame(platform, keys);
        Cursor_SetType(CURSOR_NORMAL);
        SDL_ShowCursor(SDL_ENABLE);
        UI_Present(platform);
        memcpy(ig.prev_keys, keys, sizeof(ig.prev_keys));
        ig_mouse_away(platform);
        return GAMESTATE_IN_GAME;
    }

    /* Custom cursor when a command mode is active and the mouse is
     * over the game viewport. Hide the OS cursor so only ours
     * shows; restore otherwise. Reads mouse state inline since the
     * input handling block hasn't run yet. */
    {
        int mx = 0, my = 0;
        if (platform->has_focus) SDL_GetMouseState(&mx, &my);
        int32_t hover_x = 0, hover_y = 0;
        int over_world = platform->has_focus && !Minimap_IsLarge() &&
                         !HUD_HitTest(mx, my, platform) &&
                         ig_view()->pointer_to_world(world, platform, mx, my,
                                                     &hover_x, &hover_y);
        int drew_cursor = 0, hardware = 0;
        int use_platform = Settings_GetInt(TAK_SETTING_CURSOR, 0);
        /* The unit under the pointer is the one drawn there, which the
         * view knows: a flyer up at its height in either view. */
        int hover_unit = over_world
                       ? ig_view()->pointer_to_unit(world, platform, mx, my) : -1;
        /* A typed command that acts at a place acts under the pointer. */
        ConsoleCmd_SetPointer(over_world, hover_x, hover_y);
        if (over_world && HUD_GetCommandMode() != 0) {
            int mode = HUD_GetCommandMode();
            int cid = InGame_CommandCursorOn(mode, hover_unit, hover_x, hover_y);
            hardware = use_platform && platform_cursor(cid);
            if (!hardware && cid != mode)
                drew_cursor = HUD_DrawCursorById(platform, cid, mx, my);
            if (!hardware && !drew_cursor) {
                ig_draw_build_line(platform, world, hover_x, hover_y);
                HUD_DrawCommandCursor(platform, mx, my, hover_x, hover_y);
                drew_cursor = 1;
            }
        } else if (over_world) {
            int cur_id = InGame_HoverCursorOn(hover_unit, hover_x, hover_y);
            hardware = use_platform && platform_cursor(cur_id);
            if (!hardware) drew_cursor = HUD_DrawCursorById(platform, cur_id, mx, my);
        } else if (platform->has_focus &&
                   Minimap_PointToWorld(platform, mx, my, 0, &hover_x, &hover_y)) {
            /* The minimap and the Tab map show what a press there gives,
             * on the blip ig_minimap hands that press. */
            int cur_id = InGame_MapCursorOn(HUD_GetCommandMode(),
                                            Minimap_UnitAt(platform, mx, my),
                                            hover_x, hover_y);
            hardware = use_platform && platform_cursor(cur_id);
            if (!hardware) drew_cursor = HUD_DrawCursorById(platform, cur_id, mx, my);
        }
        if (!hardware) Cursor_SetType(CURSOR_NORMAL);
        SDL_ShowCursor(drew_cursor ? SDL_DISABLE : SDL_ENABLE);
    }

    /* Debug overlay paints onto UI canvas before UI_Present uploads. It
     * covers the game's own cursor, so over it the system's shows. */
    DebugPanel_TickFPS((float)Timer_GetFrameDT(timer));
    DebugPanel_Draw();
    if (platform->has_focus) {
        int pmx = 0, pmy = 0;
        SDL_GetMouseState(&pmx, &pmy);
        if (DebugPanel_Covers(platform, pmx, pmy)) SDL_ShowCursor(SDL_ENABLE);
    }

    UI_Present(platform);

    /* The chat console owns the keyboard while it is open, so the
     * battle hotkeys only run when it is shut. */
    if (!console_keys) ig_battle_keys(platform->has_focus, world, keys);


    /* Camera scroll. Speed, boost, and edge-margin come from the
     * module-global CameraConfig (tak_camera.h) — a future options UI
     * tweaks that struct and all of this automatically follows.
     * Keyboard and mouse-edge contributions add to each other, so
     * holding A at the left edge scrolls at 2× speed. */
    const CameraConfig *cc = Camera_GetConfig();
    float scroll_px = cc->scroll_px_per_sec * (float)Timer_GetFrameDT(timer);
    if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT])
        scroll_px *= cc->boost_multiplier;
    int32_t dx = 0, dy = 0;
    if (!console_keys) {
        int sx = 0, sy = 0;
        ig_scroll_dir(keys, &sx, &sy);
        dx += (int32_t)(sx * scroll_px);
        dy += (int32_t)(sy * scroll_px);
    }

    /* Mouse input is consumed in priority order: debug panel → minimap
     * → edge scroll. The first one to claim the click wins; later
     * handlers see "no click" so they don't double-react. */
    int mm_active = 0;
    int dp_active = 0;
    int wx = 0, wy = 0;
    uint32_t buttons = 0;
    int left = 0, right = 0;
    if (platform->has_focus) {
        buttons = SDL_GetMouseState(&wx, &wy);
        if (g_dbg_mouse_on) { wx = g_dbg_mouse_x; wy = g_dbg_mouse_y; buttons = g_dbg_mouse_buttons; }
        left  = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT))  != 0;
        right = (buttons & SDL_BUTTON(SDL_BUTTON_RIGHT)) != 0;
        if (DebugPanel_HandleInput(platform, wx, wy, left)) {
            dp_active = 1;
            dx = dy = 0;     /* panel wins over WASD this frame */
        }
    }

    /* The free camera's own controls, only while the 3D view is up. */
    if (ig.view3d && platform->has_focus && !console_keys) {
        /* A selection that can raise has the Resurrect key, which the
         * camera shares in two schemes (D-057). */
        uint8_t cam_keys[SDL_NUM_SCANCODES];
        memcpy(cam_keys, keys, sizeof(cam_keys));
        if (HUD_OrderShown(HUD_CMD_RESURRECT))
            Keybinds_ReleaseHeld(KA_ORDER_RESURRECT, cam_keys);
        View3D_Input(world, platform, cam_keys, ig.prev_keys,
                     (float)Timer_GetFrameDT(timer), wx, wy,
                     (buttons & SDL_BUTTON(SDL_BUTTON_MIDDLE)) != 0,
                     platform->wheel_dy);
    }

    /* Edge-detect mouse buttons so click handlers fire once per
     * press, not every frame the button is held. */
    int left_pressed  = (left  && !ig.prev_left);
    int left_released = (!left && ig.prev_left);
    int right_pressed = (right && !ig.prev_right);
    ig.prev_left  = (uint8_t)left;
    ig.prev_right = (uint8_t)right;
    int shift_held = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
    if (ig.shift_hold && !shift_held) {
        ig.shift_hold = 0;
        HUD_ClearCommandMode();
    }

    /* The minimap first, as it sits in the sidebar. A press it takes
     * goes no further, and a look wins over the keys and the edge. */
    if (dp_active || !platform->has_focus) {
        ig.mm_look = 0;
    } else {
        int ctrl_held = keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL];
        if (ig_minimap(world, platform, wx, wy, left, right, left_pressed,
                       right_pressed, (shift_held ? IG_CLICK_SHIFT : 0) |
                                      (ctrl_held ? IG_CLICK_CTRL : 0))) {
            left_pressed = right_pressed = 0;
            mm_active = 1;
        }
        int32_t mx, my;
        if ((left || right) && Minimap_PointToWorld(platform, wx, wy, 0, &mx, &my))
            mm_active = 1;
        if (ig.mm_look) dx = dy = 0;
    }

    /* HUD click dispatch first — sidebar action buttons set/clear
     * the command mode. If the click hit a button we consume it
     * and skip world-click handling. */
    if (platform->has_focus && !dp_active && left_pressed &&
        HUD_HitTest(wx, wy, platform))
    {
        if (HUD_HandleSidebarClick(wx, wy, platform)) {
            /* Click consumed by HUD — skip world handler this frame. */
        }
    }
    if (platform->has_focus && !dp_active && right_pressed &&
        HUD_HitTest(wx, wy, platform))
    {
        HUD_HandleSidebarRightClick(wx, wy, platform);
    }

    /* Game-world click handling — TAK left-click mouse interface
     * (manual §IV.2 default):
     *   - Pending command mode: left-click executes it (Move/Attack/etc.)
     *   - Otherwise: left-click on friendly = select, on enemy = attack,
     *     on terrain = move (legacy default-cursor behaviour).
     *   - Right-click: cancel command mode if active, else deselect. */
    int32_t world_click_x = 0, world_click_y = 0;
    /* M on any frame of a box drag, release included, keeps the monarch
     * out of it. A chat line being typed owns the M. */
    int m_box = platform->has_focus && !console_keys && InGame_BoxSkipsMonarchKey(keys);
    if (ig.drag_tracking && m_box) ig.drag_no_monarch = 1;
    /* The large radar covers the battle, and takes its clicks above. */
    if (platform->has_focus && !dp_active && !Minimap_IsLarge() &&
        !HUD_HitTest(wx, wy, platform) &&
        ig_view()->pointer_to_world(world, platform, wx, wy,
                                    &world_click_x, &world_click_y)) {

        /* Press arms drag-tracking; movement past a 4px threshold
         * upgrades it to a marquee; release resolves to either a
         * marquee select or the single-click dispatch below. The
         * anchor lives in world space so camera scroll mid-drag
         * keeps the box pinned to the terrain. */
        if (left_pressed) {
            ig.drag_tracking = 1;
            ig.drag_active   = 0;
            ig.drag_start_wx = wx;
            ig.drag_start_wy = wy;
            ig.drag_world_x  = world_click_x;
            ig.drag_world_y  = world_click_y;
            ig.drag_no_monarch = (uint8_t)m_box;
        }
        if (ig.drag_tracking && left &&
            (abs(wx - ig.drag_start_wx) > 4 || abs(wy - ig.drag_start_wy) > 4)) {
            ig.drag_active = 1;
        }
        if (left_released && ig.drag_tracking && ig.drag_active) {
            InGame_WorldDrag(ig.drag_world_x, ig.drag_world_y,
                             world_click_x, world_click_y,
                             (shift_held ? IG_CLICK_SHIFT : 0) |
                             ((keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL])
                                  ? IG_CLICK_CTRL : 0) |
                             (ig.drag_no_monarch ? IG_DRAG_NO_MONARCH : 0));
            ig.drag_tracking = 0;
            ig.drag_active   = 0;
        } else if (left_released && ig.drag_tracking) {
            ig.drag_tracking = 0;
            int ctrl_held = keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL];
            InGame_WorldClickOn(world_click_x, world_click_y,
                                ig_view()->pointer_to_unit(world, platform, wx, wy),
                                (shift_held ? IG_CLICK_SHIFT : 0) |
                                (ctrl_held ? IG_CLICK_CTRL : 0));
        }
        if (right_pressed) ig_cancel();
    }

    /* A release anywhere else (over the HUD, after focus loss) cancels
     * an in-flight drag so it can't fire later with stale coords. */
    if (left_released) {
        ig.drag_tracking = 0;
        ig.drag_active   = 0;
    }

    /* Mouse-edge scroll. Only fires when window has focus — otherwise
     * the camera drifts while the user is Alt-Tabbed to another app.
     * Mouse state is in WINDOW coords (not canvas), which is right:
     * we're reacting to the physical window edge. A zero margin
     * disables edge scroll entirely (useful on multi-monitor setups
     * where the player wants cursor-over-edge without the camera
     * following). */
    if (!dp_active && !mm_active && platform->has_focus && cc->edge_scroll_margin_px > 0) {
        const int edge = cc->edge_scroll_margin_px;
        if (wx >= 0 && wx < edge)                        dx -= (int32_t)scroll_px;
        if (wx >= platform->window_w - edge)             dx += (int32_t)scroll_px;
        if (wy >= 0 && wy < edge)                        dy -= (int32_t)scroll_px;
        if (wy >= platform->window_h - edge)             dy += (int32_t)scroll_px;
    }
    ig_move_camera(world, dx, dy);

    /* Snapshot for next frame's edge-detect on debug hotkeys. */
    memcpy(ig.prev_keys, keys, sizeof(ig.prev_keys));

    return GAMESTATE_IN_GAME;
}

void InGame_Shutdown(void) {
    Cursor_SetType(CURSOR_NORMAL);
    /* The battle is over as far as a recording goes, and a replay stops
     * with the screen that played it. */
    Replay_RecordClose();
    Replay_Stop();
    /* Left on purpose, so a restart does not go looking for the match.
     * A tab that closes never gets here, and that is what the marker is
     * for (#293). */
    if (TAK_Match_IsLive() && Settings_GetStr("RejoinMatch", "")[0]) {
        Settings_SetStr("RejoinMatch", "");
        Settings_Save();
    }
    /* Anyone leaving the battle tells the relay so: a watcher leaves the
     * list at once, and a player's seat is settled without the countdown. */
    if (TAK_Match_IsLive()) NetSession_LeaveMatch();
    Ambient_Reset();
    /* Back to the interface's own music (legacy:241870). */
    TAK_Music_UseInterfaceList();
    /* The views' GPU resources go while the renderer is still up. */
    View_Classic()->shutdown(ig.platform);
    if (View3D_IsReady()) View_3D()->shutdown(ig.platform);
    /* The 3D view's ghost hook goes with it, or the next battle, which
     * starts in 2D, would hand its ghost to a view that is not up. */
    HUD_SetBuildGhostHook(NULL);
    OrderOverlay_SetShift(0);
    OrderOverlay_SetHover(-1);
    g_request_view3d = 0;
    Translate_Free(&g_death_lines);
    /* A test's mouse goes with the battle it drove. */
    g_dbg_mouse_on = 0;
    /* Nothing transient yet. GameWorld teardown is main.c's responsibility
     * via World_End() — that outlives this screen and Phase D's pause
     * menu will want to re-enter InGame without rebuilding the world. */
    DebugPanel_Shutdown();
    EndScreen_Close();
    InGameMenu_Close();
    if (ig.sd_ask) MessageBox_Close();
    Briefing_Close();
    Chat_Shutdown();
    if (ig.banner_font) {
        Font_Free(ig.banner_font);
        ig.banner_font = NULL;
    }
    memset(&ig, 0, sizeof(ig));
}
