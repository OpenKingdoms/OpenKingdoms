#ifndef TAK_HUD_H
#define TAK_HUD_H

#include "tak_platform.h"
#include "tak_font.h"
#include "tak_world.h"

/* ── In-game HUD ──────────────────────────────────────────────────
 *
 * The HUD is the per-faction `<side>ingame.gui` dialog rendered into
 * the 640x480 UI canvas. Every layout figure comes off that dialog
 * (see HUD_GetViewportRect below), never from a hardcoded constant. */

/* Initialise the HUD layout for the current window. Updates
 * world->viewport_w/h to exclude HUD-occluded pixels so camera
 * bounds + spawn-at-center math reflect the visible game area. */
void HUD_Init(TAK_Platform *plat, GameWorld *world);

/* Render the HUD on top of the game viewport. Call after
 * Terrain_Render / Units_Render and before Minimap_Draw (so the
 * minimap sits at the top of the right sidebar). */
void HUD_Draw(TAK_Platform *plat, const GameWorld *world);
/* The unit and the world->features index under the pointer, -1 for
 * none, which the next HUD_Draw describes before the selection. */
void HUD_SetPointerInfo(int unit, int feature);

/* Convert a window-pixel position into "is this in the HUD?" so
 * mouse handlers can dispatch correctly between game-world clicks
 * and HUD interactions. */
int  HUD_HitTest(int win_x, int win_y, TAK_Platform *plat);

/* The words english/translate/unitmissions.tdf gives a key, or the key
 * itself when it has none (legacy:267931). */
const char *HUD_MissionWords(const char *key);

/* ── Command-mode interaction (legacy click-then-click flow) ──
 *
 * Player clicks an action button → HUD enters a "pending command"
 * mode (cursor changes to that command's icon). Next world-click
 * triggers the actual command, mode clears. Right-click cancels.
 *
 * Mirrors the legacy reference ~151328 where `Console_RegisterHotkeys(N)`
 * sets a pending-cmd state that the world-click handler reads. */
typedef enum {
    HUD_CMD_NONE        = 0,
    /* Targeting commands (cursor swaps to that mode's GAF cursor;
     * next world-click executes the order). */
    HUD_CMD_MOVE        = 1,
    HUD_CMD_ATTACK      = 2,
    HUD_CMD_GUARD       = 3,
    HUD_CMD_PATROL      = 4,
    HUD_CMD_LOAD        = 5,    /* pickup transport target          */
    HUD_CMD_UNLOAD      = 6,    /* drop transport at point          */
    HUD_CMD_HEAL        = 7,    /* repair/heal target               */
    HUD_CMD_CLEAR       = 8,    /* clear/reclaim feature            */
    /* Raise the body under the click. A key arms it (D-057): the
     * sidebar has no button for it. */
    HUD_CMD_RESURRECT   = 9,
    /* Immediate (non-targeting) commands — fire on click, no cursor swap. */
    HUD_CMD_STOP        = 100,
    HUD_CMD_AGGRO_OFF   = 101,  /* set selection to UNIT_AGGRO_OFFENSIVE */
    HUD_CMD_AGGRO_DEF   = 102,
    HUD_CMD_AGGRO_PAS   = 103,
    HUD_CMD_W_PRIMARY   = 110,  /* set weapon slot 0                */
    HUD_CMD_W_SECONDARY = 111,  /* set weapon slot 1                */
    HUD_CMD_W_SET_SPEC  = 112,  /* set weapon slot 2                */
    HUD_CMD_CLOAK_ON    = 120,
    HUD_CMD_CLOAK_OFF   = 121,
    HUD_CMD_ACTIVATE    = 122,  /* Active button: open the gate  (legacy:151449) */
    HUD_CMD_DEACTIVATE  = 123,  /* Inactive button: close it     (legacy:151470) */

    /* Context cursors (not commands) — the default-cursor hover logic
     * uses these ids in the same cursor-sprite table: select hand over
     * friendlies, normal pointer over terrain, red for illegal. */
    HUD_CUR_SELECT      = 124,
    HUD_CUR_NORMAL      = 125,
    HUD_CUR_RED         = 126,
    /* Over a body the selection can raise (cursors.gaf cursorrevive,
     * 22 frames, animated). */
    HUD_CUR_REVIVE      = 127,
    /* Over an enemy no selected weapon can take, a flyer in the air
     * for a noairweapon one (cursors.gaf cursortoofar, legacy:186260). */
    HUD_CUR_TOOFAR      = 99,
    /* Building placement: click a build-menu icon → enter this mode
     * with HUD_GetBuildPlacementDefIdx() returning the buildable's
     * def_idx. World-click commits the building site. Right-click
     * cancels. */
    HUD_CMD_PLACE_BUILD = 200,
} HUDCommandMode;

/* When in HUD_CMD_PLACE_BUILD, this is the def_idx of the buildable
 * the player picked from the menu. -1 if not in placement mode. */
int  HUD_GetBuildPlacementDefIdx(void);

/* The wav the named HUD widget plays on a click, or NULL when the
 * .gui gives it none. */
const char *HUD_WidgetSound(const char *widget_name);

/* Window-space centre of the live action button for a HUD_CMD_* mode.
 * Returns 0 when the current sidebar has no such button. */
int HUD_ActionSlotCenter(int mode, int *out_x, int *out_y);
void HUD_BeginBuildPlacement(int def_idx);
/* The same, with repeat as Ctrl on a walking builder's button: a def
 * Units_DefCanRepeat names is summoned there without end, and the one
 * click places it, Shift or not (legacy:150077-150084, 242531-242540). */
void HUD_BeginBuildPlacementRepeat(int def_idx, int repeat);
/* 1 while a placement armed with repeat waits for its click. */
int  HUD_BuildPlacementRepeats(void);

/* The armed building's facing, quarter turns clockwise (UNIT_FACINGS).
 * A new placement starts at 0, and a def that cannot turn stays there. */
int  HUD_GetBuildFacing(void);
void HUD_SetBuildFacing(int facing);
/* Turn the armed building one quarter, clockwise for step 1 and back
 * for -1. Returns 1 when it turned. */
int  HUD_TurnBuild(int step);
/* Whether the armed building may turn at all. The classic 2D view has
 * no camera to turn, so it places everything unturned (D-022), and
 * turning off puts the armed building back to facing 0. */
void HUD_SetBuildTurning(int allowed);

/* The selection's order buttons as the sidebar shows them, one entry
 * per button whether shown or not, in the sidebar's order. The HUD
 * draws from this table and a second view can read it. */
enum { HUD_CMDKIND_TARGET = 1, HUD_CMDKIND_INSTANT = 2, HUD_CMDKIND_CHOICE = 3 };
enum { HUD_GROUP_NONE = 0, HUD_GROUP_STANCE = 1, HUD_GROUP_WEAPON = 2,
       HUD_GROUP_CLOAK = 3, HUD_GROUP_GATE = 4 };
enum { HUD_WHY_OK = 0, HUD_WHY_MANA = 1, HUD_WHY_UNSUPPORTED = 2 };
typedef struct HUDCommandInfo {
    int         mode;        /* HUD_CMD_* */
    const char *widget;      /* the .gui widget that draws it */
    int         kind;        /* HUD_CMDKIND_* */
    int         group;       /* HUD_GROUP_*: one choice of several */
    int         shown;       /* the selection has it */
    int         enabled;     /* a click is taken */
    int         active;      /* armed, or the choice the selection holds */
    int         mana_cost;   /* a weapon's mana a shot */
    int         why;         /* HUD_WHY_* when not enabled */
    char        hotkey;      /* keys.tdf's letter, 0 for none */
    int         weapon_slot; /* for a weapon button, else -1 */
} HUDCommandInfo;
#define HUD_COMMANDS_MAX 24
int  HUD_SelectionCommands(HUDCommandInfo *out, int cap);

/* Returns 1 if the given mode is a "targeting" mode (cursor swap +
 * world-click expected). Otherwise it's an immediate-action button. */
int  HUD_IsTargetingMode(int mode);

/* Fire an immediate (non-targeting) command as if its button had been
 * clicked. Returns 1 when the mode is one the HUD dispatches. */
int  HUD_TriggerCommand(int mode);

/* An order's key presses its action button as a click would. 0 and
 * nothing done when the selection has no such button. */
int  HUD_PressOrder(int mode);
/* 1 when the selection can take the order, as a button would show. */
int  HUD_OrderShown(int mode);

/* Returns 1 if (win_x, win_y) hit an action button and the mode
 * was changed/issued; the caller (ingame.c click handler) should
 * treat the click as consumed. Stop is fired immediately and the
 * mode reverts to NONE. */
int  HUD_HandleSidebarClick(int win_x, int win_y, TAK_Platform *plat);
/* The same with the keys the click is made with given as HUD_HELD_*
 * bits, which is how a test holds Ctrl. */
int  HUD_HandleSidebarClickHeld(int win_x, int win_y, TAK_Platform *plat,
                                int held);

/* Active pending command, or HUD_CMD_NONE. ingame.c reads this on
 * world clicks to dispatch Move/Attack/Patrol etc. */
int  HUD_GetCommandMode(void);

/* Reset to HUD_CMD_NONE — used on world-click execution and on
 * right-click cancel. */
void HUD_ClearCommandMode(void);

/* Arm a pending command as its sidebar button would. Test hook. */
void HUD_SetCommandMode(int mode);

/* Render the active-command's cursor at (win_x, win_y) in place of
 * the OS cursor. Called every frame from ingame.c when the mouse
 * is in the world viewport AND a command mode is active. */
/* win_x, win_y place the cursor art. world_x, world_y are the view's
 * own reading of the pointer, where a placing click lands. */
/* A view that draws the build preview itself, as the 3D view does,
 * takes it here: the building, the player's colour, the world point
 * under the pointer and whether the site will take it. NULL puts the
 * classic preview back. */
typedef void (*HUD_BuildGhostFn)(int def_idx, int color_idx,
                                 int32_t world_x, int32_t world_y, int valid,
                                 int facing);
void HUD_SetBuildGhostHook(HUD_BuildGhostFn fn);
HUD_BuildGhostFn HUD_GetBuildGhostHook(void);
/* The status line's hint while a building is armed, or NULL when the
 * armed building cannot turn here. */
const char *HUD_BuildHint(void);

void HUD_DrawCommandCursor(TAK_Platform *plat, int win_x, int win_y,
                           int32_t world_x, int32_t world_y);

/* Draw a specific cursor sprite (HUD_CMD_* targeting id or HUD_CUR_*
 * context id) at the window position, honoring the GAF hotspot.
 * Returns 1 if a sprite was drawn, 0 if none is loaded for that id. */
int  HUD_DrawCursorById(TAK_Platform *plat, int cursor_id,
                        int win_x, int win_y);
/* Frames a cursor carries: 1 for a still one, 0 when none is loaded.
 * And the frame an animated one shows `ms` into its loop. Test hooks. */
int  HUD_CursorFrameCount(int cursor_id);
int  HUD_CursorFrameAt(int cursor_id, uint32_t ms);
/* Load the cursor sprites on their own, as HUD_Init does. Test hook. */
void HUD_LoadCursors(TAK_Platform *plat);
/* Right-click on the sidebar (build-card dequeue). Returns 1 if a
 * slot consumed the click. */
int  HUD_HandleSidebarRightClick(int win_x, int win_y, TAK_Platform *plat);
/* A right click on the build button for def_idx, for the first selected
 * unit: a factory takes as many off as the held keys say, a builder that
 * walks every queued building of def_idx. Sent as a command, so every
 * peer applies it on the same tick. 1 when a command went. */
int  HUD_BuildButtonRightClick(int def_idx);

/* ── Layout ──────────────────────────────────────────────────────────
 *
 * Both rects come back in window pixels through the platform's canvas
 * transform, so the world (drawn straight to the renderer) lines up
 * with the HUD art. The play area is what the dialog leaves free, left
 * of the sidebar and above the bottom strip, the bounds legacy derives
 * at legacy:150187-150214. Return 0 when unavailable. */
int  HUD_GetViewportRect(const TAK_Platform *plat, SDL_Rect *out);
int  HUD_GetMinimapRect(const TAK_Platform *plat, SDL_Rect *out);
/* The same play area in 640x480 canvas units, for text drawn into the
 * UI canvas. Return 0 when the HUD has no dialog. */
int  HUD_GetViewportCanvasRect(SDL_Rect *out);
/* The area a dialog stands in the middle of, in canvas units: the play
 * area while the HUD is up, the whole screen otherwise. */
void HUD_DialogArea(SDL_Rect *out);
/* The HUD's own small font, for text drawn over the play area. */
Font *HUD_Font(void);

/* Draw one transient message line over the top left of the play area,
 * where the original's message ring draws (legacy:205785-205828). Does
 * nothing for an empty string. */
void HUD_DrawMessageLine(TAK_Platform *plat, const char *text);
/* The same line, `row` lines further down the play area. */
void HUD_DrawMessageRow(TAK_Platform *plat, int row, const char *text);

/* ── Introspection (tests) ─────────────────────────────────────────── */

/* 1 when the named widget exists in the HUD dialog and every copy of it
 * is hidden. araingame.gui authors some names twice. */
int  HUD_WidgetHidden(const char *name);
/* The frame the named widget draws with right now, -1 if absent. */
int  HUD_WidgetFrame(const char *name);
/* The HUD's widget runtime, for tests that measure where art lands. */
struct GUIRuntime *HUD_DebugRuntime(void);
/* The renderer generation the cursor textures were made for. */
uint32_t HUD_DebugCursorGen(void);
/* The ground the build ghost was last judged at, and 1 if it may
 * stand there, 0 if not, -1 if no ghost has been drawn. */
int HUD_DebugGhost(int32_t *x, int32_t *y);

/* The sidebar .gui the HUD holds, "" before the first game. */
const char *HUD_DialogPath(void);
/* Copy a widget's current display text. 1 when the widget exists. */
int  HUD_WidgetText(const char *name, char *out, size_t cap);
/* Selected-unit panel rects in dialog space: the name label and the
 * portrait. Legacy authors them side by side and relies on widget art
 * staying inside its own rect, so these must not overlap. */
int  HUD_GetUnitInfoRects(SDL_Rect *out_text, SDL_Rect *out_image);
/* The fractions the sidebar gauges were last drawn at: the selected
 * unit's health and own mana, and the player's pool (crystal ball). */
void HUD_GetGaugeFractions(float *out_health, float *out_mana, float *out_pool);
/* Window rect of a visible action button (MOVE, PATROL, ...) by its
 * command mode, as laid out by the last HUD_Draw. 0 when the current
 * selection shows no such button. */
int  HUD_GetActionButtonRect(int mode, SDL_Rect *out);
/* One magic button as the original draws it: -1 not shown, 0 disabled
 * because the unit cannot pay for that weapon, 1 down because that slot
 * is the current weapon, 2 up (legacy:151820-151900). */
int  HUD_WeaponButtonState(int slot);
/* Build buttons as laid out by the last HUD_Draw, in dialog space. */
int  HUD_BuildSlotCount(void);
/* 1 when the in-game dialog has a widget of that name and it shows. */
int  HUD_WidgetVisible(const char *name);
int  HUD_GetBuildSlotDialogRect(int slot, SDL_Rect *out, int *out_def_idx);
/* The queue-count text box inside a build button, dialog space.
 * Returns 0 when that button has no queue. */
int  HUD_GetQueueBadgeDialogRect(int slot, SDL_Rect *out);
/* A build button's count: how many a click adds or a right click takes
 * off, as the held keys say. Ctrl is TAK_FACTORY_ALL, a def made without
 * end or every one taken off, Shift five, else one (legacy:150094-150101,
 * manual section IV). */
uint16_t HUD_BuildCountArg(void);
/* The rank shield frame a veteran level shows, bronze 0 to gold 2, or
 * -1 for none: levels 4 to 6 bronze, 7 to 9 silver, 10 gold. */
int      HUD_RankShieldFrame(int level);
/* The help line a build button gives the sidebar while the pointer
 * rests on it: the unit's name over the cost word and its price
 * (legacy:149796-149810, format "%s\n%s %d"). 1 when written. */
int      HUD_BuildButtonHelp(int def_idx, char *out, size_t cap);
/* Shift and Ctrl held, read by scancode as the order clicks read them.
 * SDL's modifier state keeps Shift when a browser reports its release as
 * Caps Lock (xkb shift:both_capslock_cancel). */
#define HUD_HELD_SHIFT 1
#define HUD_HELD_CTRL  2
int      HUD_HeldKeys(const uint8_t *keys);
uint16_t HUD_BuildCountFor(int held);
/* The label on a build button: the count a factory has queued and
 * building, or +++ for the def a factory makes or a walking builder
 * summons without end (legacy:149922-149930). 0 and an empty string
 * when there is none. */
int  HUD_QueueBadgeText(int factory, int def_idx, char *out, size_t cap);

#endif /* TAK_HUD_H */
