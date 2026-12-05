#ifndef TAK_BATTLE_SETUP_H
#define TAK_BATTLE_SETUP_H

#include "tak_platform.h"
#include "tak_battle_config.h"
#include "tak_gui_render.h"
#include <stddef.h>


/* Initialize the battle setup screen: load all GAF assets, decode to RGBA.
 * Call once when entering GAMESTATE_BATTLE_SETUP. Returns 0 on success. */
int BattleSetup_Init(TAK_Platform *platform);

/* Per-frame update and render. Call every frame while in GAMESTATE_BATTLE_SETUP.
 * Returns the game state to transition to, or GAMESTATE_BATTLE_SETUP to stay. */
int BattleSetup_Tick(TAK_Platform *platform, float frame_dt);

/* Free all battle setup screen resources. Call when leaving GAMESTATE_BATTLE_SETUP. */
void BattleSetup_Shutdown(void);

/* The game options the original keeps between battles, under its own
 * key names in the section it reads them from, one for the skirmish
 * screen and one for a game the player hosts (legacy:131635-131657,
 * legacy:136553-136560, legacy:136645, legacy:136671). Load leaves a
 * key never saved at what cfg holds. sides takes the lineup's two sides. */
#define TAK_GAMEOPTS_SKIRMISH "Skirmish_GameOptions"
#define TAK_GAMEOPTS_NETGAME  "Netgame_GameOptions"
void BattleSetup_LoadGameOptions(BattleConfig *cfg, const char *section, int sides);
void BattleSetup_SaveGameOptions(const BattleConfig *cfg, const char *section, int sides);

/* Press Play on the next tick with the default lineup (--skirmish). */
void BattleSetup_RequestAutoStart(void);
/* What an automatic start plays: the map by its file key, else its
 * shown name (NULL keeps the first), the seed when has_seed, and line
 * of sight on, off, or as set (-1). Returns 0. The maps are not listed
 * yet, so a name none has fails the start when it comes round, which
 * BattleSetup_AutoStartFailed then says. */
int  BattleSetup_SetAutoStart(const char *map, int has_seed, uint32_t seed, int los);
/* Which of n maps a name means: a file key first, then a shown name,
 * ignoring case, so a map named after another's file never takes it.
 * -1 for none. */
int  BattleSetup_MatchMapName(const char *const *keys, const char *const *shown,
                              int n, const char *name);
/* 1 once an automatic start has failed: a --map no map answers to, or
 * no map at all. The caller quits rather than wait in the lobby. */
int  BattleSetup_AutoStartFailed(void);

/* ── Inspection / drive points (used by the click paths and by tests) ── */

/* Number of maps the list holds, and the row text for one of them (the
 * authored name, not the archive's lower-cased file name). */
int         BattleSetup_MapCount(void);
const char *BattleSetup_MapDisplayName(int index);
/* The .ota base name that identifies the map to the loader. */
const char *BattleSetup_MapKey(int index);

/* Select a map by list index: updates the config and reloads the .ota
 * metadata (size, players, kingdom, description). */
void BattleSetup_SelectMap(int index);

/* Scroll the list by whole rows, the way the wheel and the scrollbar
 * do, and read back where it sits. The list holds every installed map,
 * so with the Darien Crusades packs there are hundreds of rows. */
void BattleSetup_ScrollMapList(int delta_rows);
int  BattleSetup_MapScroll(void);
int  BattleSetup_MapRowsVisible(void);

/* The list shown under the search and filters: how many rows, and the
 * map index behind one. SetQuery sets them all at once, as typing and
 * the three choosers do (text, players 0 for any, TAK_MAPSIZE_*,
 * TAK_MAPSORT_*). StripPress is a press on the heading line, by +1 for
 * the left button and -1 for the right; 1 when it changed the query. */
int  BattleSetup_ShownCount(void);
int  BattleSetup_ShownRow(int i);
void BattleSetup_SetQuery(const char *text, int players, int size, int sort);
int  BattleSetup_StripPress(int x, int y, int by);

/* The selected map's starts on its picture. StartPoint is where start
 * i sits on the screen. StartPointer is the mouse over the picture: a
 * press and release on a start takes it for seat 0 or gives it back,
 * and a drag from one start to another moves whoever stands there. */
int  BattleSetup_StartCount(void);
int  BattleSetup_StartPoint(int start, int *x, int *y);
void BattleSetup_StartPointer(int x, int y, int down);

/* Selected map's description, "" when none is selected. */
const char *BattleSetup_MapDescription(void);

/* The screen's widget runtime, NULL before Init. */
GUIRuntime *BattleSetup_Runtime(void);

/* The selected map's size, in the 512 px blocks its size key counts,
 * and the lineups its numplayers key lists ("2, 4, 6" is three of
 * them). MapSize returns 0 when the map gave a size, MapPlayerCounts
 * returns how many counts it filled in. */
int BattleSetup_MapSize(int *out_x, int *out_y);
int BattleSetup_MapPlayerCounts(int *out_counts, int max_counts);
int BattleSetup_MapMaxPlayers(void);

/* The live config the screen hands to World_BeginLoad. */
const BattleConfig *BattleSetup_Config(void);

/* Cycle a slot's colour the way clicking its PlayerColor cell does. */
void BattleSetup_CyclePlayerColor(int slot);

/* Press a slot's PlayerSide cell, the way clicking it does. */
void BattleSetup_CyclePlayerSide(int slot);

/* Press a slot's PlayerTeam cell: 1 to 4, then 0 for free for all. */
void BattleSetup_CyclePlayerTeam(int slot);

/* The text the side column shows for a slot, "" for a closed one. */
void BattleSetup_SideLabel(int slot, char *out, size_t cap);

/* 1 when the team-logo badge art for `side` decoded. */
int  BattleSetup_SideHasBadge(int side);

/* Press a named widget the way a click on it would. The lobby has
 * widgets that share a name, and this cannot tell those apart, so it
 * is for the named buttons: Play, Previous, Options, LoadSkirmish. */
void BattleSetup_Press(const char *name);

/* 1 while the load dialog is up over the lobby. */
int  BattleSetup_BrowserOpen(void);
/* 1 while the options dialog is up over the lobby. */
int  BattleSetup_OptionsOpen(void);
/* 1 while the Enhancements dialog is up over the lobby. */
int  BattleSetup_RulesOpen(void);
/* One frame of the lobby's keys with only this one down, for tests.
 * The state the frame asks for. */
int  BattleSetup_DebugKeyFrame(int scancode);

/* Hand the lobby a load dialog result the way its frame would, for
 * tests. The state to go to, or -1 while the dialog stays up. */
int  BattleSetup_DebugBrowserResult(int result, TAK_Platform *platform);

#endif /* TAK_BATTLE_SETUP_H */
