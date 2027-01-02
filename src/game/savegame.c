/*
 * savegame.c: the game state inside the .oksave container.
 *
 * The container carries bytes. This is the half that knows what a
 * battle is. Every field goes out at an explicit width through
 * tak_bytes.h and no struct is ever handed to a write call, so a save
 * written by the 32 bit Windows build or the wasm32 browser build
 * opens on a 64 bit macOS or Linux build.
 *
 * Nothing here touches a platform or a window. See
 * docs/notes/saves.md.
 */

#include "tak_savegame.h"


#include "tak_ai.h"
#include "tak_battle_config.h"
#include "tak_battle_record.h"
#include "tak_bytes.h"
#include "tak_cob.h"
#include "tak_command_queue.h"
#include "tak_cob_vm.h"
#include "tak_mission_script.h"
#include "tak_economy.h"
#include "tak_features.h"
#include "tak_map_fingerprint.h"
#include "tak_map_scenario.h"
#include "tak_memory.h"
#include "tak_occupancy.h"
#include "tak_rules.h"
#include "tak_savefile.h"
#include "tak_sim_hash.h"
#include "tak_sim_rand.h"
#include "tak_unit.h"
#include "tak_util.h"
#include "tak_world.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* ── section layouts ──────────────────────────────────────────────── */

/* CFGB, the battle the player set up. */
#define CFGB_MAP_NAME       0u
#define CFGB_MAP_NAME_CAP  96u
#define CFGB_PLAYERS       (CFGB_MAP_NAME + CFGB_MAP_NAME_CAP)
#define CFGB_SLOT_BYTES    52u
#define CFGB_SLOT_NAME_CAP 32u
#define CFGB_OPTIONS       (CFGB_PLAYERS + CFGB_SLOT_BYTES * TAK_MAX_PLAYERS)
#define CFGB_OPTION_COUNT   9u
#define CFGB_END           (CFGB_OPTIONS + CFGB_OPTION_COUNT * 4u)
_Static_assert(CFGB_END == TAK_CFGB_BYTES, "CFGB layout and width disagree");
/* Written after the record: each seat's claimed start, one byte a seat,
 * then flags, then the sim enhancements, which a reader that stops at
 * TAK_CFGB_BYTES never sees. */
#define CFGB_STARTS         CFGB_END
#define CFGB_FLAGS          (CFGB_STARTS + TAK_MAX_PLAYERS)
#define CFGB_ENH            (CFGB_FLAGS + 1u)
#define CFGB_WRITE_BYTES    (CFGB_ENH + 4u)
#define CFGB_F_NUMBERED     0x01u
#define CFGB_F_REMASTERED   0x02u
#define CFGB_F_MAP_SCRIPT   0x04u
_Static_assert(CFGB_WRITE_BYTES == TAK_CFGB_WRITE_BYTES, "CFGB tail and width disagree");

/* WRLD, the world scalars and the per player tallies. */
#define WRLD_MAP_NAME        0u
#define WRLD_MAP_NAME_CAP   96u
#define WRLD_KINGDOM        (WRLD_MAP_NAME + WRLD_MAP_NAME_CAP)
#define WRLD_KINGDOM_CAP    32u
#define WRLD_END_REASON     (WRLD_KINGDOM + WRLD_KINGDOM_CAP)
#define WRLD_END_REASON_CAP 64u
#define WRLD_SCALARS        (WRLD_END_REASON + WRLD_END_REASON_CAP)
#define WRLD_SCALAR_COUNT   13u
#define WRLD_STATS          (WRLD_SCALARS + WRLD_SCALAR_COUNT * 4u)
#define WRLD_STAT_BYTES     24u
/* The diplomacy a battle sets, and the seats that gave up. One byte a
 * pair over 0..TAK_MAX_PLAYERS, so the zero row and column that no
 * seat uses are written rather than indexed around. */
#define WRLD_DIPLO_N        ((TAK_MAX_PLAYERS + 1) * (TAK_MAX_PLAYERS + 1))
#define WRLD_ALLIED         (WRLD_STATS + WRLD_STAT_BYTES * (TAK_MAX_PLAYERS + 1))
#define WRLD_SHARE_VISION   (WRLD_ALLIED + WRLD_DIPLO_N)
#define WRLD_SHARE_UNITS    (WRLD_SHARE_VISION + WRLD_DIPLO_N)
#define WRLD_SHARE_MANA     (WRLD_SHARE_UNITS + WRLD_DIPLO_N)
#define WRLD_RESIGNED       (WRLD_SHARE_MANA + WRLD_DIPLO_N)
/* One byte a condition for met and for celebrated, so a reloaded
 * mission does not announce a condition twice. */
#define WRLD_COND_MET       (WRLD_RESIGNED + (TAK_MAX_PLAYERS + 1))
#define WRLD_COND_CELEB     (WRLD_COND_MET + TAK_MISSION_MAX_CONDITIONS)
#define WRLD_END            (WRLD_COND_CELEB + TAK_MISSION_MAX_CONDITIONS)
_Static_assert(WRLD_END == TAK_WRLD_BYTES, "WRLD layout and width disagree");
/* Past the record every reader requires: a reader that knows the
 * record and no more stops at WRLD_END. */
#define WRLD_SIM_TICK       WRLD_END
/* Then what the console's commands changed, absent before them. */
#define WRLD_CON_SHOTS      (WRLD_SIM_TICK + 4u)
#define WRLD_CON_RADAR      (WRLD_CON_SHOTS + 2u)
#define WRLD_CON_VIEW       (WRLD_CON_RADAR + (TAK_MAX_PLAYERS + 1))
#define WRLD_CON_LIMIT      (WRLD_CON_VIEW + (TAK_MAX_PLAYERS + 1))
#define WRLD_CON_PCT        (WRLD_CON_LIMIT + 4u * (TAK_MAX_PLAYERS + 1))
#define WRLD_CON_CALLED     (WRLD_CON_PCT + 4u * (TAK_MAX_PLAYERS + 1))
#define WRLD_CON_END        (WRLD_CON_CALLED + (TAK_MAX_PLAYERS + 1))
/* The scenery's frame count and serial and the wind, after the console. */
#define WRLD_FX_FRAME       WRLD_CON_END
#define WRLD_FX_SERIAL      (WRLD_FX_FRAME + 4u)
#define WRLD_WIND_MIN       (WRLD_FX_SERIAL + 4u)
#define WRLD_WIND_MAX       (WRLD_WIND_MIN + 4u)
#define WRLD_WIND_SPEED     (WRLD_WIND_MAX + 4u)
#define WRLD_WIND_X         (WRLD_WIND_SPEED + 4u)
#define WRLD_WIND_Z         (WRLD_WIND_X + 4u)
#define WRLD_WIND_NEXT      (WRLD_WIND_Z + 4u)
#define WRLD_WIND_RAND      (WRLD_WIND_NEXT + 4u)
#define WRLD_WIND_HEADING   (WRLD_WIND_RAND + 4u)
#define WRLD_WIND_CHANGED   (WRLD_WIND_HEADING + 2u)
#define WRLD_FX_END         (WRLD_WIND_CHANGED + 1u)
/* Then each condition's kill count, in the mission's condition order. */
#define WRLD_KILLS          WRLD_FX_END
#define WRLD_KILLS_END      (WRLD_KILLS + 4u * TAK_MISSION_MAX_CONDITIONS)
#define WRLD_WRITE_BYTES    WRLD_KILLS_END
_Static_assert(WRLD_WRITE_BYTES == TAK_WRLD_WRITE_BYTES, "WRLD tail and width disagree");

/* The scalars, in the order they are written. */
#define WS_WATER_HEIGHT    0u
#define WS_SK_TICKS        1u
#define WS_SK_GAME_OVER    2u
#define WS_SK_WINNER       3u
#define WS_SK_RESULT       4u
#define WS_SK_END_TICK     5u
#define WS_SK_STATS_OPEN   6u
#define WS_MI_TICKS        7u
#define WS_MI_SECONDS      8u
#define WS_MI_OBJECTIVES   9u
#define WS_MI_VICTORY     10u
#define WS_RAND_STATE     11u
#define WS_MI_DEFEAT      12u

#define CAMR_X 0u
#define CAMR_Y 4u
_Static_assert(CAMR_Y + 4u == TAK_CAMR_BYTES, "CAMR layout and width disagree");

/* DEFS, one record per definition the battle reaches. */
#define DEFS_NAME_IDX 0u
#define DEFS_KIND     2u
#define DEFS_PAD      3u
#define DEFS_HASH     4u
_Static_assert(DEFS_HASH + 8u == TAK_DEFS_RECORD_BYTES,
               "DEFS layout and width disagree");

/* ── UNIT, one record per slot ────────────────────────────────────
 *
 * A slot is reused once its unit dies, but a unit never moves slot, so
 * slot i is written to record i and read back into slot i, dead slots
 * included. That is what keeps Unit.target, build_target, carried_by,
 * load_queue, xfer_cargo and both projectile handles valid with no
 * remap pass.
 *
 * A dead slot is a tombstone: its lifecycle byte, its stable id and
 * where it fell, and the rest of the record zero. Everything else in
 * a dead slot is whatever it held when the unit died. */
#define U_STABLE_ID       0u
#define U_WORLD_X         4u
#define U_WORLD_Y         8u
#define U_HEADING        12u
#define U_PITCH          16u
#define U_ROLL           20u
#define U_VELOCITY       24u
#define U_HEALTH         28u
#define U_MAX_HEALTH     32u
#define U_CMD_X          36u
#define U_CMD_Y          40u
#define U_PATROL_X       44u
#define U_PATROL_Y       48u
#define U_EXPERIENCE     52u
#define U_RECLAIM_ACCUM  56u
#define U_RAISE_LEFT     60u
#define U_UNLOAD_GX      64u
#define U_UNLOAD_GY      68u
#define U_FLIGHT_ALT     72u
#define U_MANA           76u
#define U_MANA_MAX       80u
#define U_BUILD_HP       84u
#define U_SUBPIXEL_X     88u
#define U_SUBPIXEL_Y     92u
#define U_CUR_SPEED      96u
#define U_PATH_GOAL_X   100u
#define U_PATH_GOAL_Y   104u
#define U_WP_BEST_D2    108u
#define U_STALL_PX      112u
#define U_STALL_PY      116u
#define U_STALL_RT_LEFT 120u
#define U_STALL_RT_BEST 124u
#define U_STALL_RT_MARK 128u
#define U_STALL_LN_BEST 132u
#define U_STALL_LN_MARK 136u
#define U_STALL_TAIL    140u
#define U_STALL_ORD_X   144u
#define U_STALL_ORD_Y   148u
#define U_ROUTE_SEG_X   152u
#define U_ROUTE_SEG_Y   156u
#define U_RALLY_X       160u
#define U_RALLY_Y       164u
/* The definition, as a DEFS record ordinal. A raw registry index does
 * not travel: a loose file install or a mod changes the order. */
#define U_DEF_REF       168u

#define U_W16           172u
#define U_TARGET        (U_W16 +  0u)
#define U_CMD_KIND      (U_W16 +  2u)
#define U_ATTACK_CD     (U_W16 +  4u)
#define U_KILLS         (U_W16 +  6u)
#define U_BUILD_TARGET  (U_W16 +  8u)
#define U_RECLAIM_TX    (U_W16 + 10u)
#define U_RECLAIM_TY    (U_W16 + 12u)
#define U_CARRIED_BY    (U_W16 + 14u)
#define U_CARGO_COUNT   (U_W16 + 16u)
#define U_CARGO_SIZE    (U_W16 + 18u)
#define U_XFER_CARGO    (U_W16 + 20u)
#define U_CARRY_SEQ     (U_W16 + 22u)
#define U_CARRY_NEXT    (U_W16 + 24u)
#define U_GATE_SCAN_CD  (U_W16 + 26u)
#define U_GATE_HOLD     (U_W16 + 28u)
#define U_OCC_TX        (U_W16 + 30u)
#define U_OCC_TY        (U_W16 + 32u)
#define U_NANO_IDLE     (U_W16 + 34u)
#define U_WP_STALL      (U_W16 + 36u)
#define U_PATH_REPLAN   (U_W16 + 38u)
#define U_ROUTE_SERIAL  (U_W16 + 40u)
#define U_STALL_TSERIAL (U_W16 + 42u)
#define U_STALL_TICKS   (U_W16 + 44u)
#define U_ROUTE_CHECK   (U_W16 + 46u)
#define U_STILL_TICKS   (U_W16 + 48u)
#define U_SCRIPT_EV     (U_W16 + 50u)
#define U_W16_END       (U_W16 + 50u + UNIT_SCRIPT_EV_COUNT * 2u)

#define U_B8            U_W16_END
#define U_PLAYER_ID     (U_B8 +  0u)
#define U_COLOR_IDX     (U_B8 +  1u)
#define U_ALIVE         (U_B8 +  2u)
#define U_AGGRO         (U_B8 +  3u)
#define U_WEAPON_SLOT   (U_B8 +  4u)
#define U_CORPSE_TYPE   (U_B8 +  5u)
#define U_RAISE_MODE    (U_B8 +  6u)
#define U_LOADQ_LEN     (U_B8 +  7u)
#define U_XFER_TICKS    (U_B8 +  8u)
#define U_XFER_WAIT     (U_B8 +  9u)
#define U_UNLOAD_STAGE  (U_B8 + 10u)
#define U_UNLOAD_DELAY  (U_B8 + 11u)
#define U_UNLOAD_HOLD   (U_B8 + 12u)
#define U_UNLOAD_TRIES  (U_B8 + 13u)
#define U_UNLOAD_RESTS  (U_B8 + 14u)
#define U_UNLOAD_APPR   (U_B8 + 15u)
#define U_UNDER_CONSTR  (U_B8 + 16u)
#define U_COB_ACT       (U_B8 + 17u)
#define U_COB_STANCE    (U_B8 + 18u)
#define U_COB_YARD      (U_B8 + 19u)
#define U_COB_BUGGER    (U_B8 + 20u)
#define U_FLYING        (U_B8 + 21u)
#define U_SFX_OCCUPY    (U_B8 + 22u)
#define U_ATTACK_EXPL   (U_B8 + 23u)
#define U_OCC_ON        (U_B8 + 24u)
#define U_OCC_PENDING   (U_B8 + 25u)
#define U_OCC_FX        (U_B8 + 26u)
#define U_OCC_FZ        (U_B8 + 27u)
#define U_PATH_LEN      (U_B8 + 28u)
#define U_PATH_INDEX    (U_B8 + 29u)
#define U_PATH_FAILED   (U_B8 + 30u)
#define U_PATH_PENDING  (U_B8 + 31u)
#define U_PATH_WAIT     (U_B8 + 32u)
#define U_BLOCKED_TICKS (U_B8 + 33u)
#define U_STALL_TINDEX  (U_B8 + 34u)
#define U_STALL_ESC     (U_B8 + 35u)
#define U_ROUTE_FLAGS   (U_B8 + 36u)
#define U_OCC_PARKED    (U_B8 + 37u)
#define U_ANIM_STATE    (U_B8 + 38u)
#define U_WALK_THREAD   (U_B8 + 39u)
#define U_KILLED_THREAD (U_B8 + 40u)
#define U_BUILD_THREAD  (U_B8 + 41u)
#define U_MOVE_TIER     (U_B8 + 42u)
#define U_TURN_SIGN     (U_B8 + 43u)
#define U_PRODQ_LEN     (U_B8 + 44u)
#define U_RALLY_SET     (U_B8 + 45u)
#define U_HAS_COB       (U_B8 + 46u)
/* Version 2 on. A version 1 record has 0 here, the unturned facing. */
#define U_FACING        (U_B8 + 47u)
#define U_B8_END        (U_B8 + 48u)

#define U_WPN           U_B8_END
#define U_WPN_BYTES     18u
#define U_WPN_COOLDOWN   0u
#define U_WPN_BURST_T    4u
#define U_WPN_BURST_REM  8u
#define U_WPN_BURST_TGT 10u
#define U_WPN_AIM_TICKS 12u
#define U_WPN_AIM_TGT   14u
#define U_WPN_AIM_SLOT  16u
/* Port 22 heard for the aim, in what was a spare byte. An older record
 * reads back not yet aimed. */
#define U_WPN_AIM_READY 17u
#define U_WPN_END       (U_WPN + U_WPN_BYTES * 3u)

#define U_LOAD_QUEUE    U_WPN_END
#define U_PROD_QUEUE    (U_LOAD_QUEUE + UNIT_LOAD_QUEUE_MAX * 2u)
/* The fog anchor: where this unit's reveal was last worked out from. */
#define U_FOG_X         (U_PROD_QUEUE + UNIT_PROD_QUEUE_MAX * 2u)
#define U_FOG_Y         (U_FOG_X + 4u)
#define U_FOG_SIGHT     (U_FOG_X + 8u)
#define U_FOG_LIT       (U_FOG_X + 10u)
/* The free self repair carry, one byte, at the end so a file written
 * before it reads back with the carry at zero. */
#define U_HEAL_FRAC     (U_FOG_X + 12u)
/* The builder's closest approach to the frame it is building. */
#define U_BUILD_NEAR    (U_FOG_X + 13u)
/* The mission script's attack and armour scales, in percent. */
#define U_ATTACK_PCT    (U_FOG_X + 15u)
#define U_ARMOR_PCT     (U_FOG_X + 17u)
/* Version 3 on: a formation move's group, pace and heading, and the
 * legs a queued one left. An older record reads back with none. */
#define U_MOVE_GROUP    (U_FOG_X + 19u)
#define U_MOVE_PACED    (U_FOG_X + 23u)
#define U_FACE_HEADING  (U_FOG_X + 24u)
#define U_FACE_MODE     (U_FOG_X + 26u)
#define U_LEG_COUNT     (U_FOG_X + 27u)
#define U_LEGS          (U_FOG_X + 28u)
/* Version 5 on: sixteen legs, each any order Shift queues, its def as a
 * definition ordinal. Legs past those go at the end from version 21. */
#define U_LEGS_V5       16
#define U_LEG_BYTES     24u
#define U_LEG_X          0u
#define U_LEG_Y          4u
#define U_LEG_GROUP      8u
#define U_LEG_HEADING   12u
#define U_LEG_FACE      14u
#define U_LEG_PACED     15u
#define U_LEG_KIND      16u
#define U_LEG_FACING    17u
#define U_LEG_DEF       18u
#define U_LEG_TARGET    20u
/* Version 4 on, after the formation legs: the D-025 count and the
 * target passed over. An older record reads back passing nothing over. */
#define U_BLOCKED_SHOTS (U_LEGS + U_LEG_BYTES * U_LEGS_V5)
#define U_BLOCKED_ID    (U_BLOCKED_SHOTS + 1u)
#define U_SKIP_ID       (U_BLOCKED_SHOTS + 5u)
#define U_SKIP_UNTIL    (U_BLOCKED_SHOTS + 9u)
#define U_SKIP_X        (U_BLOCKED_SHOTS + 13u)
#define U_SKIP_Y        (U_BLOCKED_SHOTS + 17u)
#define U_SKIP_TX       (U_BLOCKED_SHOTS + 21u)
#define U_SKIP_TY       (U_BLOCKED_SHOTS + 25u)
/* Version 5 on: how many each production run holds beyond its first,
 * and an idle factory's wait before it tries its queue again. */
#define U_PROD_MORE     (U_BLOCKED_SHOTS + 29u)
#define U_PROD_WAIT     (U_PROD_MORE + 2u * UNIT_PROD_QUEUE_MAX)
/* Version 6 on: each weapon's drawn shot, its UNIT_DRAW_* state and
 * the target plus one. An older record reads back nothing drawn. */
#define U_DRAW          (U_PROD_WAIT + 1u)
#define U_DRAW_BYTES    3u
/* Version 7 on: the point a builder walks to. An older record reads
 * back zero, and that builder walks to the site itself. */
#define U_BUILD_GX      (U_DRAW + U_DRAW_BYTES * 3u)
#define U_BUILD_GY      (U_BUILD_GX + 4u)
/* Version 8 on: the attack handler's wait. An older record reads back
 * not waiting. */
#define U_RESEARCH_WAIT (U_BUILD_GY + 4u)
/* Version 9 on: the death weapon a dying unit still owes. An older
 * record reads back owing none. */
#define U_DEATH_BLAST   (U_RESEARCH_WAIT + 1u)
/* Version 10 on: a builder's summons, 1 without end and 2 held for
 * units on its spot, its def as a definition ordinal, and a bit for
 * each queued leg that is one without end. An older record reads back
 * none. */
#define U_BUILD_ENDLESS (U_DEATH_BLAST + 1u)
#define U_BUILD_TRIES   (U_BUILD_ENDLESS + 1u)
#define U_BUILD_WAIT    (U_BUILD_ENDLESS + 2u)
#define U_BUILD_DEF     (U_BUILD_ENDLESS + 3u)
#define U_LEG_ENDLESS   (U_BUILD_ENDLESS + 5u)
/* Version 11 on: a flyer's crowd score, the air leg it flies, the ring
 * its move falls back to with the bit that says it has, and the frames
 * it holds. An older record reads back uncrowded, on no leg, with the
 * ring still to draw and nothing held. */
#define U_AIR_CROWD     (U_LEG_ENDLESS + 2u)
#define U_AIR_MODE      (U_AIR_CROWD + 1u)
#define U_AIR_REACH     (U_AIR_CROWD + 2u)
#define U_AIR_CIRCLES   (U_AIR_CROWD + 3u)
#define U_AIR_BEARING   (U_AIR_CROWD + 4u)
#define U_AIR_X         (U_AIR_CROWD + 6u)
#define U_AIR_Y         (U_AIR_CROWD + 10u)
#define U_AIR_OX        (U_AIR_CROWD + 14u)
#define U_AIR_OY        (U_AIR_CROWD + 18u)
#define U_AIR_BAND      (U_AIR_CROWD + 22u)
#define U_AIR_HOLD      (U_AIR_CROWD + 23u)
/* Version 12 on: a hover attack's stage, the frames before it looks
 * again, its step outs, what it heard and its point. An older record
 * reads back in no hover attack, which starts afresh. */
#define U_HOVER_STATE   (U_AIR_CROWD + 24u)
#define U_HOVER_WAIT    (U_HOVER_STATE + 1u)
#define U_HOVER_STEPS   (U_HOVER_STATE + 2u)
#define U_HOVER_EVENTS  (U_HOVER_STATE + 3u)
#define U_HOVER_X       (U_HOVER_STATE + 4u)
#define U_HOVER_Y       (U_HOVER_STATE + 8u)
/* Version 13 on: a fight's post and leash, or the point a patrol goes on
 * to after repairs. An older record reads back none. */
#define U_POST_SET      (U_HOVER_STATE + 12u)
#define U_POST_LEASH    (U_POST_SET + 1u)
#define U_POST_X        (U_POST_SET + 3u)
#define U_POST_Y        (U_POST_SET + 7u)
/* Version 14 on: the ticks a self destruct has left. An older record
 * reads back none. */
#define U_SELFD_TICKS   (U_POST_SET + 11u)
/* Version 15 on: the last enemy unit that hit it and the tick it did.
 * An older record reads back never hit. */
#define U_HIT_BY        (U_SELFD_TICKS + 2u)
#define U_HIT_TICK      (U_HIT_BY + 4u)
/* Version 16 on: the cloak, 1 wanted and 2 hidden now, and the ticks
 * before it may hide again. An older record reads back no cloak. */
#define U_CLOAK         (U_HIT_TICK + 4u)
#define U_CLOAK_WAIT    (U_CLOAK + 1u)
/* Version 17 on: the ticks a paralyzer still holds the unit. An older
 * record reads back free. */
#define U_PARALYZED     (U_CLOAK_WAIT + 2u)
/* Version 18 on: a magic death's ports and the whiteout left, which the
 * hash reads. An older record reads back an ordinary death. */
#define U_MAGIC_DEATH   (U_PARALYZED + 2u)
#define U_DEATH_DONE    (U_MAGIC_DEATH + 1u)
#define U_MAGIC_FADE    (U_DEATH_DONE + 1u)
/* Version 20 on: what a unit's weapons took on a move order, by stable
 * id. An older record reads back nothing taken. */
#define U_PASS_ID       (U_MAGIC_FADE + 1u)
/* Version 21 on: what each weapon of a unit that fires them all took for
 * itself. An older record reads back nothing taken. */
#define U_SLOT_ID       (U_PASS_ID + 4u)
/* Version 22 on: the legs past the first sixteen and their bits without
 * end. An older record holds no more than sixteen. */
#define U_LEGS_MORE     (U_SLOT_ID + 12u)
#define U_LEG_ENDLESS_HI (U_LEGS_MORE + U_LEG_BYTES * (UNIT_MOVE_LEGS_MAX - U_LEGS_V5))
/* Version 23 on: the heading each weapon's aim was asked for. An older
 * record reads back 0, and an aim off it is asked again. */
#define U_AIM_HDG       (U_LEG_ENDLESS_HI + 2u)
/* Version 24 on: a flyer's course, with 2 in the byte before it, and the
 * floor it last flew over. An older record reads back the unit's heading
 * and no floor. */
#define U_COURSE_SET    (U_AIM_HDG + 6u)
#define U_COURSE        (U_COURSE_SET + 1u)
#define U_AIR_FLOOR     (U_COURSE + 2u)
/* Version 25 on: a wanderer's wander (tak_wander.h). An older record
 * reads back none, and one begins where the unit stands. */
#define U_WANDER_ANCHOR (U_AIR_FLOOR + 1u)
#define U_WANDER_POINT  (U_WANDER_ANCHOR + 8u)
#define U_WANDER_NEXT   (U_WANDER_POINT + 8u)
#define U_WANDER_PHASE  (U_WANDER_NEXT + 2u)
#define U_WANDER_OUT    (U_WANDER_PHASE + 1u)
#define U_WANDER_WAIT   (U_WANDER_OUT + 1u)
#define U_WANDER_WALK   (U_WANDER_WAIT + 1u)
/* Version 26 on: a building's placement roll. An older record reads back
 * none, a building standing straight. */
#define U_BUILD_ROLL    (U_WANDER_WALK + 1u)
/* Version 27 on: how long a ship has been held on a hull and where. An
 * older record reads back not held. */
#define U_HULL_PIN      (U_BUILD_ROLL + 2u)
#define U_HULL_PIN_X    (U_HULL_PIN + 2u)
#define U_HULL_PIN_Y    (U_HULL_PIN_X + 4u)
#define U_END           (U_HULL_PIN_Y + 4u)
_Static_assert(U_END == TAK_UNIT_RECORD_BYTES, "UNIT layout and width disagree");

/* Where leg i of a unit record starts: the first sixteen in their
 * version 5 place, the rest at the end. */
static size_t unit_leg_off(int i) {
    return i < U_LEGS_V5 ? U_LEGS + (size_t)i * U_LEG_BYTES
                         : U_LEGS_MORE + (size_t)(i - U_LEGS_V5) * U_LEG_BYTES;
}

/* PROJ, one record per pool slot. The pool recycles slots and its
 * count is a high water mark the hash covers, so every slot up to that
 * mark gets a record and a dead one carries only its flag. */
#define P_ALIVE           0u
/* The death type a kill by the shot passes on, in a byte the alive word
 * never used. An older record reads back 0, a death with no weapon's. */
#define P_DEATH_CAUSE     1u
#define P_WORLD_X         4u
#define P_WORLD_Y         8u
#define P_SUB_X          12u
#define P_SUB_Y          16u
#define P_DIR_X          20u
#define P_DIR_Y          24u
#define P_SPEED          28u
#define P_DAMAGE         32u
#define P_AOE            36u
#define P_EDGE           40u
#define P_DEST_X         44u
#define P_DEST_Y         48u
#define P_SRC_X          52u
#define P_SRC_Y          56u
#define P_HEIGHT         60u
#define P_VEL_UP         64u
#define P_GRAVITY        68u
#define P_HEADING        72u
#define P_PITCH          76u
#define P_ROLL           80u
#define P_SPIN_PITCH     84u
#define P_SPIN_HEADING   88u
#define P_SPIN_ROLL      92u
#define P_SRC_HEIGHT     96u
#define P_TARGET        100u
#define P_SHOOTER       102u
#define P_TTL           104u
#define P_AGE           106u
#define P_PLAYER_ID     108u
#define P_VISUAL_KIND   109u
#define P_FRIENDLY_FIRE 110u
#define P_IS_BEAM       111u
#define P_COLOR_IDX     112u
#define P_SCALE_COUNT   113u
#define P_HIT_CLASS     114u
#define P_HIT_SOUND     116u
#define P_WATER_SOUND   118u
#define P_SCALES        120u
#define P_SCALE_BYTES     6u
/* At the end, so a file written before it reads back as a plain shot. */
#define P_MIND_CONTROL  (P_SCALES + P_SCALE_BYTES * TAK_DAMAGE_CATEGORY_MAX)
/* Version 2 on. A version 1 record has 0 here, a shot that is never
 * stopped on its way, which is how every shot flew then. */
#define P_PATH_FLAGS    (P_MIND_CONTROL + 1u)
#define P_BLAST_FLAGS   (P_PATH_FLAGS + 1u)   /* version 3 on */
/* A wandering shot, version 4 on. Its art goes by name. */
#define P_WANDER        (P_BLAST_FLAGS + 1u)
#define P_WANDER_STEPS  (P_WANDER + 1u)
#define P_WANDER_HOLD   (P_WANDER + 2u)
#define P_WANDER_PIC    (P_WANDER + 4u)
#define P_WANDER_X      (P_WANDER + 6u)
#define P_WANDER_Y      (P_WANDER + 10u)
#define P_WANDER_VX     (P_WANDER + 14u)
#define P_WANDER_VY     (P_WANDER + 18u)
#define P_WANDER_BVX    (P_WANDER + 22u)
#define P_WANDER_BVY    (P_WANDER + 26u)
#define P_WANDER_AMP_X  (P_WANDER + 30u)
#define P_WANDER_AMP_Y  (P_WANDER + 34u)
#define P_WANDER_SEED   (P_WANDER + 38u)
#define P_WANDER_LEFT   (P_WANDER + 42u)
#define P_WANDER_TURN   (P_WANDER + 46u)
#define P_WANDER_EVERY  (P_WANDER + 50u)
#define P_WANDER_ART    (P_WANDER + 54u)   /* three string indices */
/* A guided shot's turn rate, version 5 on. An older record has 0, a
 * shot that flies straight, which is how every shot flew then. */
#define P_TURN_RATE     (P_WANDER + 60u)
#define P_END           (P_TURN_RATE + 2u)
_Static_assert(P_END == TAK_PROJ_RECORD_BYTES, "PROJ layout and width disagree");

/* FEAT, one record per placed feature, corpses included. */
#define F_FEAT_ID     0u
#define F_TILE_X      2u
#define F_TILE_Z      4u
#define F_HEADING     6u
#define F_PITCH       8u
#define F_ROLL       10u
#define F_COLOR_IDX  12u
#define F_DEF_REF    14u
#define F_WORLD_X    16u
#define F_WORLD_Y    20u
#define F_DECOMPOSE  24u
#define F_SINK       28u
#define F_FACING     30u   /* version 2 on, 0 in a version 1 record */
#define F_SEA        31u   /* 0 in an older record */
/* Version 3 on: blast damage, death and fire, all 0 in an older record. */
#define F_DAMAGE     32u
#define F_FX         34u
#define F_SPARK      35u
#define F_ANIM_ON    36u   /* bit 0 the sequence, 1 the front flame, 2 the back */
#define F_SWEPT      37u   /* 0 in an older record */
#define F_ANIM_FRAME 38u
#define F_ANIM_WAIT  40u
#define F_FRONT_FRAME 42u
#define F_FRONT_WAIT 44u
#define F_BACK_FRAME 46u
#define F_BACK_WAIT  48u
#define F_FX_SERIAL  50u
#define F_RUBBLE     54u
#define F_SPARKS     55u   /* 0 in an older record */
/* Version 4 on: a body in the sea's way left to the ground and the lift
 * its fade began at, 0 in an older record. */
#define F_SEA_LIFT   56u
#define F_SEA_FADE   60u
#define F_END        64u
_Static_assert(F_END == TAK_FEAT_RECORD_BYTES, "FEAT layout and width disagree");

/* FOGV. Fog is history and cannot be recomputed from the present, so
 * every seat layer goes in the file, not only the local one. */
#define FOG_W          0u
#define FOG_H          4u
#define FOG_CELL_PX    8u
#define FOG_LAYER_MASK 12u
#define FOG_HEAD_END   16u
_Static_assert(FOG_HEAD_END == TAK_FOGV_HEADER_BYTES,
               "FOGV header layout and width disagree");

/* OCCU, the unit occupancy layer. It looks derived, and every cell of
 * it can be restamped from the units standing on the map, but who
 * holds a cell two footprints both cover is decided by which unit
 * claimed it first. That is history, the same way fog is, and no
 * amount of looking at the present recovers it. */
#define OCC_W        0u
#define OCC_H        4u
#define OCC_HEAD_END 8u
_Static_assert(OCC_HEAD_END == TAK_OCCU_HEADER_BYTES,
               "OCCU header layout and width disagree");
#define OCC_UNIT     0u
#define OCC_OWNER    2u
#define OCC_FLAGS    3u
#define OCC_CELL_END 4u
_Static_assert(OCC_CELL_END == TAK_OCCU_CELL_BYTES,
               "OCCU cell layout and width disagree");

/* CMDQ, the orders still waiting for their tick. The queue runs at the
 * top of a tick and the AI submits for the next one at the bottom, so
 * between ticks it is rarely empty and a save that dropped it would
 * quietly cancel every order in flight. Not in the hash: two peers are
 * entitled to hold different commands in flight, because one a player
 * has just given has not reached the others yet. */
#define CQ_TICK        0u
#define CQ_DELAY       4u
#define CQ_ARRIVAL     8u
#define CQ_COUNT      12u
#define CQ_HEAD_END   16u
_Static_assert(CQ_HEAD_END == TAK_CMDQ_HEADER_BYTES,
               "CMDQ header layout and width disagree");
#define CQ_R_ARRIVAL     0u
#define CQ_R_TICK        4u
#define CQ_R_TARGET_X    8u
#define CQ_R_TARGET_Y   12u
#define CQ_R_TARGET_ID  16u
#define CQ_R_UNIT_COUNT 20u
#define CQ_R_BUILD_TYPE 22u
#define CQ_R_ARG        24u
#define CQ_R_SEAT       26u
#define CQ_R_TYPE       27u
#define CQ_R_END        28u
_Static_assert(CQ_R_END == TAK_CMDQ_ENTRY_BYTES,
               "CMDQ entry layout and width disagree");

/* ECON. max_mana and regen_per_sec look derivable from the monarch
 * and the lodestones, but they are adjusted in place on every capture
 * and loss and there is no recompute from the world. */
#define EC_ACTIVE       0u
#define EC_PLAYERS      4u
#define EC_SLOT_BYTES  40u
#define EC_MANA         0u
#define EC_MAX_MANA     4u
#define EC_REGEN        8u
#define EC_SPENT_LAST  12u
#define EC_EARNED_LAST 16u
#define EC_EARNED_ACC  20u
#define EC_SPENT_ACC   24u
#define EC_WINDOW      28u
#define EC_SHARE       32u
#define EC_DEMAND      36u
#define EC_END         (EC_PLAYERS + EC_SLOT_BYTES * TAK_MAX_PLAYERS)
_Static_assert(EC_END == TAK_ECON_BYTES, "ECON layout and width disagree");

/* One COB piece, and the fixed half of one COB thread. */
#define CP_ROT         0u
#define CP_ROT_TARGET 12u
#define CP_ROT_SPEED  24u
#define CP_SPIN_SPEED 36u
#define CP_SPIN_ACCEL 48u
#define CP_POS        60u
#define CP_POS_TARGET 72u
#define CP_POS_SPEED  84u
#define CP_HIDDEN     96u
#define CP_EXPLODED   97u
#define CP_SHADOW_OFF 98u
#define CP_SHADE_OFF  99u
#define CP_END       100u
_Static_assert(CP_END == TAK_COB_PIECE_BYTES,
               "COB piece layout and width disagree");

#define CT_PC           0u
#define CT_SLEEP        4u
#define CT_RETURN_VAL   8u
#define CT_SIGNAL_MASK 12u
#define CT_WAIT_PIECE  16u
#define CT_WAIT_CHILD  18u
#define CT_WAIT_AXIS   19u
#define CT_WAIT_KIND   20u
#define CT_SP          21u
#define CT_ALIVE       22u
#define CT_HAS_RETURN  23u
#define CT_END         24u
_Static_assert(CT_END == TAK_COB_THREAD_BYTES,
               "COB thread layout and width disagree");

/* The reader understands each section up to this version. */
#define VER_DEFS 1
/* CFGB 2 carries enhancements. A save with none but the remastered rules,
 * which version 1 carries as a flag, is still written as 1, so an older
 * build reads it, and one with others is refused there. */
#define VER_CFGB 2
#define VER_WRLD 1
#define VER_CAMR 1
#define VER_THMB 1
#define VER_STRT 1
#define VER_SUMM 1
#define VER_UNIT 27
#define VER_UPTH 1
#define VER_UCOB 1
#define VER_PROJ 5
#define VER_FEAT 4
#define VER_FOGV 1
#define VER_ECON 1
#define VER_AIST 1
#define VER_OCCU 1
#define VER_CMDQ 2
#define VER_MSCR 1
#define VER_SCEN 1
#define VER_BREC 1

/* ── small helpers ────────────────────────────────────────────────── */

static void set_err(char *err, size_t cap, const char *fmt, ...) {
    if (!err || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

/* A fixed width text field, NUL padded. Never a struct copy. */
static void put_text(uint8_t *p, size_t cap, const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n > cap) n = cap;
    if (n) memcpy(p, s, n);
    if (n < cap) memset(p + n, 0, cap - n);
}

static void get_text(char *dst, size_t dst_cap, const uint8_t *p, size_t cap) {
    if (!dst || dst_cap == 0) return;
    size_t n = cap;
    if (n > dst_cap - 1) n = dst_cap - 1;
    memcpy(dst, p, n);
    dst[n] = '\0';
}

/* ── the definition hash ──────────────────────────────────────────── */

/* FNV-1a over explicitly widened little endian bytes, so the 32 bit
 * Windows build, the wasm32 browser build and the 64 bit macOS and
 * Linux builds all produce the same number from the same definition.
 *
 * Only fields that change how a battle plays go in. Art, icons, sounds
 * and display names are left out on purpose: re-skinning a unit must
 * not refuse a save. */
#define DEF_HASH_SEED 1469598103934665603ull

static uint64_t h64_bytes(uint64_t h, const void *p, size_t n) {
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)b[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t h64_u32(uint64_t h, uint32_t v) {
    unsigned char b[4];
    b[0] = (unsigned char)(v & 0xffu);
    b[1] = (unsigned char)((v >> 8) & 0xffu);
    b[2] = (unsigned char)((v >> 16) & 0xffu);
    b[3] = (unsigned char)((v >> 24) & 0xffu);
    return h64_bytes(h, b, sizeof(b));
}

static uint64_t h64_i32(uint64_t h, int32_t v) { return h64_u32(h, (uint32_t)v); }

/* Floats by bit pattern, moved with memcpy. A pointer cast breaks
 * strict aliasing and a union may move a value rather than the
 * representation. */
static uint64_t h64_f32(uint64_t h, float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof(bits));
    return h64_u32(h, bits);
}

/* Length first, so two different splits cannot collide. */
static uint64_t h64_str(uint64_t h, const char *s) {
    size_t n = s ? strlen(s) : 0;
    h = h64_u32(h, (uint32_t)n);
    return n ? h64_bytes(h, s, n) : h;
}

static uint64_t hash_weapon(uint64_t h, const UnitWeapon *w) {
    h = h64_str(h, w->name);
    h = h64_str(h, w->type);
    h = h64_str(h, w->damage_type);
    h = h64_str(h, w->subtype);
    h = h64_i32(h, w->range);
    h = h64_i32(h, w->min_range);
    h = h64_i32(h, w->area_of_effect);
    h = h64_f32(h, w->edge_effectiveness);
    h = h64_i32(h, w->burst);
    h = h64_i32(h, w->burst_rate_ticks);
    h = h64_i32(h, w->spray_angle);
    h = h64_i32(h, w->reload_ticks);
    h = h64_i32(h, w->damage);
    h = h64_i32(h, w->mana_per_shot);
    h = h64_i32(h, w->velocity_pps);
    h = h64_i32(h, w->water_weapon);
    h = h64_i32(h, w->to_air_weapon);
    h = h64_i32(h, w->no_air_weapon);
    h = h64_i32(h, w->no_radar);
    h = h64_u32(h, w->los_kind);
    h = h64_u32(h, w->is_los);
    h = h64_i32(h, w->emit_ticks);
    h = h64_u32(h, w->is_gravity);
    h = h64_u32(h, w->lob_preferred);
    h = h64_u32(h, w->dropped);
    h = h64_f32(h, w->gravity_adjust);
    h = h64_i32(h, w->spin_pitch);
    h = h64_i32(h, w->spin_heading);
    h = h64_i32(h, w->spin_roll);
    int scales = w->damage_scale_count;
    if (scales < 0) scales = 0;
    if (scales > TAK_DAMAGE_CATEGORY_MAX) scales = TAK_DAMAGE_CATEGORY_MAX;
    h = h64_i32(h, scales);
    for (int i = 0; i < scales; i++) {
        h = h64_str(h, w->damage_scales[i].category);
        h = h64_f32(h, w->damage_scales[i].scale);
    }
    return h;
}

/* The unit's animation script. A save carries every thread's program
 * counter, which is a word index into this code, so the file only
 * means anything against the same script. The script is also
 * behaviour rather than art: it decides when a unit fires, what it
 * hides and what its build stance is, so a changed one would play the
 * battle out differently even without a save in the picture. */
static uint64_t hash_cob_script(uint64_t h, const CobScript *s) {
    if (!s) return h64_u32(h, 0xffffffffu);   /* no script is a state */
    h = h64_u32(h, s->version);
    h = h64_u32(h, s->num_static_vars);
    h = h64_u32(h, s->num_code_words);
    if (s->code) {
        for (uint32_t i = 0; i < s->num_code_words; i++) {
            h = h64_u32(h, s->code[i]);
        }
    }
    h = h64_u32(h, s->num_scripts);
    for (uint16_t i = 0; i < s->num_scripts; i++) {
        h = h64_str(h, s->script_names ? s->script_names[i] : NULL);
        h = h64_u32(h, s->script_offsets ? s->script_offsets[i] : 0u);
    }
    /* The piece names bind the script to the mesh, so a rename moves
     * which piece an opcode turns. */
    h = h64_u32(h, s->num_pieces);
    for (uint16_t i = 0; i < s->num_pieces; i++) {
        h = h64_str(h, s->piece_names ? s->piece_names[i] : NULL);
    }
    return h;
}

static uint64_t hash_unit_def(const UnitDef *d) {
    uint64_t h = DEF_HASH_SEED;
    h = h64_str(h, d->unitname);
    h = h64_str(h, d->side);
    h = h64_str(h, d->category);
    h = h64_str(h, d->damage_category);
    h = h64_str(h, d->movement_class);
    h = h64_str(h, d->corpse);
    h = h64_i32(h, d->corpse_adjust_x);
    h = h64_i32(h, d->corpse_adjust_z);
    h = h64_str(h, d->animate_type);
    h = h64_f32(h, d->mogrium_bounty);
    h = h64_i32(h, d->unitnumber);
    h = h64_f32(h, d->buildtime);
    h = h64_i32(h, d->build_cost);
    h = h64_f32(h, d->worker_time);
    h = h64_i32(h, d->build_distance);
    h = h64_f32(h, d->heal_time);
    h = h64_i32(h, d->kill_xp_value);
    h = h64_i32(h, d->noveteran);
    h = h64_i32(h, d->commander);
    h = h64_i32(h, d->is_feature);
    h = h64_i32(h, d->max_health);
    h = h64_i32(h, d->sight_distance);
    h = h64_i32(h, d->radar_distance);
    /* The jam tags only a mod sets join only when set, so a save of an
     * unmodded battle keeps its hashes. */
    if (d->radar_jam_distance || d->sight_jam_distance) {
        h = h64_i32(h, d->radar_jam_distance);
        h = h64_i32(h, d->sight_jam_distance);
    }
    h = h64_i32(h, d->can_fly);
    h = h64_i32(h, d->cruise_alt);
    h = h64_i32(h, d->activate_when_built);
    h = h64_i32(h, d->floater);
    h = h64_i32(h, d->waterline);
    h = h64_i32(h, d->transport_size);
    h = h64_i32(h, d->transport_capacity);
    h = h64_i32(h, d->transport_size_capacity);
    h = h64_i32(h, d->cant_be_transported);
    h = h64_i32(h, d->cant_be_captured);
    h = h64_i32(h, d->transported_size);
    h = h64_i32(h, d->transport_distance);
    h = h64_i32(h, d->min_water_depth);
    h = h64_i32(h, d->max_water_depth);
    h = h64_i32(h, d->bad_min_water_depth);
    h = h64_i32(h, d->bad_max_water_depth);
    h = h64_i32(h, d->bad_slope);
    h = h64_i32(h, d->max_water_slope);
    h = h64_i32(h, d->bad_water_slope);
    h = h64_f32(h, d->max_velocity);
    h = h64_f32(h, d->acceleration);
    h = h64_f32(h, d->brake_rate);
    h = h64_f32(h, d->turn_rate);
    h = h64_u32(h, d->cap_flags);
    h = h64_i32(h, d->max_mana);
    h = h64_f32(h, d->mana_recharge_per_sec);
    h = h64_i32(h, d->mogrium_storage);
    h = h64_f32(h, d->mogrium_income_per_sec);
    h = h64_i32(h, d->footprint_x);
    h = h64_i32(h, d->footprint_z);
    h = h64_i32(h, d->max_slope);
    h = h64_i32(h, d->bmcode);
    h = h64_i32(h, d->is_gate);
    h = h64_i32(h, d->onoffable);
    h = h64_i32(h, d->yardmap_sacred);
    h = h64_i32(h, d->fire_at_will_random);
    h = h64_i32(h, d->has_standing_order);
    h = h64_i32(h, d->standing_order);
    h = h64_i32(h, d->roams);
    h = h64_i32(h, d->script_launches);
    if (d->idle_wander) h = h64_i32(h, 0x57414e44);   /* wanders when idle */
    /* The yardmap decides which cells a building blocks. */
    int cells = d->footprint_x * d->footprint_z;
    if (cells < 0) cells = 0;
    h = h64_i32(h, d->yardmap ? cells : 0);
    if (d->yardmap && cells) h = h64_bytes(h, d->yardmap, (size_t)cells);
    int weapons = d->num_weapons;
    if (weapons < 0) weapons = 0;
    if (weapons > 3) weapons = 3;
    h = h64_i32(h, weapons);
    for (int i = 0; i < weapons; i++) h = hash_weapon(h, &d->weapons[i]);
    /* The death weapons, only when the file gives one. */
    for (int i = 0; i < 2; i++)
        if (d->death_weapon_set & (1u << i))
            h = hash_weapon(h64_u32(h, 0xde40u + (uint32_t)i), &d->death_weapons[i]);
    h = hash_cob_script(h, d->cob_script);
    return h;
}

static uint64_t hash_feature_def(const FeatureDef *f) {
    uint64_t h = DEF_HASH_SEED;
    h = h64_str(h, f->name);
    h = h64_str(h, f->world);
    h = h64_str(h, f->category);
    h = h64_str(h, f->feature_dead);
    h = h64_i32(h, f->footprint_x);
    h = h64_i32(h, f->footprint_z);
    h = h64_i32(h, f->height);
    h = h64_i32(h, f->blocking);
    h = h64_i32(h, f->reclaimable);
    h = h64_i32(h, f->indestructible);
    h = h64_i32(h, f->damage);
    h = h64_f32(h, f->sacred_site);
    h = h64_f32(h, f->energy);
    h = h64_i32(h, f->autoreclaimable);
    h = h64_i32(h, f->decompose_time);
    h = h64_i32(h, f->resurrectable);
    h = h64_i32(h, f->animatable);
    h = h64_i32(h, f->is_building);
    return h;
}

/* ── the referenced definition set ────────────────────────────────── */

/* Every definition the live battle can still reach. A dead slot is a
 * tombstone whose definition index is whatever it held when it died,
 * so it is deliberately not followed. */
typedef struct DefRef {
    uint8_t kind;
    int32_t index;
} DefRef;

typedef struct DefSet {
    DefRef *refs;
    int     count;
    int     cap;
} DefSet;

static int defset_add(DefSet *s, uint8_t kind, int32_t index) {
    if (index < 0) return 0;
    for (int i = 0; i < s->count; i++) {
        if (s->refs[i].kind == kind && s->refs[i].index == index) return 0;
    }
    if (s->count == s->cap) {
        int cap = s->cap ? s->cap * 2 : 32;
        DefRef *r = (DefRef *)tak_realloc(s->refs, sizeof(DefRef) * (size_t)cap);
        if (!r) return -1;
        s->refs = r;
        s->cap = cap;
    }
    s->refs[s->count].kind = kind;
    s->refs[s->count].index = index;
    s->count++;
    return 0;
}

static int defset_collect(DefSet *s, const GameWorld *w) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (units && count > 0) {
        for (int i = 0; i < count; i++) {
            const Unit *u = &units[i];
            if (u->alive == UNIT_ALIVE_DEAD) continue;
            if (defset_add(s, TAK_DEF_KIND_UNIT, (int32_t)u->def_idx) != 0) return -1;
            int queued = u->prod_queue_len;
            if (queued > UNIT_PROD_QUEUE_MAX) queued = UNIT_PROD_QUEUE_MAX;
            for (int q = 0; q < queued; q++) {
                if (defset_add(s, TAK_DEF_KIND_UNIT,
                               (int32_t)u->prod_queue[q]) != 0) return -1;
            }
            int legs = u->leg_count;
            if (legs > UNIT_MOVE_LEGS_MAX) legs = UNIT_MOVE_LEGS_MAX;
            for (int q = 0; q < legs; q++) {
                if (u->legs[q].kind == UNIT_LEG_BUILD &&
                    defset_add(s, TAK_DEF_KIND_UNIT,
                               (int32_t)u->legs[q].def) != 0) return -1;
            }
            if ((u->build_endless || u->build_held) &&
                defset_add(s, TAK_DEF_KIND_UNIT, (int32_t)u->build_def) != 0)
                return -1;
        }
    }
    if (w && w->features) {
        for (int i = 0; i < w->feature_count; i++) {
            if (defset_add(s, TAK_DEF_KIND_FEATURE,
                           w->features[i].global_idx) != 0) return -1;
        }
    }
    return 0;
}

/* The name a definition is written under. Names travel, indices do
 * not: a loose file install, a mod or a changed data set produces a
 * different registry order. */
static const char *defref_name(const DefRef *r) {
    if (r->kind == TAK_DEF_KIND_UNIT) {
        const UnitDef *d = Units_GetDef(r->index);
        return d ? d->unitname : NULL;
    }
    const FeatureDef *f = Features_GetByIndex(r->index);
    return f ? f->name : NULL;
}

static int defref_hash(const DefRef *r, uint64_t *out) {
    if (r->kind == TAK_DEF_KIND_UNIT) {
        const UnitDef *d = Units_GetDef(r->index);
        if (!d) return -1;
        *out = hash_unit_def(d);
        return 0;
    }
    const FeatureDef *f = Features_GetByIndex(r->index);
    if (!f) return -1;
    *out = hash_feature_def(f);
    return 0;
}

/* ── the open save ────────────────────────────────────────────────── */

struct TAK_SaveGame {
    TAK_SaveReader *reader;
    TAK_SaveInfo    info;
    /* One entry per DEFS record: the index this installation gives
     * that name, and which registry it came from. Filled by
     * check_defs, which has already refused any name that moved. */
    int32_t        *def_index;
    uint8_t        *def_kind;
    uint32_t        def_count;
};

/* The live registry index behind a DEFS ordinal. -1 when the ordinal
 * is out of range or names the other registry. */
static int32_t save_def_index(const TAK_SaveGame *sg, int32_t ordinal,
                              uint8_t kind) {
    if (!sg || !sg->def_index || ordinal < 0 ||
        (uint32_t)ordinal >= sg->def_count) {
        return -1;
    }
    if (sg->def_kind[ordinal] != kind) return -1;
    return sg->def_index[ordinal];
}

/* ── the battle ───────────────────────────────────────────────────
 *
 * Everything the simulation owns, which is exactly what
 * include/tak_sim_hash.h enumerates. Two things are deliberately
 * outside: state a load rebuilds (the occupancy layer, the unit
 * spatial grid, the influence maps, the path plan cache, a COB
 * engine's piece to node table and its host callbacks) and state that
 * is drawing rather than simulation (the selection, the control
 * groups, the draw order, the projectile art and explosion cache
 * slots, the one shot impact sprites). The hash is the line: if it
 * covers a field, the file carries it. */

/* A growable byte buffer for the sections whose length depends on the
 * battle. Every value still goes in at an explicit width. */
typedef struct Buf {
    uint8_t *p;
    size_t   len;
    size_t   cap;
    int      failed;
} Buf;

static uint8_t *buf_claim(Buf *b, size_t n) {
    if (b->failed) return NULL;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->len + n) cap *= 2;
        uint8_t *q = (uint8_t *)tak_realloc(b->p, cap);
        if (!q) { b->failed = 1; return NULL; }
        b->p = q;
        b->cap = cap;
    }
    uint8_t *at = b->p + b->len;
    memset(at, 0, n);
    b->len += n;
    return at;
}

static void buf_free(Buf *b) { tak_free(b->p); b->p = NULL; b->len = b->cap = 0; }

/* A cursor over a section payload that refuses to read past the end. */
typedef struct Cur {
    const uint8_t *p;
    size_t         len;
    size_t         at;
    int            overrun;
} Cur;

static const uint8_t *cur_take(Cur *c, size_t n) {
    if (c->overrun || c->at + n > c->len) { c->overrun = 1; return NULL; }
    const uint8_t *at = c->p + c->at;
    c->at += n;
    return at;
}

/* ── definition references ────────────────────────────────────────── */

/* On the way out, a definition index becomes the ordinal of its DEFS
 * record. On the way back, that ordinal becomes whatever index this
 * installation gives the same name. */
typedef struct DefOrdinals {
    int32_t *unit;
    int      unit_count;
    int32_t *feature;
    int      feature_count;
} DefOrdinals;

static void defords_free(DefOrdinals *o) {
    tak_free(o->unit);
    tak_free(o->feature);
    memset(o, 0, sizeof(*o));
}

static int defords_init(DefOrdinals *o) {
    memset(o, 0, sizeof(*o));
    o->unit_count = Units_GetDefCount();
    o->feature_count = Features_GetCount();
    if (o->unit_count < 0) o->unit_count = 0;
    if (o->feature_count < 0) o->feature_count = 0;
    if (o->unit_count) {
        o->unit = (int32_t *)tak_malloc(sizeof(int32_t) * (size_t)o->unit_count);
        if (!o->unit) return -1;
        for (int i = 0; i < o->unit_count; i++) o->unit[i] = -1;
    }
    if (o->feature_count) {
        o->feature = (int32_t *)tak_malloc(sizeof(int32_t) *
                                           (size_t)o->feature_count);
        if (!o->feature) { defords_free(o); return -1; }
        for (int i = 0; i < o->feature_count; i++) o->feature[i] = -1;
    }
    return 0;
}

static void defords_set(DefOrdinals *o, uint8_t kind, int32_t index,
                        int32_t ordinal) {
    if (kind == TAK_DEF_KIND_UNIT) {
        if (index >= 0 && index < o->unit_count) o->unit[index] = ordinal;
    } else if (index >= 0 && index < o->feature_count) {
        o->feature[index] = ordinal;
    }
}

static int32_t defords_get(const DefOrdinals *o, uint8_t kind, int32_t index) {
    if (kind == TAK_DEF_KIND_UNIT) {
        return (index >= 0 && index < o->unit_count) ? o->unit[index] : -1;
    }
    return (index >= 0 && index < o->feature_count) ? o->feature[index] : -1;
}

/* ── units ────────────────────────────────────────────────────────── */

static void encode_unit(uint8_t *r, const Unit *u, const DefOrdinals *o) {
    memset(r, 0, TAK_UNIT_RECORD_BYTES);
    tak_put_u8(r + U_ALIVE, u->alive);
    tak_put_u32(r + U_STABLE_ID, u->stable_id);
    /* Where it fell is part of the tombstone, because the slot will be
     * reused and unit_forget_slot reads that spot to send a shot still
     * chasing the dead unit somewhere sensible. */
    tak_put_i32(r + U_WORLD_X, u->world_x);
    tak_put_i32(r + U_WORLD_Y, u->world_y);
    /* The rest of a dead slot is whatever it held when the unit died
     * and nothing reads it again. */
    if (u->alive == UNIT_ALIVE_DEAD) return;

    tak_put_f32(r + U_HEADING, u->heading);
    tak_put_f32(r + U_PITCH, u->pitch);
    tak_put_f32(r + U_ROLL, u->roll);
    tak_put_i32(r + U_VELOCITY, u->velocity);
    tak_put_i32(r + U_HEALTH, u->health);
    tak_put_i32(r + U_MAX_HEALTH, u->max_health);
    tak_put_i32(r + U_CMD_X, u->cmd_x);
    tak_put_i32(r + U_CMD_Y, u->cmd_y);
    tak_put_i32(r + U_PATROL_X, u->patrol_x);
    tak_put_i32(r + U_PATROL_Y, u->patrol_y);
    tak_put_i32(r + U_EXPERIENCE, u->experience_pts);
    tak_put_f32(r + U_RECLAIM_ACCUM, u->reclaim_accum);
    tak_put_i32(r + U_RAISE_LEFT, u->raise_left);
    tak_put_i32(r + U_UNLOAD_GX, u->unload_gx);
    tak_put_i32(r + U_UNLOAD_GY, u->unload_gy);
    tak_put_f32(r + U_FLIGHT_ALT, u->flight_alt);
    tak_put_f32(r + U_MANA, u->mana);
    tak_put_f32(r + U_MANA_MAX, u->mana_max);
    tak_put_f32(r + U_BUILD_HP, u->build_hp_accum);
    tak_put_f32(r + U_SUBPIXEL_X, u->subpixel_x);
    tak_put_f32(r + U_SUBPIXEL_Y, u->subpixel_y);
    tak_put_f32(r + U_CUR_SPEED, u->cur_speed_ppt);
    tak_put_i32(r + U_PATH_GOAL_X, u->path_goal_x);
    tak_put_i32(r + U_PATH_GOAL_Y, u->path_goal_y);
    tak_put_i32(r + U_WP_BEST_D2, u->wp_best_d2);
    tak_put_i32(r + U_STALL_PX, u->stall_px);
    tak_put_i32(r + U_STALL_PY, u->stall_py);
    tak_put_i32(r + U_STALL_RT_LEFT, u->stall_route_left);
    tak_put_i32(r + U_STALL_RT_BEST, u->stall_route_best);
    tak_put_i32(r + U_STALL_RT_MARK, u->stall_route_mark);
    tak_put_i32(r + U_STALL_LN_BEST, u->stall_line_best);
    tak_put_i32(r + U_STALL_LN_MARK, u->stall_line_mark);
    tak_put_i32(r + U_STALL_TAIL, u->stall_tail);
    tak_put_i32(r + U_STALL_ORD_X, u->stall_order_x);
    tak_put_i32(r + U_STALL_ORD_Y, u->stall_order_y);
    tak_put_i32(r + U_ROUTE_SEG_X, u->route_seg_x);
    tak_put_i32(r + U_ROUTE_SEG_Y, u->route_seg_y);
    tak_put_i32(r + U_RALLY_X, u->rally_x);
    tak_put_i32(r + U_RALLY_Y, u->rally_y);
    tak_put_i32(r + U_DEF_REF,
                defords_get(o, TAK_DEF_KIND_UNIT, (int32_t)u->def_idx));

    tak_put_i16(r + U_TARGET, u->target);
    tak_put_i16(r + U_CMD_KIND, u->cmd_kind);
    tak_put_i16(r + U_ATTACK_CD, u->attack_cooldown);
    tak_put_u16(r + U_KILLS, u->kills);
    tak_put_i16(r + U_BUILD_TARGET, u->build_target);
    tak_put_i16(r + U_RECLAIM_TX, u->reclaim_tile_x);
    tak_put_i16(r + U_RECLAIM_TY, u->reclaim_tile_y);
    tak_put_i16(r + U_CARRIED_BY, u->carried_by);
    tak_put_i16(r + U_CARGO_COUNT, u->cargo_count);
    tak_put_i16(r + U_CARGO_SIZE, u->cargo_size_used);
    tak_put_i16(r + U_XFER_CARGO, u->xfer_cargo);
    tak_put_u16(r + U_CARRY_SEQ, u->carry_seq);
    tak_put_u16(r + U_CARRY_NEXT, u->carry_next);
    tak_put_i16(r + U_GATE_SCAN_CD, u->gate_scan_cd);
    tak_put_i16(r + U_GATE_HOLD, u->gate_hold);
    tak_put_i16(r + U_OCC_TX, u->occ_tx);
    tak_put_i16(r + U_OCC_TY, u->occ_ty);
    tak_put_i16(r + U_NANO_IDLE, u->nano_idle_ticks);
    tak_put_i16(r + U_BUILD_NEAR, u->build_near_best);
    tak_put_u16(r + U_ATTACK_PCT, u->attack_pct);
    tak_put_u16(r + U_ARMOR_PCT, u->armor_pct);
    tak_put_u8(r + U_BLOCKED_SHOTS, u->blocked_shots);
    tak_put_u32(r + U_BLOCKED_ID, u->blocked_id);
    tak_put_u32(r + U_SKIP_ID, u->skip_id);
    tak_put_u32(r + U_SKIP_UNTIL, u->skip_until);
    tak_put_i32(r + U_SKIP_X, u->skip_x);
    tak_put_i32(r + U_SKIP_Y, u->skip_y);
    tak_put_i32(r + U_SKIP_TX, u->skip_tx);
    tak_put_i32(r + U_SKIP_TY, u->skip_ty);
    for (int w = 0; w < 3; w++) {
        tak_put_u8(r + U_DRAW + (size_t)w * U_DRAW_BYTES,
                   (uint8_t)u->weapon_state[w].draw);
        tak_put_i16(r + U_DRAW + (size_t)w * U_DRAW_BYTES + 1u,
                    (int16_t)(u->weapon_state[w].draw_target + 1));
    }
    tak_put_i32(r + U_BUILD_GX, u->build_gx);
    tak_put_i32(r + U_BUILD_GY, u->build_gy);
    tak_put_u8(r + U_RESEARCH_WAIT, u->research_wait);
    tak_put_u8(r + U_DEATH_BLAST, u->death_blast);
    tak_put_u8(r + U_AIR_CROWD, (uint8_t)u->air_crowd);
    tak_put_u8(r + U_AIR_MODE, u->air_mode);
    tak_put_u8(r + U_AIR_REACH, u->air_reach);
    tak_put_u8(r + U_AIR_CIRCLES, u->air_circles);
    tak_put_u16(r + U_AIR_BEARING, u->air_bearing);
    tak_put_i32(r + U_AIR_X, u->air_x);
    tak_put_i32(r + U_AIR_Y, u->air_y);
    tak_put_i32(r + U_AIR_OX, u->air_ox);
    tak_put_i32(r + U_AIR_OY, u->air_oy);
    tak_put_u8(r + U_AIR_BAND, u->air_band);
    tak_put_u8(r + U_AIR_HOLD, u->air_hold);
    tak_put_u8(r + U_HOVER_STATE, u->hover_state);
    tak_put_u8(r + U_HOVER_WAIT, u->hover_wait);
    tak_put_u8(r + U_HOVER_STEPS, u->hover_steps);
    tak_put_u8(r + U_HOVER_EVENTS, u->hover_events);
    tak_put_i32(r + U_HOVER_X, u->hover_x);
    tak_put_i32(r + U_HOVER_Y, u->hover_y);
    tak_put_u8(r + U_POST_SET, u->post_set);
    tak_put_u16(r + U_POST_LEASH, u->post_leash);
    tak_put_i32(r + U_POST_X, u->post_x);
    tak_put_i32(r + U_POST_Y, u->post_y);
    tak_put_u16(r + U_SELFD_TICKS, u->selfd_ticks);
    tak_put_u32(r + U_HIT_BY, u->hit_by);
    tak_put_u32(r + U_HIT_TICK, u->hit_tick);
    tak_put_u8(r + U_CLOAK, (uint8_t)((u->cloak_want ? 1u : 0u) |
                                      (u->cloaked ? 2u : 0u)));
    tak_put_u16(r + U_CLOAK_WAIT, u->cloak_wait);
    tak_put_u16(r + U_PARALYZED, u->paralyzed_ticks);
    tak_put_u8(r + U_MAGIC_DEATH, u->magic_death);
    tak_put_u8(r + U_DEATH_DONE, u->death_finished);
    tak_put_u8(r + U_MAGIC_FADE, u->magic_death_fade);
    tak_put_u32(r + U_PASS_ID, u->pass_id);
    tak_put_u8(r + U_COURSE_SET, 2);
    tak_put_u16(r + U_COURSE, u->course);
    tak_put_u8(r + U_AIR_FLOOR, u->air_floor);
    tak_put_i32(r + U_WANDER_ANCHOR, u->wander.anchor_x);
    tak_put_i32(r + U_WANDER_ANCHOR + 4u, u->wander.anchor_y);
    tak_put_i32(r + U_WANDER_POINT, u->wander.point_x);
    tak_put_i32(r + U_WANDER_POINT + 4u, u->wander.point_y);
    tak_put_u16(r + U_WANDER_NEXT, u->wander.next);
    tak_put_u8(r + U_WANDER_PHASE, u->wander.phase);
    tak_put_u8(r + U_WANDER_OUT, u->wander.out);
    tak_put_u8(r + U_WANDER_WAIT, u->wander.wait);
    tak_put_u8(r + U_WANDER_WALK, u->wander.walking);
    tak_put_i16(r + U_BUILD_ROLL, u->build_roll);
    tak_put_u16(r + U_HULL_PIN, u->hull_pin);
    tak_put_i32(r + U_HULL_PIN_X, u->hull_pin_x);
    tak_put_i32(r + U_HULL_PIN_Y, u->hull_pin_y);
    for (int s = 0; s < 3; s++)
        tak_put_u32(r + U_SLOT_ID + 4u * (unsigned)s, u->slot_id[s]);
    /* Bits 3-4 hold a held order's facing. */
    tak_put_u8(r + U_BUILD_ENDLESS, (uint8_t)((u->build_endless ? 1u : 0u) |
                                              (u->build_held ? 2u : 0u) |
                                              (u->build_held
                                                   ? (u->build_facing & 3u) << 3
                                                   : 0u)));
    tak_put_u8(r + U_BUILD_TRIES, u->build_tries);
    tak_put_u8(r + U_BUILD_WAIT, u->build_wait);
    tak_put_i16(r + U_BUILD_DEF, (int16_t)(u->build_endless || u->build_held
        ? defords_get(o, TAK_DEF_KIND_UNIT, u->build_def) : 0));
    tak_put_i16(r + U_WP_STALL, u->wp_stall);
    tak_put_i16(r + U_PATH_REPLAN, u->path_replan_cd);
    tak_put_u16(r + U_ROUTE_SERIAL, u->route_serial);
    tak_put_u16(r + U_STALL_TSERIAL, u->stall_tail_serial);
    tak_put_i16(r + U_STALL_TICKS, u->stall_ticks);
    tak_put_i16(r + U_ROUTE_CHECK, u->route_check_cd);
    tak_put_u16(r + U_STILL_TICKS, u->still_ticks);
    for (int i = 0; i < UNIT_SCRIPT_EV_COUNT; i++) {
        tak_put_u16(r + U_SCRIPT_EV + (size_t)i * 2u, u->script_ev[i]);
    }

    tak_put_u8(r + U_PLAYER_ID, u->player_id);
    tak_put_u8(r + U_COLOR_IDX, u->team_color_idx);
    tak_put_u8(r + U_AGGRO, u->aggro_mode);
    tak_put_u8(r + U_WEAPON_SLOT, u->weapon_slot);
    tak_put_u8(r + U_CORPSE_TYPE, u->corpse_type);
    tak_put_u8(r + U_RAISE_MODE, u->raise_mode);
    tak_put_u8(r + U_LOADQ_LEN, u->load_queue_len);
    tak_put_u8(r + U_XFER_TICKS, u->xfer_ticks);
    tak_put_u8(r + U_XFER_WAIT, u->xfer_wait);
    tak_put_u8(r + U_UNLOAD_STAGE, u->unload_stage);
    tak_put_u8(r + U_UNLOAD_DELAY, u->unload_delay);
    tak_put_u8(r + U_UNLOAD_HOLD, u->unload_hold);
    tak_put_u8(r + U_UNLOAD_TRIES, u->unload_tries);
    tak_put_u8(r + U_UNLOAD_RESTS, u->unload_rests);
    tak_put_u8(r + U_UNLOAD_APPR, u->unload_approach);
    tak_put_u8(r + U_UNDER_CONSTR, u->under_construction);
    tak_put_u8(r + U_FACING, u->facing);
    tak_put_u8(r + U_COB_ACT, u->cob_activation);
    tak_put_u8(r + U_COB_STANCE, u->cob_build_stance);
    tak_put_u8(r + U_COB_YARD, u->cob_yard_open);
    tak_put_u8(r + U_COB_BUGGER, u->cob_bugger_off);
    tak_put_u8(r + U_HEAL_FRAC, u->heal_frac_256);
    tak_put_u8(r + U_FLYING, u->flying);
    tak_put_u8(r + U_SFX_OCCUPY, u->sfx_occupy);
    tak_put_u8(r + U_ATTACK_EXPL, u->attack_explicit);
    tak_put_u8(r + U_OCC_ON, u->occ_on);
    tak_put_u8(r + U_OCC_PENDING, u->occ_pending);
    tak_put_u8(r + U_OCC_FX, u->occ_fx);
    tak_put_u8(r + U_OCC_FZ, u->occ_fz);
    tak_put_u8(r + U_PATH_LEN, u->path_len);
    tak_put_u8(r + U_PATH_INDEX, u->path_index);
    tak_put_u8(r + U_PATH_FAILED, u->path_failed);
    tak_put_u8(r + U_PATH_PENDING, u->path_pending);
    tak_put_u8(r + U_PATH_WAIT, u->path_wait);
    tak_put_u8(r + U_BLOCKED_TICKS, u->blocked_ticks);
    tak_put_u8(r + U_STALL_TINDEX, u->stall_tail_index);
    tak_put_u8(r + U_STALL_ESC, u->stall_esc);
    tak_put_u8(r + U_ROUTE_FLAGS, u->route_flags);
    tak_put_u8(r + U_OCC_PARKED, u->occ_parked);
    tak_put_u8(r + U_ANIM_STATE, u->anim_state);
    tak_put_u8(r + U_WALK_THREAD, (uint8_t)u->walk_thread_slot);
    tak_put_u8(r + U_KILLED_THREAD, (uint8_t)u->killed_thread_slot);
    tak_put_u8(r + U_BUILD_THREAD, (uint8_t)u->build_thread_slot);
    tak_put_u8(r + U_MOVE_TIER, (uint8_t)u->move_rate_tier);
    tak_put_u8(r + U_TURN_SIGN, (uint8_t)u->turn_dir_sign);
    tak_put_u8(r + U_PRODQ_LEN, u->prod_queue_len);
    tak_put_u8(r + U_RALLY_SET, u->rally_set);
    tak_put_u8(r + U_HAS_COB, u->cob ? 1 : 0);

    for (int w = 0; w < 3; w++) {
        uint8_t *ws = r + U_WPN + (size_t)w * U_WPN_BYTES;
        const UnitWeaponState *s = &u->weapon_state[w];
        tak_put_i32(ws + U_WPN_COOLDOWN, s->cooldown_ticks);
        tak_put_i32(ws + U_WPN_BURST_T, s->burst_ticks);
        tak_put_i16(ws + U_WPN_BURST_REM, s->burst_remaining);
        tak_put_i16(ws + U_WPN_BURST_TGT, s->burst_target);
        tak_put_i16(ws + U_WPN_AIM_TICKS, s->aim_ticks);
        tak_put_i16(ws + U_WPN_AIM_TGT, s->aim_target);
        tak_put_u8(ws + U_WPN_AIM_SLOT, (uint8_t)s->aim_thread_slot);
        tak_put_u8(ws + U_WPN_AIM_READY, s->aim_ready);
        tak_put_i16(r + U_AIM_HDG + (size_t)w * 2u, s->aim_heading);
    }

    /* The live prefix only: past the length both queues hold whatever
     * a longer one left there. */
    int loads = u->load_queue_len;
    if (loads > UNIT_LOAD_QUEUE_MAX) loads = UNIT_LOAD_QUEUE_MAX;
    for (int i = 0; i < loads; i++) {
        tak_put_i16(r + U_LOAD_QUEUE + (size_t)i * 2u, u->load_queue[i]);
    }
    /* The one place a definition index appears outside Unit.def_idx.
     * A queue written as raw indices builds someone else on a
     * different installation. */
    int queued = u->prod_queue_len;
    if (queued > UNIT_PROD_QUEUE_MAX) queued = UNIT_PROD_QUEUE_MAX;
    for (int i = 0; i < queued; i++) {
        int32_t ord = defords_get(o, TAK_DEF_KIND_UNIT,
                                  (int32_t)u->prod_queue[i]);
        tak_put_i16(r + U_PROD_QUEUE + (size_t)i * 2u, (int16_t)ord);
    }

    tak_put_i32(r + U_FOG_X, u->fog_x);
    tak_put_i32(r + U_FOG_Y, u->fog_y);
    tak_put_i16(r + U_FOG_SIGHT, u->fog_sight);
    tak_put_u8(r + U_FOG_LIT, u->fog_lit);

    tak_put_u32(r + U_MOVE_GROUP, u->move_group);
    tak_put_u8(r + U_MOVE_PACED, u->move_paced);
    tak_put_u16(r + U_FACE_HEADING, u->face_heading);
    tak_put_u8(r + U_FACE_MODE, u->face_mode);
    int legs = u->leg_count;
    if (legs > UNIT_MOVE_LEGS_MAX) legs = UNIT_MOVE_LEGS_MAX;
    tak_put_u8(r + U_LEG_COUNT, (uint8_t)legs);
    for (int i = 0; i < legs; i++) {
        uint8_t *l = r + unit_leg_off(i);
        tak_put_i32(l + U_LEG_X, u->legs[i].x);
        tak_put_i32(l + U_LEG_Y, u->legs[i].y);
        tak_put_u32(l + U_LEG_GROUP, u->legs[i].group);
        tak_put_u16(l + U_LEG_HEADING, u->legs[i].heading);
        tak_put_u8(l + U_LEG_FACE, u->legs[i].face);
        tak_put_u8(l + U_LEG_PACED, u->legs[i].paced);
        tak_put_u8(l + U_LEG_KIND, u->legs[i].kind);
        tak_put_u8(l + U_LEG_FACING, u->legs[i].facing);
        int32_t ord = u->legs[i].kind == UNIT_LEG_BUILD
                    ? defords_get(o, TAK_DEF_KIND_UNIT, u->legs[i].def) : 0;
        tak_put_i16(l + U_LEG_DEF, (int16_t)ord);
        tak_put_u32(l + U_LEG_TARGET, u->legs[i].target);
    }
    uint32_t endless_legs = 0;
    for (int i = 0; i < legs; i++)
        if (u->legs[i].endless) endless_legs |= 1u << i;
    tak_put_u16(r + U_LEG_ENDLESS, (uint16_t)endless_legs);
    tak_put_u16(r + U_LEG_ENDLESS_HI, (uint16_t)(endless_legs >> 16));
    for (int i = 0; i < queued; i++)
        tak_put_u16(r + U_PROD_MORE + (size_t)i * 2u, u->prod_more[i]);
    tak_put_u8(r + U_PROD_WAIT, u->prod_wait);
}

/* The record this build reads, taken from a file whose record may be
 * shorter or longer. Short reads zero the tail, long ones step over
 * the rest: that tolerance is what keeps an appended field from
 * refusing an older save. */
static void take_record(uint8_t *dst, size_t dst_bytes, const uint8_t *src,
                        uint16_t stored) {
    memset(dst, 0, dst_bytes);
    size_t n = stored < dst_bytes ? (size_t)stored : dst_bytes;
    memcpy(dst, src, n);
}

static int decode_unit(Unit *u, const uint8_t *r, const TAK_SaveGame *sg,
                       char *err, size_t err_cap) {
    memset(u, 0, sizeof(*u));
    u->alive = tak_get_u8(r + U_ALIVE);
    u->stable_id = tak_get_u32(r + U_STABLE_ID);
    u->world_x = tak_get_i32(r + U_WORLD_X);
    u->world_y = tak_get_i32(r + U_WORLD_Y);
    if (u->alive == UNIT_ALIVE_DEAD) return 0;

    int32_t def_ref = tak_get_i32(r + U_DEF_REF);
    int32_t def_idx = save_def_index(sg, def_ref, TAK_DEF_KIND_UNIT);
    if (def_idx < 0) {
        set_err(err, err_cap,
                "This save holds a unit whose definition it does not name.");
        return -1;
    }
    u->def_idx = (uint16_t)def_idx;

    u->heading = tak_get_f32(r + U_HEADING);
    u->pitch = tak_get_f32(r + U_PITCH);
    u->roll = tak_get_f32(r + U_ROLL);
    u->velocity = tak_get_i32(r + U_VELOCITY);
    u->health = tak_get_i32(r + U_HEALTH);
    u->max_health = tak_get_i32(r + U_MAX_HEALTH);
    u->cmd_x = tak_get_i32(r + U_CMD_X);
    u->cmd_y = tak_get_i32(r + U_CMD_Y);
    u->patrol_x = tak_get_i32(r + U_PATROL_X);
    u->patrol_y = tak_get_i32(r + U_PATROL_Y);
    u->experience_pts = tak_get_i32(r + U_EXPERIENCE);
    u->reclaim_accum = tak_get_f32(r + U_RECLAIM_ACCUM);
    u->raise_left = tak_get_i32(r + U_RAISE_LEFT);
    u->unload_gx = tak_get_i32(r + U_UNLOAD_GX);
    u->unload_gy = tak_get_i32(r + U_UNLOAD_GY);
    u->flight_alt = tak_get_f32(r + U_FLIGHT_ALT);
    u->mana = tak_get_f32(r + U_MANA);
    u->mana_max = tak_get_f32(r + U_MANA_MAX);
    u->build_hp_accum = tak_get_f32(r + U_BUILD_HP);
    u->subpixel_x = tak_get_f32(r + U_SUBPIXEL_X);
    u->subpixel_y = tak_get_f32(r + U_SUBPIXEL_Y);
    u->cur_speed_ppt = tak_get_f32(r + U_CUR_SPEED);
    u->path_goal_x = tak_get_i32(r + U_PATH_GOAL_X);
    u->path_goal_y = tak_get_i32(r + U_PATH_GOAL_Y);
    u->wp_best_d2 = tak_get_i32(r + U_WP_BEST_D2);
    u->stall_px = tak_get_i32(r + U_STALL_PX);
    u->stall_py = tak_get_i32(r + U_STALL_PY);
    u->stall_route_left = tak_get_i32(r + U_STALL_RT_LEFT);
    u->stall_route_best = tak_get_i32(r + U_STALL_RT_BEST);
    u->stall_route_mark = tak_get_i32(r + U_STALL_RT_MARK);
    u->stall_line_best = tak_get_i32(r + U_STALL_LN_BEST);
    u->stall_line_mark = tak_get_i32(r + U_STALL_LN_MARK);
    u->stall_tail = tak_get_i32(r + U_STALL_TAIL);
    u->stall_order_x = tak_get_i32(r + U_STALL_ORD_X);
    u->stall_order_y = tak_get_i32(r + U_STALL_ORD_Y);
    u->route_seg_x = tak_get_i32(r + U_ROUTE_SEG_X);
    u->route_seg_y = tak_get_i32(r + U_ROUTE_SEG_Y);
    u->rally_x = tak_get_i32(r + U_RALLY_X);
    u->rally_y = tak_get_i32(r + U_RALLY_Y);

    u->target = tak_get_i16(r + U_TARGET);
    u->cmd_kind = tak_get_i16(r + U_CMD_KIND);
    u->attack_cooldown = tak_get_i16(r + U_ATTACK_CD);
    u->kills = tak_get_u16(r + U_KILLS);
    u->build_target = tak_get_i16(r + U_BUILD_TARGET);
    u->reclaim_tile_x = tak_get_i16(r + U_RECLAIM_TX);
    u->reclaim_tile_y = tak_get_i16(r + U_RECLAIM_TY);
    u->carried_by = tak_get_i16(r + U_CARRIED_BY);
    u->cargo_count = tak_get_i16(r + U_CARGO_COUNT);
    u->cargo_size_used = tak_get_i16(r + U_CARGO_SIZE);
    u->xfer_cargo = tak_get_i16(r + U_XFER_CARGO);
    u->carry_seq = tak_get_u16(r + U_CARRY_SEQ);
    u->carry_next = tak_get_u16(r + U_CARRY_NEXT);
    u->gate_scan_cd = tak_get_i16(r + U_GATE_SCAN_CD);
    u->gate_hold = tak_get_i16(r + U_GATE_HOLD);
    u->occ_tx = tak_get_i16(r + U_OCC_TX);
    u->occ_ty = tak_get_i16(r + U_OCC_TY);
    u->nano_idle_ticks = tak_get_i16(r + U_NANO_IDLE);
    u->build_near_best = tak_get_i16(r + U_BUILD_NEAR);
    u->attack_pct = tak_get_u16(r + U_ATTACK_PCT);
    u->armor_pct = tak_get_u16(r + U_ARMOR_PCT);
    u->blocked_shots = tak_get_u8(r + U_BLOCKED_SHOTS);
    u->blocked_id = tak_get_u32(r + U_BLOCKED_ID);
    u->skip_id = tak_get_u32(r + U_SKIP_ID);
    u->skip_until = tak_get_u32(r + U_SKIP_UNTIL);
    u->skip_x = tak_get_i32(r + U_SKIP_X);
    u->skip_y = tak_get_i32(r + U_SKIP_Y);
    u->skip_tx = tak_get_i32(r + U_SKIP_TX);
    u->skip_ty = tak_get_i32(r + U_SKIP_TY);
    for (int w = 0; w < 3; w++) {
        u->weapon_state[w].draw =
            (int8_t)tak_get_u8(r + U_DRAW + (size_t)w * U_DRAW_BYTES);
        u->weapon_state[w].draw_target = (int16_t)(
            tak_get_i16(r + U_DRAW + (size_t)w * U_DRAW_BYTES + 1u) - 1);
    }
    u->build_gx = tak_get_i32(r + U_BUILD_GX);
    u->build_gy = tak_get_i32(r + U_BUILD_GY);
    u->research_wait = tak_get_u8(r + U_RESEARCH_WAIT);
    u->death_blast = tak_get_u8(r + U_DEATH_BLAST);
    u->air_crowd = (int8_t)tak_get_u8(r + U_AIR_CROWD);
    u->air_mode = tak_get_u8(r + U_AIR_MODE);
    u->air_reach = tak_get_u8(r + U_AIR_REACH);
    u->air_circles = tak_get_u8(r + U_AIR_CIRCLES);
    u->air_bearing = tak_get_u16(r + U_AIR_BEARING);
    u->air_x = tak_get_i32(r + U_AIR_X);
    u->air_y = tak_get_i32(r + U_AIR_Y);
    u->air_ox = tak_get_i32(r + U_AIR_OX);
    u->air_oy = tak_get_i32(r + U_AIR_OY);
    u->air_band = tak_get_u8(r + U_AIR_BAND);
    u->air_hold = tak_get_u8(r + U_AIR_HOLD);
    u->hover_state = tak_get_u8(r + U_HOVER_STATE);
    u->hover_wait = tak_get_u8(r + U_HOVER_WAIT);
    u->hover_steps = tak_get_u8(r + U_HOVER_STEPS);
    u->hover_events = tak_get_u8(r + U_HOVER_EVENTS);
    u->hover_x = tak_get_i32(r + U_HOVER_X);
    u->hover_y = tak_get_i32(r + U_HOVER_Y);
    u->post_set = tak_get_u8(r + U_POST_SET);
    u->post_leash = tak_get_u16(r + U_POST_LEASH);
    u->post_x = tak_get_i32(r + U_POST_X);
    u->post_y = tak_get_i32(r + U_POST_Y);
    u->selfd_ticks = tak_get_u16(r + U_SELFD_TICKS);
    u->hit_by = tak_get_u32(r + U_HIT_BY);
    u->hit_tick = tak_get_u32(r + U_HIT_TICK);
    uint8_t cloak = tak_get_u8(r + U_CLOAK);
    u->cloak_want = (cloak & 1u) ? 1 : 0;
    u->cloaked = (cloak & 2u) ? 1 : 0;
    u->cloak_wait = tak_get_u16(r + U_CLOAK_WAIT);
    u->paralyzed_ticks = tak_get_u16(r + U_PARALYZED);
    u->magic_death = tak_get_u8(r + U_MAGIC_DEATH);
    u->death_finished = tak_get_u8(r + U_DEATH_DONE);
    u->magic_death_fade = tak_get_u8(r + U_MAGIC_FADE);
    u->pass_id = tak_get_u32(r + U_PASS_ID);
    u->course = tak_get_u8(r + U_COURSE_SET) == 2
              ? tak_get_u16(r + U_COURSE)
              : (uint16_t)(int32_t)(u->heading * (65536.0f / 6.2831853f));
    u->air_floor = tak_get_u8(r + U_AIR_FLOOR);
    u->wander.anchor_x = tak_get_i32(r + U_WANDER_ANCHOR);
    u->wander.anchor_y = tak_get_i32(r + U_WANDER_ANCHOR + 4u);
    u->wander.point_x = tak_get_i32(r + U_WANDER_POINT);
    u->wander.point_y = tak_get_i32(r + U_WANDER_POINT + 4u);
    u->wander.next = tak_get_u16(r + U_WANDER_NEXT);
    u->wander.phase = tak_get_u8(r + U_WANDER_PHASE);
    u->wander.out = tak_get_u8(r + U_WANDER_OUT);
    u->wander.wait = tak_get_u8(r + U_WANDER_WAIT);
    u->wander.walking = tak_get_u8(r + U_WANDER_WALK);
    u->hull_pin = tak_get_u16(r + U_HULL_PIN);
    u->hull_pin_x = tak_get_i32(r + U_HULL_PIN_X);
    u->hull_pin_y = tak_get_i32(r + U_HULL_PIN_Y);
    for (int s = 0; s < 3; s++)
        u->slot_id[s] = tak_get_u32(r + U_SLOT_ID + 4u * (unsigned)s);
    uint8_t summons = tak_get_u8(r + U_BUILD_ENDLESS);
    u->build_endless = (summons & 1u) ? 1 : 0;
    u->build_held = (summons & 2u) ? 1 : 0;
    u->build_facing = u->build_held ? (uint8_t)((summons >> 3) & 3u) : 0;
    u->build_tries = tak_get_u8(r + U_BUILD_TRIES);
    u->build_wait = tak_get_u8(r + U_BUILD_WAIT);
    u->build_def = 0;
    if (u->build_endless || u->build_held) {
        int32_t idx = save_def_index(sg, tak_get_i16(r + U_BUILD_DEF),
                                     TAK_DEF_KIND_UNIT);
        if (idx < 0) {
            set_err(err, err_cap,
                    "This save holds a summons naming a unit it does not "
                    "carry.");
            return -1;
        }
        u->build_def = (int16_t)idx;
    }
    /* A zero is a record from before the scales, which is the unit as
     * authored. */
    if (u->attack_pct == 0) u->attack_pct = 100;
    if (u->armor_pct == 0) u->armor_pct = 100;
    u->wp_stall = tak_get_i16(r + U_WP_STALL);
    u->path_replan_cd = tak_get_i16(r + U_PATH_REPLAN);
    u->route_serial = tak_get_u16(r + U_ROUTE_SERIAL);
    u->stall_tail_serial = tak_get_u16(r + U_STALL_TSERIAL);
    u->stall_ticks = tak_get_i16(r + U_STALL_TICKS);
    u->route_check_cd = tak_get_i16(r + U_ROUTE_CHECK);
    u->still_ticks = tak_get_u16(r + U_STILL_TICKS);
    for (int i = 0; i < UNIT_SCRIPT_EV_COUNT; i++) {
        u->script_ev[i] = tak_get_u16(r + U_SCRIPT_EV + (size_t)i * 2u);
    }

    u->player_id = tak_get_u8(r + U_PLAYER_ID);
    u->team_color_idx = tak_get_u8(r + U_COLOR_IDX);
    u->aggro_mode = tak_get_u8(r + U_AGGRO);
    u->weapon_slot = tak_get_u8(r + U_WEAPON_SLOT);
    u->corpse_type = tak_get_u8(r + U_CORPSE_TYPE);
    u->raise_mode = tak_get_u8(r + U_RAISE_MODE);
    u->load_queue_len = tak_get_u8(r + U_LOADQ_LEN);
    u->xfer_ticks = tak_get_u8(r + U_XFER_TICKS);
    u->xfer_wait = tak_get_u8(r + U_XFER_WAIT);
    u->unload_stage = tak_get_u8(r + U_UNLOAD_STAGE);
    u->unload_delay = tak_get_u8(r + U_UNLOAD_DELAY);
    u->unload_hold = tak_get_u8(r + U_UNLOAD_HOLD);
    u->unload_tries = tak_get_u8(r + U_UNLOAD_TRIES);
    u->unload_rests = tak_get_u8(r + U_UNLOAD_RESTS);
    u->unload_approach = tak_get_u8(r + U_UNLOAD_APPR);
    u->under_construction = tak_get_u8(r + U_UNDER_CONSTR);
    /* Only a building stands turned, whatever the file says. */
    u->facing = UnitDef_CanTurn(Units_GetDef(u->def_idx))
              ? (uint8_t)(tak_get_u8(r + U_FACING) & 3u) : 0;
    /* Nor does a mover keep a roll. */
    {
        const UnitDef *rd = Units_GetDef(u->def_idx);
        u->build_roll = (rd && rd->max_velocity > 0.0f)
                      ? 0 : tak_get_i16(r + U_BUILD_ROLL);
    }
    u->cob_activation = tak_get_u8(r + U_COB_ACT);
    u->cob_build_stance = tak_get_u8(r + U_COB_STANCE);
    u->cob_yard_open = tak_get_u8(r + U_COB_YARD);
    u->cob_bugger_off = tak_get_u8(r + U_COB_BUGGER);
    u->heal_frac_256 = tak_get_u8(r + U_HEAL_FRAC);
    u->flying = tak_get_u8(r + U_FLYING);
    u->sfx_occupy = tak_get_u8(r + U_SFX_OCCUPY);
    u->attack_explicit = tak_get_u8(r + U_ATTACK_EXPL);
    u->occ_on = tak_get_u8(r + U_OCC_ON);
    u->occ_pending = tak_get_u8(r + U_OCC_PENDING);
    u->occ_fx = tak_get_u8(r + U_OCC_FX);
    u->occ_fz = tak_get_u8(r + U_OCC_FZ);
    u->path_len = tak_get_u8(r + U_PATH_LEN);
    u->path_index = tak_get_u8(r + U_PATH_INDEX);
    u->path_failed = tak_get_u8(r + U_PATH_FAILED);
    u->path_pending = tak_get_u8(r + U_PATH_PENDING);
    u->path_wait = tak_get_u8(r + U_PATH_WAIT);
    u->blocked_ticks = tak_get_u8(r + U_BLOCKED_TICKS);
    u->stall_tail_index = tak_get_u8(r + U_STALL_TINDEX);
    u->stall_esc = tak_get_u8(r + U_STALL_ESC);
    u->route_flags = tak_get_u8(r + U_ROUTE_FLAGS);
    u->occ_parked = tak_get_u8(r + U_OCC_PARKED);
    u->anim_state = tak_get_u8(r + U_ANIM_STATE);
    u->walk_thread_slot = (int8_t)tak_get_u8(r + U_WALK_THREAD);
    u->killed_thread_slot = (int8_t)tak_get_u8(r + U_KILLED_THREAD);
    u->build_thread_slot = (int8_t)tak_get_u8(r + U_BUILD_THREAD);
    u->move_rate_tier = (int8_t)tak_get_u8(r + U_MOVE_TIER);
    u->turn_dir_sign = (int8_t)tak_get_u8(r + U_TURN_SIGN);
    u->prod_queue_len = tak_get_u8(r + U_PRODQ_LEN);
    u->rally_set = tak_get_u8(r + U_RALLY_SET);

    for (int w = 0; w < 3; w++) {
        const uint8_t *ws = r + U_WPN + (size_t)w * U_WPN_BYTES;
        UnitWeaponState *s = &u->weapon_state[w];
        s->cooldown_ticks = tak_get_i32(ws + U_WPN_COOLDOWN);
        s->burst_ticks = tak_get_i32(ws + U_WPN_BURST_T);
        s->burst_remaining = tak_get_i16(ws + U_WPN_BURST_REM);
        s->burst_target = tak_get_i16(ws + U_WPN_BURST_TGT);
        s->aim_ticks = tak_get_i16(ws + U_WPN_AIM_TICKS);
        s->aim_target = tak_get_i16(ws + U_WPN_AIM_TGT);
        s->aim_thread_slot = (int8_t)tak_get_u8(ws + U_WPN_AIM_SLOT);
        s->aim_ready = tak_get_u8(ws + U_WPN_AIM_READY);
        s->aim_heading = tak_get_i16(r + U_AIM_HDG + (size_t)w * 2u);
    }

    if (u->load_queue_len > UNIT_LOAD_QUEUE_MAX) {
        u->load_queue_len = UNIT_LOAD_QUEUE_MAX;
    }
    for (int i = 0; i < u->load_queue_len; i++) {
        u->load_queue[i] = tak_get_i16(r + U_LOAD_QUEUE + (size_t)i * 2u);
    }
    if (u->prod_queue_len > UNIT_PROD_QUEUE_MAX) {
        u->prod_queue_len = UNIT_PROD_QUEUE_MAX;
    }
    for (int i = 0; i < u->prod_queue_len; i++) {
        int32_t ord = tak_get_i16(r + U_PROD_QUEUE + (size_t)i * 2u);
        int32_t idx = save_def_index(sg, ord, TAK_DEF_KIND_UNIT);
        if (idx < 0) {
            set_err(err, err_cap,
                    "This save holds a build queue naming a unit it does "
                    "not carry.");
            return -1;
        }
        u->prod_queue[i] = (int16_t)idx;
    }

    u->fog_x = tak_get_i32(r + U_FOG_X);
    u->fog_y = tak_get_i32(r + U_FOG_Y);
    u->fog_sight = tak_get_i16(r + U_FOG_SIGHT);
    u->fog_lit = tak_get_u8(r + U_FOG_LIT);

    u->move_group = tak_get_u32(r + U_MOVE_GROUP);
    u->move_paced = tak_get_u8(r + U_MOVE_PACED) ? 1 : 0;
    u->face_heading = tak_get_u16(r + U_FACE_HEADING);
    u->face_mode = tak_get_u8(r + U_FACE_MODE);
    if (u->face_mode > UNIT_FACE_HOLD) u->face_mode = UNIT_FACE_NONE;
    u->leg_count = tak_get_u8(r + U_LEG_COUNT);
    if (u->leg_count > UNIT_MOVE_LEGS_MAX) u->leg_count = UNIT_MOVE_LEGS_MAX;
    memset(u->legs, 0, sizeof u->legs);
    for (int i = 0; i < u->leg_count; i++) {
        const uint8_t *l = r + unit_leg_off(i);
        u->legs[i].x = tak_get_i32(l + U_LEG_X);
        u->legs[i].y = tak_get_i32(l + U_LEG_Y);
        u->legs[i].group = tak_get_u32(l + U_LEG_GROUP);
        u->legs[i].heading = tak_get_u16(l + U_LEG_HEADING);
        u->legs[i].face = tak_get_u8(l + U_LEG_FACE) ? 1 : 0;
        u->legs[i].paced = tak_get_u8(l + U_LEG_PACED) ? 1 : 0;
        u->legs[i].kind = tak_get_u8(l + U_LEG_KIND);
        u->legs[i].facing = tak_get_u8(l + U_LEG_FACING) & 3u;
        u->legs[i].target = tak_get_u32(l + U_LEG_TARGET);
        if (u->legs[i].kind >= UNIT_LEG_KINDS) u->legs[i].kind = UNIT_LEG_MOVE;
        if (u->legs[i].kind == UNIT_LEG_BUILD) {
            int32_t idx = save_def_index(sg, tak_get_i16(l + U_LEG_DEF),
                                         TAK_DEF_KIND_UNIT);
            if (idx < 0) {
                set_err(err, err_cap,
                        "This save holds a queued building naming a unit it "
                        "does not carry.");
                return -1;
            }
            u->legs[i].def = (int16_t)idx;
        }
    }
    uint32_t endless_legs = (uint32_t)tak_get_u16(r + U_LEG_ENDLESS) |
                            (uint32_t)tak_get_u16(r + U_LEG_ENDLESS_HI) << 16;
    for (int i = 0; i < u->leg_count; i++)
        u->legs[i].endless = u->legs[i].kind == UNIT_LEG_BUILD
                           ? (uint8_t)((endless_legs >> i) & 1u) : 0;
    for (int i = 0; i < u->prod_queue_len; i++)
        u->prod_more[i] = tak_get_u16(r + U_PROD_MORE + (size_t)i * 2u);
    u->prod_wait = tak_get_u8(r + U_PROD_WAIT);
    return 0;
}

/* ── unit paths ───────────────────────────────────────────────────── */

/* The live prefix of every route, in its own section: the dead tail of
 * a path is whatever a longer previous plan left there, and a fixed
 * record would carry ninety six waypoints for a unit walking three. */
static void encode_paths(Buf *b, const Unit *units, int count) {
    /* The count is patched in at the end, and every claim after this
     * one may move the buffer, so the slot is kept as an offset. */
    size_t head = b->len;
    if (!buf_claim(b, 4)) return;
    uint32_t written = 0;
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive == UNIT_ALIVE_DEAD) continue;
        int len = u->path_len;
        if (len > UNIT_PATH_MAX_WAYPOINTS) len = UNIT_PATH_MAX_WAYPOINTS;
        if (len <= 0) continue;
        uint8_t *e = buf_claim(b, 4 + (size_t)len * 8u);
        if (!e) return;
        tak_put_u16(e + 0, (uint16_t)i);
        tak_put_u8(e + 2, (uint8_t)len);
        for (int k = 0; k < len; k++) {
            tak_put_i32(e + 4 + (size_t)k * 8u, u->path_x[k]);
            tak_put_i32(e + 8 + (size_t)k * 8u, u->path_y[k]);
        }
        written++;
    }
    if (!b->failed) tak_put_u32(b->p + head, written);
}

static int apply_paths(Cur *c, int slot_count, char *err, size_t err_cap) {
    const uint8_t *head = cur_take(c, 4);
    if (!head) {
        set_err(err, err_cap, "This save has a damaged route list.");
        return -1;
    }
    uint32_t n = tak_get_u32(head);
    for (uint32_t e = 0; e < n; e++) {
        const uint8_t *h = cur_take(c, 4);
        if (!h) {
            set_err(err, err_cap, "This save has a damaged route list.");
            return -1;
        }
        int slot = (int)tak_get_u16(h + 0);
        int len = (int)tak_get_u8(h + 2);
        const uint8_t *pts = cur_take(c, (size_t)len * 8u);
        if (!pts || len > UNIT_PATH_MAX_WAYPOINTS || slot < 0 ||
            slot >= slot_count) {
            set_err(err, err_cap, "This save has a damaged route list.");
            return -1;
        }
        Unit *u = Units_LoadSlot(slot);
        if (!u) continue;
        for (int k = 0; k < len; k++) {
            u->path_x[k] = tak_get_i32(pts + (size_t)k * 8u);
            u->path_y[k] = tak_get_i32(pts + 4 + (size_t)k * 8u);
        }
    }
    return 0;
}

/* ── unit scripts ─────────────────────────────────────────────────── */

/* Pieces, per instance statics and all sixteen thread slots, dead ones
 * included: src/render/units.c reads a weapon aim result off a slot
 * Cob_IsThreadAlive has already called dead, so a zeroed dead slot
 * makes a unit whose script said hold fire shoot instead. The program
 * counter is a word index into the shared script, which is why the
 * definition fingerprint has to hold for the file to mean anything. */
static void encode_cob(Buf *b, const Unit *units, int count) {
    size_t head = b->len;
    if (!buf_claim(b, 4)) return;
    uint32_t written = 0;
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive == UNIT_ALIVE_DEAD || !u->cob) continue;
        const CobEngine *e = u->cob;
        int pieces = e->piece_count > 0 ? e->piece_count : 0;
        uint32_t statics = e->script ? e->script->num_static_vars : 0u;
        if (!e->pieces) pieces = 0;
        if (!e->static_vars) statics = 0;
        uint8_t *h = buf_claim(b, 8);
        if (!h) return;
        tak_put_u16(h + 0, (uint16_t)i);
        tak_put_u16(h + 2, (uint16_t)pieces);
        tak_put_u32(h + 4, statics);

        for (int k = 0; k < pieces; k++) {
            uint8_t *pb = buf_claim(b, TAK_COB_PIECE_BYTES);
            if (!pb) return;
            const CobPiece *pc = &e->pieces[k];
            for (int a = 0; a < 3; a++) {
                size_t o = (size_t)a * 4u;
                tak_put_i32(pb + CP_ROT + o, pc->rot[a]);
                tak_put_i32(pb + CP_ROT_TARGET + o, pc->rot_target[a]);
                tak_put_i32(pb + CP_ROT_SPEED + o, pc->rot_speed[a]);
                tak_put_i32(pb + CP_SPIN_SPEED + o, pc->spin_speed[a]);
                tak_put_i32(pb + CP_SPIN_ACCEL + o, pc->spin_accel[a]);
                tak_put_i32(pb + CP_POS + o, pc->pos[a]);
                tak_put_i32(pb + CP_POS_TARGET + o, pc->pos_target[a]);
                tak_put_i32(pb + CP_POS_SPEED + o, pc->pos_speed[a]);
            }
            tak_put_u8(pb + CP_HIDDEN, pc->hidden);
            tak_put_u8(pb + CP_EXPLODED, pc->exploded);
            tak_put_u8(pb + CP_SHADOW_OFF, pc->shadow_off);
            tak_put_u8(pb + CP_SHADE_OFF, pc->shade_off);
        }
        for (uint32_t k = 0; k < statics; k++) {
            uint8_t *sv = buf_claim(b, 4);
            if (!sv) return;
            tak_put_i32(sv, e->static_vars[k]);
        }
        for (int t = 0; t < COB_THREADS_PER_UNIT; t++) {
            const CobThread *th = &e->threads[t];
            int depth = th->sp;
            if (depth < 0) depth = 0;
            if (depth > COB_THREAD_STACK_DEPTH) depth = COB_THREAD_STACK_DEPTH;
            /* The whole stack, not the live prefix. A COB local is a
             * stack slot POP-VAR writes by index with no relation to
             * the stack pointer, and a finished thread's slots are
             * read with no bound at all: that is how Killed hands back
             * the corpse it asked for (legacy:227142). */
            uint8_t *tb = buf_claim(b, TAK_COB_THREAD_BYTES +
                                       COB_THREAD_STACK_DEPTH * 4u);
            if (!tb) return;
            tak_put_u32(tb + CT_PC, th->pc);
            tak_put_i32(tb + CT_SLEEP, th->sleep_remaining);
            tak_put_i32(tb + CT_RETURN_VAL, th->return_value);
            tak_put_u32(tb + CT_SIGNAL_MASK, th->signal_mask);
            tak_put_i16(tb + CT_WAIT_PIECE, th->wait_piece);
            tak_put_u8(tb + CT_WAIT_CHILD, (uint8_t)th->wait_child);
            tak_put_u8(tb + CT_WAIT_AXIS, th->wait_axis);
            tak_put_u8(tb + CT_WAIT_KIND, th->wait_kind);
            tak_put_u8(tb + CT_SP, (uint8_t)depth);
            tak_put_u8(tb + CT_ALIVE, th->alive);
            tak_put_u8(tb + CT_HAS_RETURN, th->has_return_value);
            for (int k = 0; k < COB_THREAD_STACK_DEPTH; k++) {
                tak_put_i32(tb + TAK_COB_THREAD_BYTES + (size_t)k * 4u,
                            th->stack[k]);
            }
        }
        written++;
    }
    if (!b->failed) tak_put_u32(b->p + head, written);
}

static int apply_cob(Cur *c, int slot_count, char *err, size_t err_cap) {
    const uint8_t *head = cur_take(c, 4);
    if (!head) {
        set_err(err, err_cap, "This save has damaged script state.");
        return -1;
    }
    uint32_t n = tak_get_u32(head);
    for (uint32_t e = 0; e < n; e++) {
        const uint8_t *h = cur_take(c, 8);
        if (!h) {
            set_err(err, err_cap, "This save has damaged script state.");
            return -1;
        }
        int slot = (int)tak_get_u16(h + 0);
        int pieces = (int)tak_get_u16(h + 2);
        uint32_t statics = tak_get_u32(h + 4);
        Unit *u = (slot >= 0 && slot < slot_count) ? Units_LoadSlot(slot) : NULL;
        if (!u) {
            set_err(err, err_cap, "This save has damaged script state.");
            return -1;
        }
        CobEngine *eng = u->cob;

        for (int k = 0; k < pieces; k++) {
            const uint8_t *pb = cur_take(c, TAK_COB_PIECE_BYTES);
            if (!pb) {
                set_err(err, err_cap, "This save has damaged script state.");
                return -1;
            }
            if (!eng || !eng->pieces || k >= eng->piece_count) continue;
            CobPiece *pc = &eng->pieces[k];
            for (int a = 0; a < 3; a++) {
                size_t o = (size_t)a * 4u;
                pc->rot[a] = tak_get_i32(pb + CP_ROT + o);
                pc->rot_target[a] = tak_get_i32(pb + CP_ROT_TARGET + o);
                pc->rot_speed[a] = tak_get_i32(pb + CP_ROT_SPEED + o);
                pc->spin_speed[a] = tak_get_i32(pb + CP_SPIN_SPEED + o);
                pc->spin_accel[a] = tak_get_i32(pb + CP_SPIN_ACCEL + o);
                pc->pos[a] = tak_get_i32(pb + CP_POS + o);
                pc->pos_target[a] = tak_get_i32(pb + CP_POS_TARGET + o);
                pc->pos_speed[a] = tak_get_i32(pb + CP_POS_SPEED + o);
            }
            pc->hidden = tak_get_u8(pb + CP_HIDDEN);
            pc->exploded = tak_get_u8(pb + CP_EXPLODED);
            pc->shadow_off = tak_get_u8(pb + CP_SHADOW_OFF);
            pc->shade_off = tak_get_u8(pb + CP_SHADE_OFF);
        }
        /* The piece array is sized by the mesh, and the definition
         * fingerprint leaves art out on purpose so a re-skin does not
         * refuse a save. A re-skin with a different node count is the
         * one case that has to be caught here. */
        if (eng && pieces != eng->piece_count) {
            const UnitDef *d = Units_GetDef(u->def_idx);
            set_err(err, err_cap,
                    "The model for \"%s\" has a different number of pieces "
                    "than when this save was written.",
                    d && d->unitname[0] ? d->unitname : "a unit");
            return -1;
        }
        for (uint32_t k = 0; k < statics; k++) {
            const uint8_t *sv = cur_take(c, 4);
            if (!sv) {
                set_err(err, err_cap, "This save has damaged script state.");
                return -1;
            }
            if (eng && eng->static_vars && eng->script &&
                k < eng->script->num_static_vars) {
                eng->static_vars[k] = tak_get_i32(sv);
            }
        }
        for (int t = 0; t < COB_THREADS_PER_UNIT; t++) {
            const uint8_t *tb = cur_take(c, TAK_COB_THREAD_BYTES);
            if (!tb) {
                set_err(err, err_cap, "This save has damaged script state.");
                return -1;
            }
            int depth = (int)tak_get_u8(tb + CT_SP);
            if (depth > COB_THREAD_STACK_DEPTH) depth = COB_THREAD_STACK_DEPTH;
            const uint8_t *stack = cur_take(c, COB_THREAD_STACK_DEPTH * 4u);
            if (!stack) {
                set_err(err, err_cap, "This save has damaged script state.");
                return -1;
            }
            if (!eng) continue;
            CobThread *th = &eng->threads[t];
            memset(th, 0, sizeof(*th));
            th->pc = tak_get_u32(tb + CT_PC);
            th->sleep_remaining = tak_get_i32(tb + CT_SLEEP);
            th->return_value = tak_get_i32(tb + CT_RETURN_VAL);
            th->signal_mask = tak_get_u32(tb + CT_SIGNAL_MASK);
            th->wait_piece = tak_get_i16(tb + CT_WAIT_PIECE);
            th->wait_child = (int8_t)tak_get_u8(tb + CT_WAIT_CHILD);
            th->wait_axis = tak_get_u8(tb + CT_WAIT_AXIS);
            th->wait_kind = tak_get_u8(tb + CT_WAIT_KIND);
            th->sp = (uint8_t)depth;
            th->alive = tak_get_u8(tb + CT_ALIVE);
            th->has_return_value = tak_get_u8(tb + CT_HAS_RETURN);
            for (int k = 0; k < COB_THREAD_STACK_DEPTH; k++) {
                th->stack[k] = tak_get_i32(stack + (size_t)k * 4u);
            }
        }
        Units_LoadSyncThreadCount(slot);
    }
    return 0;
}

/* ── projectiles ──────────────────────────────────────────────────── */

/* Live slots only, each naming its own slot: the pool recycles, unlike
 * the unit array. The shooter and target handles survive a same slot
 * restore untouched, a shooter that died since is a tombstone still
 * sitting at the same index, and the per projectile damage scale copy
 * goes in the file because a projectile whose firer is gone can no
 * longer be asked for it.
 *
 * Left out: the art and explosion cache slots and the beam colours.
 * Those are drawing, they index caches built in first fire order, and
 * the hash does not see them. */
/* 0xffff is no string. The table would have to hold 65535 entries for
 * a real index to collide with it, and a save names unit definitions,
 * feature definitions and weapon sounds. */
static uint16_t intern_or_none(TAK_StringTable *t, const char *s, int *fail) {
    if (!s || !s[0]) return 0xffffu;
    int idx = StringTable_Intern(t, s);
    if (idx < 0) { *fail = 1; return 0xffffu; }
    return (uint16_t)idx;
}

static const char *string_or_empty(const TAK_StringTable *t, uint16_t idx) {
    if (idx == 0xffffu) return NULL;
    return StringTable_Get(t, (int)idx);
}

static void copy_bounded_name(char *dst, size_t cap, const char *src) {
    size_t n = src ? strlen(src) : 0;
    if (n > cap - 1) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

static int encode_projectiles(uint8_t *recs, const Projectile *pool, int count,
                              TAK_StringTable *strings) {
    int written = 0;
    int fail = 0;
    for (int i = 0; i < count; i++) {
        const Projectile *p = &pool[i];
        uint8_t *r = recs + (size_t)written * TAK_PROJ_RECORD_BYTES;
        memset(r, 0, TAK_PROJ_RECORD_BYTES);
        written++;
        if (!p->alive) continue;
        tak_put_u8(r + P_ALIVE, 1);
        tak_put_i32(r + P_WORLD_X, p->world_x);
        tak_put_i32(r + P_WORLD_Y, p->world_y);
        tak_put_f32(r + P_SUB_X, p->sub_x);
        tak_put_f32(r + P_SUB_Y, p->sub_y);
        tak_put_f32(r + P_DIR_X, p->dir_x);
        tak_put_f32(r + P_DIR_Y, p->dir_y);
        tak_put_f32(r + P_SPEED, p->speed_ppt);
        tak_put_i32(r + P_DAMAGE, p->damage);
        tak_put_i32(r + P_AOE, p->area_of_effect);
        tak_put_f32(r + P_EDGE, p->edge_effectiveness);
        tak_put_i32(r + P_DEST_X, p->dest_x);
        tak_put_i32(r + P_DEST_Y, p->dest_y);
        tak_put_i32(r + P_SRC_X, p->src_x);
        tak_put_i32(r + P_SRC_Y, p->src_y);
        tak_put_f32(r + P_HEIGHT, p->height);
        tak_put_f32(r + P_VEL_UP, p->vel_up_ppt);
        tak_put_f32(r + P_GRAVITY, p->gravity_ppt2);
        tak_put_f32(r + P_HEADING, p->heading);
        tak_put_f32(r + P_PITCH, p->pitch);
        tak_put_f32(r + P_ROLL, p->roll);
        tak_put_f32(r + P_SPIN_PITCH, p->spin_pitch);
        tak_put_f32(r + P_SPIN_HEADING, p->spin_heading);
        tak_put_f32(r + P_SPIN_ROLL, p->spin_roll);
        tak_put_i32(r + P_SRC_HEIGHT, p->src_height);
        tak_put_i16(r + P_TARGET, p->target);
        tak_put_i16(r + P_SHOOTER, p->shooter);
        tak_put_i16(r + P_TTL, p->ttl_ticks);
        tak_put_u16(r + P_AGE, p->age_ticks);
        tak_put_u8(r + P_PLAYER_ID, p->player_id);
        tak_put_u8(r + P_VISUAL_KIND, p->visual_kind);
        tak_put_u8(r + P_FRIENDLY_FIRE, p->friendly_fire);
        tak_put_u8(r + P_IS_BEAM, p->is_beam);
        tak_put_u8(r + P_COLOR_IDX, p->color_idx);
        tak_put_u8(r + P_MIND_CONTROL, p->mind_control);
        tak_put_u8(r + P_PATH_FLAGS, p->path_flags);
        tak_put_u8(r + P_BLAST_FLAGS, p->blast_flags);
        tak_put_u8(r + P_DEATH_CAUSE, p->death_cause);
        tak_put_u8(r + P_WANDER, p->wander);
        tak_put_u8(r + P_WANDER_STEPS, p->wander_steps);
        tak_put_u16(r + P_WANDER_HOLD, p->wander_hold);
        tak_put_u16(r + P_WANDER_PIC, p->wander_pic);
        tak_put_i32(r + P_WANDER_X, p->wander_x_fp);
        tak_put_i32(r + P_WANDER_Y, p->wander_y_fp);
        tak_put_i32(r + P_WANDER_VX, p->wander_vx_fp);
        tak_put_i32(r + P_WANDER_VY, p->wander_vy_fp);
        tak_put_i32(r + P_WANDER_BVX, p->wander_base_vx);
        tak_put_i32(r + P_WANDER_BVY, p->wander_base_vy);
        tak_put_f32(r + P_WANDER_AMP_X, p->wander_amp_x);
        tak_put_f32(r + P_WANDER_AMP_Y, p->wander_amp_y);
        tak_put_u32(r + P_WANDER_SEED, p->wander_seed);
        tak_put_i32(r + P_WANDER_LEFT, p->wander_left);
        tak_put_i32(r + P_WANDER_TURN, p->wander_turn);
        tak_put_i32(r + P_WANDER_EVERY, p->wander_every);
        tak_put_u16(r + P_TURN_RATE, p->turn_rate);
        for (int k = 0; k < 3; k++) {
            const char *art = p->wander ? Units_SpriteArtFile(p->wander_art[k]) : NULL;
            tak_put_u16(r + P_WANDER_ART + 2u * (unsigned)k,
                        intern_or_none(strings, art, &fail));
        }
        int scales = p->damage_scale_count;
        if (scales < 0) scales = 0;
        if (scales > TAK_DAMAGE_CATEGORY_MAX) scales = TAK_DAMAGE_CATEGORY_MAX;
        tak_put_u8(r + P_SCALE_COUNT, (uint8_t)scales);
        tak_put_u16(r + P_HIT_CLASS,
                    intern_or_none(strings, p->hit_sound_class, &fail));
        tak_put_u16(r + P_HIT_SOUND,
                    intern_or_none(strings, p->hit_sound, &fail));
        tak_put_u16(r + P_WATER_SOUND,
                    intern_or_none(strings, p->water_sound, &fail));
        for (int k = 0; k < scales; k++) {
            uint8_t *sc = r + P_SCALES + (size_t)k * P_SCALE_BYTES;
            tak_put_u16(sc + 0,
                        intern_or_none(strings, p->damage_scales[k].category,
                                       &fail));
            tak_put_f32(sc + 2, p->damage_scales[k].scale);
        }
    }
    return fail ? -1 : written;
}

static void decode_projectile(Projectile *p, const uint8_t *r,
                              const TAK_StringTable *t) {
    memset(p, 0, sizeof(*p));
    p->alive = 1;
    p->world_x = tak_get_i32(r + P_WORLD_X);
    p->world_y = tak_get_i32(r + P_WORLD_Y);
    p->sub_x = tak_get_f32(r + P_SUB_X);
    p->sub_y = tak_get_f32(r + P_SUB_Y);
    p->dir_x = tak_get_f32(r + P_DIR_X);
    p->dir_y = tak_get_f32(r + P_DIR_Y);
    p->speed_ppt = tak_get_f32(r + P_SPEED);
    p->damage = tak_get_i32(r + P_DAMAGE);
    p->area_of_effect = tak_get_i32(r + P_AOE);
    p->edge_effectiveness = tak_get_f32(r + P_EDGE);
    p->dest_x = tak_get_i32(r + P_DEST_X);
    p->dest_y = tak_get_i32(r + P_DEST_Y);
    p->src_x = tak_get_i32(r + P_SRC_X);
    p->src_y = tak_get_i32(r + P_SRC_Y);
    p->height = tak_get_f32(r + P_HEIGHT);
    p->vel_up_ppt = tak_get_f32(r + P_VEL_UP);
    p->gravity_ppt2 = tak_get_f32(r + P_GRAVITY);
    p->heading = tak_get_f32(r + P_HEADING);
    p->pitch = tak_get_f32(r + P_PITCH);
    p->roll = tak_get_f32(r + P_ROLL);
    p->spin_pitch = tak_get_f32(r + P_SPIN_PITCH);
    p->spin_heading = tak_get_f32(r + P_SPIN_HEADING);
    p->spin_roll = tak_get_f32(r + P_SPIN_ROLL);
    p->src_height = tak_get_i32(r + P_SRC_HEIGHT);
    p->target = tak_get_i16(r + P_TARGET);
    p->shooter = tak_get_i16(r + P_SHOOTER);
    p->ttl_ticks = tak_get_i16(r + P_TTL);
    p->age_ticks = tak_get_u16(r + P_AGE);
    p->player_id = tak_get_u8(r + P_PLAYER_ID);
    p->visual_kind = tak_get_u8(r + P_VISUAL_KIND);
    p->friendly_fire = tak_get_u8(r + P_FRIENDLY_FIRE);
    p->is_beam = tak_get_u8(r + P_IS_BEAM);
    p->color_idx = tak_get_u8(r + P_COLOR_IDX);
    p->mind_control = tak_get_u8(r + P_MIND_CONTROL);
    p->path_flags = tak_get_u8(r + P_PATH_FLAGS);
    p->blast_flags = tak_get_u8(r + P_BLAST_FLAGS);
    p->death_cause = tak_get_u8(r + P_DEATH_CAUSE);
    p->wander = tak_get_u8(r + P_WANDER);
    p->wander_steps = tak_get_u8(r + P_WANDER_STEPS);
    p->wander_hold = tak_get_u16(r + P_WANDER_HOLD);
    p->wander_pic = tak_get_u16(r + P_WANDER_PIC);
    p->wander_x_fp = tak_get_i32(r + P_WANDER_X);
    p->wander_y_fp = tak_get_i32(r + P_WANDER_Y);
    p->wander_vx_fp = tak_get_i32(r + P_WANDER_VX);
    p->wander_vy_fp = tak_get_i32(r + P_WANDER_VY);
    p->wander_base_vx = tak_get_i32(r + P_WANDER_BVX);
    p->wander_base_vy = tak_get_i32(r + P_WANDER_BVY);
    p->wander_amp_x = tak_get_f32(r + P_WANDER_AMP_X);
    p->wander_amp_y = tak_get_f32(r + P_WANDER_AMP_Y);
    p->wander_seed = tak_get_u32(r + P_WANDER_SEED);
    p->wander_left = tak_get_i32(r + P_WANDER_LEFT);
    p->wander_turn = tak_get_i32(r + P_WANDER_TURN);
    p->wander_every = tak_get_i32(r + P_WANDER_EVERY);
    p->turn_rate = tak_get_u16(r + P_TURN_RATE);
    for (int k = 0; k < 3; k++) {
        const char *art = string_or_empty(t, tak_get_u16(r + P_WANDER_ART + 2u * (unsigned)k));
        p->wander_art[k] = (int16_t)(p->wander && art ? Units_SpriteArtSlot(art) : -1);
    }
    int scales = (int)tak_get_u8(r + P_SCALE_COUNT);
    if (scales > TAK_DAMAGE_CATEGORY_MAX) scales = TAK_DAMAGE_CATEGORY_MAX;
    p->damage_scale_count = scales;
    for (int k = 0; k < scales; k++) {
        const uint8_t *sc = r + P_SCALES + (size_t)k * P_SCALE_BYTES;
        copy_bounded_name(p->damage_scales[k].category,
                          sizeof(p->damage_scales[k].category),
                          string_or_empty(t, tak_get_u16(sc + 0)));
        p->damage_scales[k].scale = tak_get_f32(sc + 2);
    }
    copy_bounded_name(p->hit_sound_class, sizeof(p->hit_sound_class),
                      string_or_empty(t, tak_get_u16(r + P_HIT_CLASS)));
    copy_bounded_name(p->hit_sound, sizeof(p->hit_sound),
                      string_or_empty(t, tak_get_u16(r + P_HIT_SOUND)));
    copy_bounded_name(p->water_sound, sizeof(p->water_sound),
                      string_or_empty(t, tak_get_u16(r + P_WATER_SOUND)));
    /* Drawing, rebuilt rather than restored. The caches these index
     * are filled in first fire order, so the numbers do not travel. */
    p->art_kind = UNIT_WEAPON_ART_NONE;
    p->art_idx = -1;
    p->explosion_idx = -1;
    p->shadow_idx = -1;
    /* A wandering shot shows the art of its phase. */
    if (p->wander >= UNIT_WANDER_START && p->wander <= UNIT_WANDER_END) {
        p->art_kind = UNIT_WEAPON_ART_SPRITE;
        p->art_idx = p->wander_art[p->wander - UNIT_WANDER_START];
    } else if (p->wander) {
        p->art_kind = UNIT_WEAPON_ART_SPRITE;
    }
}

/* ── features and corpses ─────────────────────────────────────────── */

static void encode_feature(uint8_t *r, const struct MapFeature *f,
                           const DefOrdinals *o) {
    memset(r, 0, TAK_FEAT_RECORD_BYTES);
    tak_put_u16(r + F_FEAT_ID, f->feat_id);
    tak_put_u16(r + F_TILE_X, f->tile_x);
    tak_put_u16(r + F_TILE_Z, f->tile_z);
    tak_put_u16(r + F_HEADING, f->heading);
    tak_put_u16(r + F_PITCH, f->pitch);
    tak_put_u16(r + F_ROLL, f->roll);
    tak_put_i16(r + F_COLOR_IDX, f->color_idx);
    tak_put_i16(r + F_DEF_REF,
                (int16_t)defords_get(o, TAK_DEF_KIND_FEATURE, f->global_idx));
    tak_put_i32(r + F_WORLD_X, f->world_x);
    tak_put_i32(r + F_WORLD_Y, f->world_y);
    tak_put_i32(r + F_DECOMPOSE, f->decompose_ticks);
    tak_put_i16(r + F_SINK, f->sink_ticks);
    tak_put_u8(r + F_FACING, f->facing);
    tak_put_u16(r + F_DAMAGE, f->damage_taken);
    tak_put_u8(r + F_FX, f->fx);
    tak_put_u8(r + F_SPARK, f->spark);
    tak_put_u8(r + F_ANIM_ON, (uint8_t)((f->anim_on ? 1 : 0) | (f->front_on ? 2 : 0) |
                                        (f->back_on ? 4 : 0)));
    tak_put_u16(r + F_ANIM_FRAME, f->anim_frame);
    tak_put_u16(r + F_ANIM_WAIT, f->anim_wait);
    tak_put_u16(r + F_FRONT_FRAME, f->front_frame);
    tak_put_u16(r + F_FRONT_WAIT, f->front_wait);
    tak_put_u16(r + F_BACK_FRAME, f->back_frame);
    tak_put_u16(r + F_BACK_WAIT, f->back_wait);
    tak_put_u32(r + F_FX_SERIAL, f->fx_serial);
    tak_put_u8(r + F_RUBBLE, f->rubble);
    tak_put_u8(r + F_SPARKS, f->sparks);
    tak_put_u8(r + F_SWEPT, f->swept);
    tak_put_u8(r + F_SEA, f->sea);
    tak_put_i32(r + F_SEA_LIFT, f->sea_lift);
    tak_put_i32(r + F_SEA_FADE, f->sea_fade);
}

static void decode_feature(struct MapFeature *f, const uint8_t *r,
                           const TAK_SaveGame *sg) {
    memset(f, 0, sizeof(*f));
    f->feat_id = tak_get_u16(r + F_FEAT_ID);
    f->tile_x = tak_get_u16(r + F_TILE_X);
    f->tile_z = tak_get_u16(r + F_TILE_Z);
    f->heading = tak_get_u16(r + F_HEADING);
    f->pitch = tak_get_u16(r + F_PITCH);
    f->roll = tak_get_u16(r + F_ROLL);
    f->color_idx = tak_get_i16(r + F_COLOR_IDX);
    f->global_idx = save_def_index(sg, tak_get_i16(r + F_DEF_REF),
                                    TAK_DEF_KIND_FEATURE);
    f->world_x = tak_get_i32(r + F_WORLD_X);
    f->world_y = tak_get_i32(r + F_WORLD_Y);
    f->decompose_ticks = tak_get_i32(r + F_DECOMPOSE);
    f->sink_ticks = tak_get_i16(r + F_SINK);
    f->facing = tak_get_u8(r + F_FACING) & 3u;
    f->damage_taken = tak_get_u16(r + F_DAMAGE);
    f->fx = tak_get_u8(r + F_FX);
    f->spark = tak_get_u8(r + F_SPARK);
    uint8_t on = tak_get_u8(r + F_ANIM_ON);
    f->anim_on = on & 1u;
    f->front_on = (on >> 1) & 1u;
    f->back_on = (on >> 2) & 1u;
    f->anim_frame = tak_get_u16(r + F_ANIM_FRAME);
    f->anim_wait = tak_get_u16(r + F_ANIM_WAIT);
    f->front_frame = tak_get_u16(r + F_FRONT_FRAME);
    f->front_wait = tak_get_u16(r + F_FRONT_WAIT);
    f->back_frame = tak_get_u16(r + F_BACK_FRAME);
    f->back_wait = tak_get_u16(r + F_BACK_WAIT);
    f->fx_serial = tak_get_u32(r + F_FX_SERIAL);
    f->rubble = tak_get_u8(r + F_RUBBLE) & 1u;
    f->sparks = tak_get_u8(r + F_SPARKS);
    f->swept = tak_get_u8(r + F_SWEPT);
    f->sea = tak_get_u8(r + F_SEA) & 1u;
    f->sea_lift = tak_get_i32(r + F_SEA_LIFT);
    f->sea_fade = tak_get_i32(r + F_SEA_FADE);
}

/* ── fog ──────────────────────────────────────────────────────────── */

static void encode_fog(Buf *b, const GameWorld *w) {
    size_t cells = (size_t)(w->fog_w > 0 ? w->fog_w : 0) *
                   (size_t)(w->fog_h > 0 ? w->fog_h : 0);
    uint32_t mask = 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (w->fog_layers[p]) mask |= 1u << p;
    }
    uint8_t *h = buf_claim(b, TAK_FOGV_HEADER_BYTES);
    if (!h) return;
    tak_put_i32(h + FOG_W, w->fog_w);
    tak_put_i32(h + FOG_H, w->fog_h);
    tak_put_i32(h + FOG_CELL_PX, w->fog_cell_px);
    tak_put_u32(h + FOG_LAYER_MASK, mask);
    if (!cells) return;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (!w->fog_layers[p]) continue;
        uint8_t *dst = buf_claim(b, cells);
        if (!dst) return;
        memcpy(dst, w->fog_layers[p], cells);
    }
}

static int apply_fog(Cur *c, GameWorld *w, char *err, size_t err_cap) {
    const uint8_t *h = cur_take(c, TAK_FOGV_HEADER_BYTES);
    if (!h) {
        set_err(err, err_cap, "This save has damaged fog of war.");
        return -1;
    }
    int fw = tak_get_i32(h + FOG_W);
    int fh = tak_get_i32(h + FOG_H);
    int cell = tak_get_i32(h + FOG_CELL_PX);
    uint32_t mask = tak_get_u32(h + FOG_LAYER_MASK);
    if (fw != w->fog_w || fh != w->fog_h || cell != w->fog_cell_px) {
        set_err(err, err_cap,
                "The map \"%s\" on this system is a different size than the "
                "one this save was played on.", w->map_name);
        return -1;
    }
    size_t cells = (size_t)(fw > 0 ? fw : 0) * (size_t)(fh > 0 ? fh : 0);
    if (!cells) return 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (!(mask & (1u << p))) continue;
        const uint8_t *src = cur_take(c, cells);
        if (!src) {
            set_err(err, err_cap, "This save has damaged fog of war.");
            return -1;
        }
        if (w->fog_layers[p]) memcpy(w->fog_layers[p], src, cells);
    }
    /* Player one's layer is a compatibility alias, re-pointed rather
     * than stored twice. */
    w->fog_state = w->fog_layers[1];
    return 0;
}

/* ── the orders still waiting ─────────────────────────────────────── */

static void encode_cmdq(Buf *b) {
    size_t head = b->len;
    if (!buf_claim(b, TAK_CMDQ_HEADER_BYTES)) return;
    tak_put_u32(b->p + head + CQ_TICK, TAK_CmdQueue_Tick());
    tak_put_u32(b->p + head + CQ_DELAY, TAK_CmdQueue_Delay());
    tak_put_u32(b->p + head + CQ_ARRIVAL, TAK_CmdQueue_Arrival());
    uint32_t written = 0;
    for (int i = 0; i < TAK_CMD_QUEUE_MAX; i++) {
        TAK_GameCommand cmd;
        uint32_t arrival = 0;
        if (!TAK_CmdQueue_At(i, &cmd, &arrival)) continue;
        int units = cmd.unit_count;
        if (units < 0) units = 0;
        if (units > TAK_COMMAND_MAX_UNITS) units = TAK_COMMAND_MAX_UNITS;
        /* Version 2 on: a formation's offsets follow its ids. */
        size_t per_unit = cmd.type == TAK_CMD_MOVE_FORMATION ? 8u : 4u;
        uint8_t *e = buf_claim(b, TAK_CMDQ_ENTRY_BYTES + (size_t)units * per_unit);
        if (!e) return;
        tak_put_u32(e + CQ_R_ARRIVAL, arrival);
        tak_put_u32(e + CQ_R_TICK, cmd.tick);
        tak_put_i32(e + CQ_R_TARGET_X, cmd.target_x);
        tak_put_i32(e + CQ_R_TARGET_Y, cmd.target_y);
        tak_put_u32(e + CQ_R_TARGET_ID, cmd.target_unit_id);
        tak_put_u16(e + CQ_R_UNIT_COUNT, (uint16_t)units);
        tak_put_u16(e + CQ_R_BUILD_TYPE, cmd.build_type_id);
        tak_put_u16(e + CQ_R_ARG, cmd.arg);
        tak_put_u8(e + CQ_R_SEAT, cmd.seat);
        tak_put_u8(e + CQ_R_TYPE, cmd.type);
        for (int k = 0; k < units; k++) {
            tak_put_u32(e + TAK_CMDQ_ENTRY_BYTES + (size_t)k * 4u,
                        cmd.unit_ids[k]);
        }
        if (per_unit == 8u) {
            uint8_t *off = e + TAK_CMDQ_ENTRY_BYTES + (size_t)units * 4u;
            for (int k = 0; k < units; k++) {
                tak_put_i16(off + (size_t)k * 4u, cmd.unit_dx[k]);
                tak_put_i16(off + (size_t)k * 4u + 2u, cmd.unit_dy[k]);
            }
        }
        written++;
    }
    if (!b->failed) tak_put_u32(b->p + head + CQ_COUNT, written);
}

static int apply_cmdq(Cur *c, char *err, size_t err_cap) {
    const uint8_t *h = cur_take(c, TAK_CMDQ_HEADER_BYTES);
    if (!h) {
        set_err(err, err_cap, "This save has a damaged list of orders.");
        return -1;
    }
    TAK_CmdQueue_Restore(tak_get_u32(h + CQ_TICK), tak_get_u32(h + CQ_DELAY),
                         tak_get_u32(h + CQ_ARRIVAL));
    uint32_t n = tak_get_u32(h + CQ_COUNT);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = cur_take(c, TAK_CMDQ_ENTRY_BYTES);
        if (!e) {
            set_err(err, err_cap, "This save has a damaged list of orders.");
            return -1;
        }
        TAK_GameCommand cmd;
        memset(&cmd, 0, sizeof(cmd));
        uint32_t arrival = tak_get_u32(e + CQ_R_ARRIVAL);
        cmd.tick = tak_get_u32(e + CQ_R_TICK);
        cmd.target_x = tak_get_i32(e + CQ_R_TARGET_X);
        cmd.target_y = tak_get_i32(e + CQ_R_TARGET_Y);
        cmd.target_unit_id = tak_get_u32(e + CQ_R_TARGET_ID);
        int units = (int)tak_get_u16(e + CQ_R_UNIT_COUNT);
        cmd.build_type_id = tak_get_u16(e + CQ_R_BUILD_TYPE);
        cmd.arg = tak_get_u16(e + CQ_R_ARG);
        cmd.seat = tak_get_u8(e + CQ_R_SEAT);
        cmd.type = tak_get_u8(e + CQ_R_TYPE);
        if (units > TAK_COMMAND_MAX_UNITS) {
            set_err(err, err_cap, "This save has a damaged list of orders.");
            return -1;
        }
        const uint8_t *ids = cur_take(c, (size_t)units * 4u);
        if (!ids) {
            set_err(err, err_cap, "This save has a damaged list of orders.");
            return -1;
        }
        cmd.unit_count = (uint16_t)units;
        for (int k = 0; k < units; k++) {
            cmd.unit_ids[k] = tak_get_u32(ids + (size_t)k * 4u);
        }
        if (cmd.type == TAK_CMD_MOVE_FORMATION) {
            const uint8_t *off = cur_take(c, (size_t)units * 4u);
            if (!off) {
                set_err(err, err_cap, "This save has a damaged list of orders.");
                return -1;
            }
            for (int k = 0; k < units; k++) {
                cmd.unit_dx[k] = tak_get_i16(off + (size_t)k * 4u);
                cmd.unit_dy[k] = tak_get_i16(off + (size_t)k * 4u + 2u);
            }
        }
        if (TAK_CmdQueue_Put(&cmd, arrival) != 0) {
            set_err(err, err_cap,
                    "This save holds more orders in hand than this build can "
                    "bring up.");
            return -1;
        }
    }
    return 0;
}

/* ── the occupancy layer ──────────────────────────────────────────── */

static void encode_occ(Buf *b, const GameWorld *w) {
    size_t cells = (size_t)(w->occ_w > 0 ? w->occ_w : 0) *
                   (size_t)(w->occ_h > 0 ? w->occ_h : 0);
    uint8_t *h = buf_claim(b, TAK_OCCU_HEADER_BYTES);
    if (!h) return;
    tak_put_i32(h + OCC_W, w->occ ? w->occ_w : 0);
    tak_put_i32(h + OCC_H, w->occ ? w->occ_h : 0);
    if (!w->occ || !cells) return;
    uint8_t *p = buf_claim(b, cells * TAK_OCCU_CELL_BYTES);
    if (!p) return;
    for (size_t i = 0; i < cells; i++) {
        uint8_t *c = p + i * TAK_OCCU_CELL_BYTES;
        tak_put_u16(c + OCC_UNIT, w->occ[i].unit_plus1);
        tak_put_u8(c + OCC_OWNER, w->occ[i].owner);
        tak_put_u8(c + OCC_FLAGS, w->occ[i].flags);
    }
}

static int apply_occ(Cur *c, GameWorld *w, char *err, size_t err_cap) {
    const uint8_t *h = cur_take(c, TAK_OCCU_HEADER_BYTES);
    if (!h) {
        set_err(err, err_cap, "This save has a damaged occupancy layer.");
        return -1;
    }
    int ow = tak_get_i32(h + OCC_W);
    int oh = tak_get_i32(h + OCC_H);
    if (ow == 0 && oh == 0) return 0;       /* the save had no layer */
    if (!Occ_Ensure(w) || ow != w->occ_w || oh != w->occ_h) {
        set_err(err, err_cap,
                "The map \"%s\" on this system is a different size than the "
                "one this save was played on.", w->map_name);
        return -1;
    }
    size_t cells = (size_t)ow * (size_t)oh;
    const uint8_t *p = cur_take(c, cells * TAK_OCCU_CELL_BYTES);
    if (!p) {
        set_err(err, err_cap, "This save has a damaged occupancy layer.");
        return -1;
    }
    for (size_t i = 0; i < cells; i++) {
        const uint8_t *cell = p + i * TAK_OCCU_CELL_BYTES;
        w->occ[i].unit_plus1 = tak_get_u16(cell + OCC_UNIT);
        w->occ[i].owner = tak_get_u8(cell + OCC_OWNER);
        w->occ[i].flags = tak_get_u8(cell + OCC_FLAGS);
    }
    return 0;
}

/* ── economy ──────────────────────────────────────────────────────── */

static void encode_econ(uint8_t *p, const EconomyState *eco) {
    memset(p, 0, TAK_ECON_BYTES);
    tak_put_i32(p + EC_ACTIVE, eco->active_count);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        uint8_t *s = p + EC_PLAYERS + (size_t)i * EC_SLOT_BYTES;
        const PlayerEconomy *e = &eco->players[i];
        tak_put_f32(s + EC_MANA, e->mana);
        tak_put_i32(s + EC_MAX_MANA, e->max_mana);
        tak_put_f32(s + EC_REGEN, e->regen_per_sec);
        tak_put_i32(s + EC_SPENT_LAST, e->spent_last_sec);
        tak_put_i32(s + EC_EARNED_LAST, e->earned_last_sec);
        tak_put_f32(s + EC_EARNED_ACC, e->earned_accum);
        tak_put_f32(s + EC_SPENT_ACC, e->spent_accum);
        tak_put_i32(s + EC_WINDOW, e->ticks_since_window_reset);
        tak_put_f32(s + EC_SHARE, e->share);
        tak_put_f32(s + EC_DEMAND, e->demand_accum);
    }
}

/* BREC, the battle record. Units go by name, so a record outlives a
 * registry in another order, and one whose kind is gone drops it. */
#define BREC_NAME 32u
#define BREC_SEAT (56u + BREC_NAME)

static void put_def_name(uint8_t *p, int def) {
    const UnitDef *d = def >= 0 ? Units_GetDef(def) : NULL;
    put_text(p, BREC_NAME, d ? d->unitname : "");
}

static int get_def_name(const uint8_t *p) {
    char name[BREC_NAME + 1];
    get_text(name, sizeof(name), p, BREC_NAME);
    return name[0] ? Units_FindDefByName(name) : -1;
}

static void put_f64(uint8_t *p, double v) {
    uint64_t bits;
    memcpy(&bits, &v, sizeof(bits));
    tak_put_u64(p, bits);
}

static double get_f64(const uint8_t *p) {
    uint64_t bits = tak_get_u64(p);
    double v;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

static void encode_brec(Buf *b, const GameWorld *w) {
    const BattleRecord *r = &w->record;
    uint8_t *h = buf_claim(b, 16);
    if (!h) return;
    tak_put_i32(h + 0, r->every);
    tak_put_i32(h + 4, r->samples);
    tak_put_u32(h + 8, r->standing);
    tak_put_i32(h + 12, r->event_count);
    for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
        const PlayerBattleRecord *p = &r->players[q];
        const PlayerEconomy *e = q >= 1 ? &w->economy.players[q - 1] : NULL;
        uint8_t *t = buf_claim(b, BREC_SEAT);
        if (!t) return;
        tak_put_i32(t + 0, p->units_trained);
        tak_put_i32(t + 4, p->buildings_raised);
        tak_put_i32(t + 8, p->damage_dealt);
        tak_put_i32(t + 12, p->damage_taken);
        tak_put_i32(t + 16, p->spells_cast);
        tak_put_i32(t + 20, p->fell_tick);
        tak_put_u32(t + 24, p->best_id);
        put_def_name(t + 28, p->best_id ? p->best_def : -1);
        tak_put_i32(t + 28 + BREC_NAME, p->best_kills);
        tak_put_i32(t + 32 + BREC_NAME, p->best_xp);
        put_f64(t + 36 + BREC_NAME, e ? e->earned_total : 0.0);
        put_f64(t + 44 + BREC_NAME, e ? e->spent_total : 0.0);
        tak_put_i32(t + 52 + BREC_NAME, p->kind_count);
        for (int k = 0; k < p->kind_count; k++) {
            uint8_t *kp = buf_claim(b, BREC_NAME + 4);
            if (!kp) return;
            put_def_name(kp, p->kinds[k].def);
            tak_put_i32(kp + BREC_NAME, p->kinds[k].count);
        }
    }
    for (int i = 0; i < r->event_count; i++) {
        const BattleEvent *ev = &r->events[i];
        uint8_t *t = buf_claim(b, 8 + 2 * BREC_NAME);
        if (!t) return;
        tak_put_i32(t + 0, ev->tick);
        tak_put_u8(t + 4, ev->kind);
        tak_put_u8(t + 5, ev->player);
        tak_put_u8(t + 6, ev->other);
        put_def_name(t + 8, ev->def);
        put_def_name(t + 8 + BREC_NAME, ev->other_def);
    }
    if (r->samples <= 0) return;
    for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
        for (int s = 0; s < BATTLE_SERIES_COUNT; s++) {
            const int32_t *row = BattleRecord_SeriesRow(q, s);
            uint8_t *t = buf_claim(b, (size_t)r->samples * 4u);
            if (!t) return;
            for (int k = 0; k < r->samples; k++) tak_put_i32(t + 4 * k, row[k]);
        }
    }
}

/* A record that will not read is left empty. The battle plays on, and
 * only its end screen knows less. */
static void apply_brec(const uint8_t *data, size_t len, GameWorld *w) {
    BattleRecord *r = &w->record;
    memset(r, 0, sizeof(*r));
    for (int q = 0; q < TAK_MAX_PLAYERS; q++) {
        w->economy.players[q].earned_total = 0.0;
        w->economy.players[q].spent_total = 0.0;
    }
    if (!data) return;
    static BattleRecord in;
    memset(&in, 0, sizeof(in));
    double earned[TAK_MAX_PLAYERS + 1] = { 0 }, spent[TAK_MAX_PLAYERS + 1] = { 0 };
    Cur c = { data, len, 0, 0 };
    const uint8_t *h = cur_take(&c, 16);
    if (!h) return;
    in.every = tak_get_i32(h + 0);
    in.samples = tak_get_i32(h + 4);
    in.standing = tak_get_u32(h + 8);
    in.event_count = tak_get_i32(h + 12);
    if (in.every < 0 || in.samples < 0 || in.samples > BATTLE_MAX_SAMPLES ||
        in.event_count < 0 || in.event_count > BATTLE_MAX_EVENTS) return;
    for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
        PlayerBattleRecord *p = &in.players[q];
        const uint8_t *t = cur_take(&c, BREC_SEAT);
        if (!t) return;
        p->units_trained = tak_get_i32(t + 0);
        p->buildings_raised = tak_get_i32(t + 4);
        p->damage_dealt = tak_get_i32(t + 8);
        p->damage_taken = tak_get_i32(t + 12);
        p->spells_cast = tak_get_i32(t + 16);
        p->fell_tick = tak_get_i32(t + 20);
        p->best_id = tak_get_u32(t + 24);
        int best = get_def_name(t + 28);
        p->best_kills = (int16_t)tak_get_i32(t + 28 + BREC_NAME);
        p->best_xp = tak_get_i32(t + 32 + BREC_NAME);
        if (best < 0) p->best_id = 0;
        p->best_def = (int16_t)(best < 0 ? 0 : best);
        earned[q] = get_f64(t + 36 + BREC_NAME);
        spent[q] = get_f64(t + 44 + BREC_NAME);
        int kinds = tak_get_i32(t + 52 + BREC_NAME);
        if (kinds < 0 || kinds > BATTLE_MAX_KINDS) return;
        for (int k = 0; k < kinds; k++) {
            const uint8_t *kp = cur_take(&c, BREC_NAME + 4);
            if (!kp) return;
            int def = get_def_name(kp);
            if (def < 0) continue;
            p->kinds[p->kind_count].def = (int16_t)def;
            p->kinds[p->kind_count].count = (int16_t)tak_get_i32(kp + BREC_NAME);
            p->kind_count++;
        }
    }
    for (int i = 0; i < in.event_count; i++) {
        const uint8_t *t = cur_take(&c, 8 + 2 * BREC_NAME);
        if (!t) return;
        BattleEvent *ev = &in.events[i];
        ev->tick = tak_get_i32(t + 0);
        ev->kind = tak_get_u8(t + 4);
        ev->player = tak_get_u8(t + 5);
        ev->other = tak_get_u8(t + 6);
        ev->def = (int16_t)get_def_name(t + 8);
        ev->other_def = (int16_t)get_def_name(t + 8 + BREC_NAME);
    }
    if (in.samples > 0) {
        size_t row_bytes = (size_t)in.samples * 4u;
        const uint8_t *rows = cur_take(&c, row_bytes * (TAK_MAX_PLAYERS + 1) * BATTLE_SERIES_COUNT);
        if (!rows) return;
        for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
            for (int s = 0; s < BATTLE_SERIES_COUNT; s++) {
                int32_t *row = BattleRecord_SeriesRow(q, s);
                const uint8_t *from = rows + ((size_t)q * BATTLE_SERIES_COUNT + (size_t)s) * row_bytes;
                for (int k = 0; k < in.samples; k++) row[k] = tak_get_i32(from + 4 * k);
            }
        }
    }
    *r = in;
    for (int q = 1; q <= TAK_MAX_PLAYERS; q++) {
        w->economy.players[q - 1].earned_total = earned[q];
        w->economy.players[q - 1].spent_total = spent[q];
    }
}

static void apply_econ(const uint8_t *p, EconomyState *eco) {
    eco->active_count = tak_get_i32(p + EC_ACTIVE);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        const uint8_t *s = p + EC_PLAYERS + (size_t)i * EC_SLOT_BYTES;
        PlayerEconomy *e = &eco->players[i];
        e->mana = tak_get_f32(s + EC_MANA);
        e->max_mana = tak_get_i32(s + EC_MAX_MANA);
        e->regen_per_sec = tak_get_f32(s + EC_REGEN);
        e->spent_last_sec = tak_get_i32(s + EC_SPENT_LAST);
        e->earned_last_sec = tak_get_i32(s + EC_EARNED_LAST);
        e->earned_accum = tak_get_f32(s + EC_EARNED_ACC);
        e->spent_accum = tak_get_f32(s + EC_SPENT_ACC);
        e->ticks_since_window_reset = tak_get_i32(s + EC_WINDOW);
        e->share = tak_get_f32(s + EC_SHARE);
        e->demand_accum = tak_get_f32(s + EC_DEMAND);
    }
}

/* ── writing ──────────────────────────────────────────────────────── */

static void encode_cfgb(uint8_t *p, const BattleConfig *cfg) {
    memset(p, 0, CFGB_WRITE_BYTES);
    put_text(p + CFGB_MAP_NAME, CFGB_MAP_NAME_CAP, cfg->map_name);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        uint8_t *s = p + CFGB_PLAYERS + (size_t)i * CFGB_SLOT_BYTES;
        const PlayerSlot *ps = &cfg->players[i];
        tak_put_i32(s + 0,  (int32_t)ps->kind);
        tak_put_i32(s + 4,  (int32_t)ps->side);
        tak_put_i32(s + 8,  (int32_t)ps->team);
        tak_put_i32(s + 12, (int32_t)ps->color);
        tak_put_i32(s + 16, (int32_t)ps->ai_difficulty);
        put_text(s + 20, CFGB_SLOT_NAME_CAP, ps->name);
    }
    uint8_t *o = p + CFGB_OPTIONS;
    tak_put_i32(o + 0,  (int32_t)cfg->units_per_side);
    tak_put_i32(o + 4,  (int32_t)cfg->line_of_sight);
    tak_put_i32(o + 8,  (int32_t)cfg->map_revealed);
    tak_put_i32(o + 12, (int32_t)cfg->monarch_expendable);
    tak_put_i32(o + 16, (int32_t)cfg->random_start_locations);
    tak_put_i32(o + 20, (int32_t)cfg->power_codes);
    tak_put_i32(o + 24, (int32_t)cfg->slow_game);
    tak_put_i32(o + 28, (int32_t)cfg->crusades_balance);
    /* The session seed. Every draw the simulation makes comes off it,
     * so a battle restarted from a loaded one has to start from the
     * same number the saved battle did. */
    tak_put_u32(o + 32, cfg->seed);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        int sp = cfg->players[i].start_pos;
        p[CFGB_STARTS + i] = (uint8_t)(sp > 0 && sp <= 255 ? sp : 0);
    }
    p[CFGB_FLAGS] = (uint8_t)((cfg->numbered_starts ? CFGB_F_NUMBERED : 0) |
                              (TAK_Rules_On(cfg, TAK_ENH_REMASTERED) ? CFGB_F_REMASTERED : 0) |
                              (cfg->map_script ? CFGB_F_MAP_SCRIPT : 0));
    tak_put_u32(p + CFGB_ENH, cfg->enhancements);
}

static uint16_t cfgb_version(const BattleConfig *cfg) {
    return (cfg->enhancements & ~(1u << TAK_ENH_REMASTERED)) ? VER_CFGB : 1;
}

static void decode_cfgb(const uint8_t *p, size_t len, BattleConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    get_text(cfg->map_name, sizeof(cfg->map_name), p + CFGB_MAP_NAME,
             CFGB_MAP_NAME_CAP);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        const uint8_t *s = p + CFGB_PLAYERS + (size_t)i * CFGB_SLOT_BYTES;
        PlayerSlot *ps = &cfg->players[i];
        ps->kind = (TakSlotKind)tak_get_i32(s + 0);
        ps->side = tak_get_i32(s + 4);
        ps->team = tak_get_i32(s + 8);
        ps->color = tak_get_i32(s + 12);
        ps->ai_difficulty = tak_get_i32(s + 16);
        get_text(ps->name, sizeof(ps->name), s + 20, CFGB_SLOT_NAME_CAP);
    }
    const uint8_t *o = p + CFGB_OPTIONS;
    cfg->units_per_side         = tak_get_i32(o + 0);
    cfg->line_of_sight          = tak_get_i32(o + 4);
    cfg->map_revealed           = tak_get_i32(o + 8);
    cfg->monarch_expendable     = tak_get_i32(o + 12);
    cfg->random_start_locations = tak_get_i32(o + 16);
    cfg->power_codes            = tak_get_i32(o + 20);
    cfg->slow_game              = tak_get_i32(o + 24);
    cfg->crusades_balance       = tak_get_i32(o + 28);
    cfg->seed                   = tak_get_u32(o + 32);
    if (len >= CFGB_FLAGS + 1u) {
        for (int i = 0; i < TAK_MAX_PLAYERS; i++)
            cfg->players[i].start_pos = p[CFGB_STARTS + i];
        cfg->numbered_starts = (p[CFGB_FLAGS] & CFGB_F_NUMBERED) ? 1 : 0;
        TAK_Rules_Set(cfg, TAK_ENH_REMASTERED, (p[CFGB_FLAGS] & CFGB_F_REMASTERED) != 0);
        cfg->map_script = (p[CFGB_FLAGS] & CFGB_F_MAP_SCRIPT) ? 1 : 0;
        /* Saved before enhancements: the original's rules, and the
         * remastered ones when its flag says so. */
        if (len >= CFGB_WRITE_BYTES) cfg->enhancements |= tak_get_u32(p + CFGB_ENH);
    } else {
        /* Saved before claims: the seats stand where they were dealt then. */
        cfg->numbered_starts = 1;
    }
}

void Save_DebugReadConfig(const void *cfgb, size_t len, BattleConfig *out) {
    if (!cfgb || len < TAK_CFGB_BYTES || !out) return;
    decode_cfgb((const uint8_t *)cfgb, len, out);
}

static void encode_wrld(uint8_t *p, const GameWorld *w) {
    memset(p, 0, WRLD_WRITE_BYTES);
    tak_put_u32(p + WRLD_SIM_TICK, Units_SimTick());
    put_text(p + WRLD_MAP_NAME, WRLD_MAP_NAME_CAP, w->map_name);
    put_text(p + WRLD_KINGDOM, WRLD_KINGDOM_CAP, w->map_kingdom);
    put_text(p + WRLD_END_REASON, WRLD_END_REASON_CAP, w->skirmish_end_reason);

    uint8_t *s = p + WRLD_SCALARS;
    tak_put_i32(s + WS_WATER_HEIGHT  * 4, (int32_t)w->water_height);
    tak_put_i32(s + WS_SK_TICKS      * 4, (int32_t)w->skirmish_elapsed_ticks);
    tak_put_i32(s + WS_SK_GAME_OVER  * 4, (int32_t)w->skirmish_game_over);
    tak_put_i32(s + WS_SK_WINNER     * 4, (int32_t)w->skirmish_winner_team);
    tak_put_i32(s + WS_SK_RESULT     * 4, (int32_t)w->skirmish_local_result);
    tak_put_i32(s + WS_SK_END_TICK   * 4, (int32_t)w->skirmish_end_tick);
    tak_put_i32(s + WS_SK_STATS_OPEN * 4, (int32_t)w->skirmish_stats_open);
    tak_put_i32(s + WS_MI_TICKS      * 4, (int32_t)w->mission_elapsed_ticks);
    tak_put_i32(s + WS_MI_SECONDS    * 4, (int32_t)w->mission_elapsed_seconds);
    tak_put_i32(s + WS_MI_OBJECTIVES * 4, (int32_t)w->mission_objectives_satisfied);
    tak_put_i32(s + WS_MI_VICTORY    * 4, (int32_t)w->mission_victory);
    /* The simulation generator. A load that does not restore it drifts
     * from the first draw on, and seeding cannot put it back. */
    tak_put_u32(s + WS_RAND_STATE    * 4, World_RandState());
    tak_put_i32(s + WS_MI_DEFEAT     * 4, (int32_t)w->mission_defeat);

    for (int i = 0; i < TAK_MISSION_MAX_CONDITIONS; i++) {
        tak_put_u8(p + WRLD_COND_MET + (size_t)i, w->mission_cond_met[i]);
        tak_put_u8(p + WRLD_COND_CELEB + (size_t)i, w->mission_cond_celebrated[i]);
    }

    for (int i = 0; i <= TAK_MAX_PLAYERS; i++) {
        uint8_t *t = p + WRLD_STATS + (size_t)i * WRLD_STAT_BYTES;
        const PlayerBattleStats *st = &w->stats[i];
        tak_put_i32(t + 0,  st->units_built);
        tak_put_i32(t + 4,  st->kills);
        tak_put_i32(t + 8,  st->losses);
        tak_put_i32(t + 12, st->score);
        tak_put_i32(t + 16, st->eliminated);
        tak_put_i32(t + 20, st->last_alive_tick);
    }

    for (int a = 0; a <= TAK_MAX_PLAYERS; a++) {
        tak_put_u8(p + WRLD_RESIGNED + (size_t)a, w->resigned[a]);
        for (int b = 0; b <= TAK_MAX_PLAYERS; b++) {
            size_t o = (size_t)a * (TAK_MAX_PLAYERS + 1) + (size_t)b;
            tak_put_u8(p + WRLD_ALLIED + o, w->allied[a][b]);
            tak_put_u8(p + WRLD_SHARE_VISION + o, w->share_vision[a][b]);
            tak_put_u8(p + WRLD_SHARE_UNITS + o, w->share_units[a][b]);
            tak_put_u8(p + WRLD_SHARE_MANA + o, w->share_mana[a][b]);
        }
    }

    const WorldConsole *c = &w->console;
    tak_put_u8(p + WRLD_CON_SHOTS, c->double_shot);
    tak_put_u8(p + WRLD_CON_SHOTS + 1u, c->half_shot);
    for (int a = 0; a <= TAK_MAX_PLAYERS; a++) {
        tak_put_u8(p + WRLD_CON_RADAR + (size_t)a, c->radar[a]);
        tak_put_u8(p + WRLD_CON_VIEW + (size_t)a, c->view[a]);
        tak_put_f32(p + WRLD_CON_LIMIT + 4u * (size_t)a, c->share_limit[a]);
        tak_put_f32(p + WRLD_CON_PCT + 4u * (size_t)a, c->share_pct[a]);
        tak_put_u8(p + WRLD_CON_CALLED + (size_t)a, (uint8_t)c->called[a]);
    }
    tak_put_u32(p + WRLD_FX_FRAME, w->feat_frame);
    tak_put_u32(p + WRLD_FX_SERIAL, w->feat_fx_serial);
    tak_put_i32(p + WRLD_WIND_MIN, w->wind_min);
    tak_put_i32(p + WRLD_WIND_MAX, w->wind_max);
    tak_put_i32(p + WRLD_WIND_SPEED, w->wind_speed);
    tak_put_i32(p + WRLD_WIND_X, w->wind_x);
    tak_put_i32(p + WRLD_WIND_Z, w->wind_z);
    tak_put_u32(p + WRLD_WIND_NEXT, w->wind_next_frame);
    tak_put_u32(p + WRLD_WIND_RAND, w->wind_rand);
    tak_put_u16(p + WRLD_WIND_HEADING, w->wind_heading);
    tak_put_u8(p + WRLD_WIND_CHANGED, w->wind_changed);
    for (int i = 0; i < TAK_MISSION_MAX_CONDITIONS && i < w->mission.objective_count; i++)
        tak_put_i32(p + WRLD_KILLS + 4u * (size_t)i, w->mission.objectives[i].kills);
}

/* The kill counts, none counted for a save from before them. The mission
 * is read afresh before a save is applied, so its conditions are here. */
static void apply_wrld_kills(const uint8_t *p, size_t len, GameWorld *w) {
    if (len < WRLD_KILLS_END) return;
    for (int i = 0; i < TAK_MISSION_MAX_CONDITIONS && i < w->mission.objective_count; i++)
        w->mission.objectives[i].kills = tak_get_i32(p + WRLD_KILLS + 4u * (size_t)i);
}

/* The console's changes, or none for a save from before them. */
static void apply_wrld_console(const uint8_t *p, size_t len, GameWorld *w) {
    WorldConsole *c = &w->console;
    memset(c, 0, sizeof(*c));
    for (int a = 0; a <= TAK_MAX_PLAYERS; a++) {
        c->share_limit[a] = ECONOMY_SHARE_LIMIT;
        c->share_pct[a] = ECONOMY_SHARE_PCT;
    }
    if (len < WRLD_CON_END) return;
    c->double_shot = tak_get_u8(p + WRLD_CON_SHOTS);
    c->half_shot = tak_get_u8(p + WRLD_CON_SHOTS + 1u);
    for (int a = 0; a <= TAK_MAX_PLAYERS; a++) {
        c->radar[a] = tak_get_u8(p + WRLD_CON_RADAR + (size_t)a);
        c->view[a] = tak_get_u8(p + WRLD_CON_VIEW + (size_t)a);
        c->share_limit[a] = tak_get_f32(p + WRLD_CON_LIMIT + 4u * (size_t)a);
        c->share_pct[a] = tak_get_f32(p + WRLD_CON_PCT + 4u * (size_t)a);
        c->called[a] = (int8_t)tak_get_u8(p + WRLD_CON_CALLED + (size_t)a);
    }
    /* A save from before the scenery kept these starts its wind afresh
     * with the map's range the loader read. */
    if (len < WRLD_FX_END) return;
    w->feat_frame = tak_get_u32(p + WRLD_FX_FRAME);
    w->feat_fx_serial = tak_get_u32(p + WRLD_FX_SERIAL);
    w->wind_min = tak_get_i32(p + WRLD_WIND_MIN);
    w->wind_max = tak_get_i32(p + WRLD_WIND_MAX);
    w->wind_speed = tak_get_i32(p + WRLD_WIND_SPEED);
    w->wind_x = tak_get_i32(p + WRLD_WIND_X);
    w->wind_z = tak_get_i32(p + WRLD_WIND_Z);
    w->wind_next_frame = tak_get_u32(p + WRLD_WIND_NEXT);
    w->wind_rand = tak_get_u32(p + WRLD_WIND_RAND);
    w->wind_heading = tak_get_u16(p + WRLD_WIND_HEADING);
    w->wind_changed = tak_get_u8(p + WRLD_WIND_CHANGED);
}

/* The engine tick the save carries. A save from before it was kept
 * falls back on the battle's own tick count, the same number until a
 * battle ends. */
static uint32_t wrld_sim_tick(const uint8_t *p, size_t len, uint8_t kind,
                              const GameWorld *w) {
    if (len >= WRLD_SIM_TICK + 4u) return tak_get_u32(p + WRLD_SIM_TICK);
    return (uint32_t)(kind == TAK_SAVE_KIND_CAMPAIGN_BATTLE ? w->mission_elapsed_ticks
                                                            : w->skirmish_elapsed_ticks);
}

static void apply_wrld(const uint8_t *p, GameWorld *w) {
    get_text(w->map_name, sizeof(w->map_name), p + WRLD_MAP_NAME,
             WRLD_MAP_NAME_CAP);
    get_text(w->map_kingdom, sizeof(w->map_kingdom), p + WRLD_KINGDOM,
             WRLD_KINGDOM_CAP);
    get_text(w->skirmish_end_reason, sizeof(w->skirmish_end_reason),
             p + WRLD_END_REASON, WRLD_END_REASON_CAP);

    const uint8_t *s = p + WRLD_SCALARS;
    w->water_height                 = tak_get_i32(s + WS_WATER_HEIGHT  * 4);
    w->skirmish_elapsed_ticks       = tak_get_i32(s + WS_SK_TICKS      * 4);
    w->skirmish_game_over           = tak_get_i32(s + WS_SK_GAME_OVER  * 4);
    w->skirmish_winner_team         = tak_get_i32(s + WS_SK_WINNER     * 4);
    w->skirmish_local_result        = tak_get_i32(s + WS_SK_RESULT     * 4);
    w->skirmish_end_tick            = tak_get_i32(s + WS_SK_END_TICK   * 4);
    w->skirmish_stats_open          = tak_get_i32(s + WS_SK_STATS_OPEN * 4);
    w->mission_elapsed_ticks        = tak_get_i32(s + WS_MI_TICKS      * 4);
    w->mission_elapsed_seconds      = tak_get_i32(s + WS_MI_SECONDS    * 4);
    w->mission_objectives_satisfied = tak_get_i32(s + WS_MI_OBJECTIVES * 4);
    w->mission_victory              = tak_get_i32(s + WS_MI_VICTORY    * 4);
    w->mission_defeat               = tak_get_i32(s + WS_MI_DEFEAT     * 4);
    World_SetRandState(tak_get_u32(s + WS_RAND_STATE * 4));

    for (int i = 0; i < TAK_MISSION_MAX_CONDITIONS; i++) {
        w->mission_cond_met[i] = tak_get_u8(p + WRLD_COND_MET + (size_t)i);
        w->mission_cond_celebrated[i] = tak_get_u8(p + WRLD_COND_CELEB + (size_t)i);
    }

    for (int i = 0; i <= TAK_MAX_PLAYERS; i++) {
        const uint8_t *t = p + WRLD_STATS + (size_t)i * WRLD_STAT_BYTES;
        PlayerBattleStats *st = &w->stats[i];
        st->units_built     = tak_get_i32(t + 0);
        st->kills           = tak_get_i32(t + 4);
        st->losses          = tak_get_i32(t + 8);
        st->score           = tak_get_i32(t + 12);
        st->eliminated      = tak_get_i32(t + 16);
        st->last_alive_tick = tak_get_i32(t + 20);
    }

    for (int a = 0; a <= TAK_MAX_PLAYERS; a++) {
        w->resigned[a] = tak_get_u8(p + WRLD_RESIGNED + (size_t)a);
        for (int b = 0; b <= TAK_MAX_PLAYERS; b++) {
            size_t o = (size_t)a * (TAK_MAX_PLAYERS + 1) + (size_t)b;
            w->allied[a][b] = tak_get_u8(p + WRLD_ALLIED + o);
            w->share_vision[a][b] = tak_get_u8(p + WRLD_SHARE_VISION + o);
            w->share_units[a][b] = tak_get_u8(p + WRLD_SHARE_UNITS + o);
            w->share_mana[a][b] = tak_get_u8(p + WRLD_SHARE_MANA + o);
        }
    }
    /* Bumped on purpose, so the pathing clearance cache built against
     * the previous session cannot be believed. */
    Occ_BumpVersion(w);
}

/* The picture the next save carries, if the caller gave one. */
static uint8_t *s_thumb;
static int      s_thumb_w, s_thumb_h;

void Save_SetThumbnail(const uint8_t *rgb, int w, int h) {
    tak_free(s_thumb);
    s_thumb = NULL;
    s_thumb_w = s_thumb_h = 0;
    if (!rgb || w <= 0 || h <= 0) return;
    size_t n = (size_t)w * (size_t)h * 3u;
    s_thumb = (uint8_t *)tak_malloc(n);
    if (!s_thumb) return;
    memcpy(s_thumb, rgb, n);
    s_thumb_w = w;
    s_thumb_h = h;
}

/* The battle as a container ready to finish. A save the player keeps
 * carries the camera and the picture, a snapshot for a match neither. */
static TAK_SaveWriter *save_compose(int keep, char *err, size_t err_cap) {
    GameWorld *w = World_Get();
    if (!w) {
        set_err(err, err_cap, "There is no battle in progress to save.");
        return NULL;
    }
    /* A world part way through the loading screen has a map name and
     * little else: no fog, no occupancy layer, no features and no
     * units. Writing one would make a file that cannot be loaded. */
    if (!w->loaded) {
        set_err(err, err_cap, "The battle is still loading and cannot be "
                              "saved yet.");
        return NULL;
    }

    int slots = 0;
    const Unit *units = Units_GetActive(&slots);
    if (slots < 0 || !units) slots = 0;
    int proj_slots = 0;
    const Projectile *projs = Units_GetProjectiles(&proj_slots);
    if (proj_slots < 0 || !projs) proj_slots = 0;

    TAK_SaveHeader hdr;
    Save_HeaderInit(&hdr);
    hdr.schema_version = TAK_SAVE_SCHEMA_VERSION;
    /* A campaign map counts its own clock and carries the mission's
     * conditions and army. The in-game menu draws the same line. */
    int campaign = w->mission.objective_count > 0 ||
                   w->mission.placement_count > 0;
    hdr.save_kind = campaign ? TAK_SAVE_KIND_CAMPAIGN_BATTLE
                             : TAK_SAVE_KIND_SKIRMISH;
    if (campaign) hdr.flags |= TAK_SAVE_F_CAMPAIGN;
    hdr.sim_tick = (uint32_t)(campaign ? w->mission_elapsed_ticks
                                       : w->skirmish_elapsed_ticks);
    hdr.sim_state_hash = TAK_SimHash();
    hdr.unit_slot_count = (uint32_t)slots;
    /* Ids have to stay unique after a load, so the counter travels
     * rather than being restarted from the highest id in the file. */
    hdr.unit_stable_id_next = Units_NextStableId();
    hdr.saved_at_utc = (uint64_t)time(NULL);
    /* Two installs can serve different terrain under one name, so the
     * save records which one it was played on. A map the writer cannot
     * resolve leaves the field zero, which the reader reads as unknown
     * rather than as a mismatch. */
    if (TAK_MapFingerprint_FromName(w->map_name, hdr.map_fingerprint) != 0) {
        memset(hdr.map_fingerprint, 0, sizeof(hdr.map_fingerprint));
    }

    DefSet set = { NULL, 0, 0 };
    DefOrdinals ords;
    if (defset_collect(&set, w) != 0 || defords_init(&ords) != 0) {
        tak_free(set.refs);
        set_err(err, err_cap, "Ran out of memory building the save.");
        return NULL;
    }

    TAK_StringTable *strings = StringTable_New();
    uint8_t *defs = NULL;
    uint8_t *unit_recs = NULL;
    uint8_t *proj_recs = NULL;
    uint8_t *feat_recs = NULL;
    uint8_t *ai_bytes = NULL;
    uint8_t *mscr = NULL;
    unsigned mscr_len = 0;
    uint8_t *scen = NULL;
    unsigned scen_len = 0;
    Buf paths = { NULL, 0, 0, 0 };
    Buf cob = { NULL, 0, 0, 0 };
    Buf fog = { NULL, 0, 0, 0 };
    Buf occ = { NULL, 0, 0, 0 };
    Buf cmdq = { NULL, 0, 0, 0 };
    if (strings) {
        defs = (uint8_t *)tak_malloc((size_t)set.count * TAK_DEFS_RECORD_BYTES + 1);
        unit_recs = (uint8_t *)tak_malloc((size_t)slots * TAK_UNIT_RECORD_BYTES + 1);
        proj_recs = (uint8_t *)tak_malloc((size_t)proj_slots *
                                          TAK_PROJ_RECORD_BYTES + 1);
        feat_recs = (uint8_t *)tak_malloc((size_t)(w->feature_count > 0
                                                   ? w->feature_count : 0) *
                                          TAK_FEAT_RECORD_BYTES + 1);
        ai_bytes = (uint8_t *)tak_malloc(TAK_AI_StateBytes());
    }
    if (!strings || !defs || !unit_recs || !proj_recs || !feat_recs || !ai_bytes) {
        StringTable_Free(strings);
        tak_free(defs);
        tak_free(unit_recs);
        tak_free(proj_recs);
        tak_free(feat_recs);
        tak_free(ai_bytes);
        tak_free(set.refs);
        defords_free(&ords);
        set_err(err, err_cap, "Ran out of memory building the save.");
        return NULL;
    }

    int written = 0;
    int oom = 0;
    for (int i = 0; i < set.count; i++) {
        const char *name = defref_name(&set.refs[i]);
        uint64_t hash = 0;
        if (!name || defref_hash(&set.refs[i], &hash) != 0) continue;
        int idx = StringTable_Intern(strings, name);
        if (idx < 0) { oom = 1; break; }
        uint8_t *rec = defs + (size_t)written * TAK_DEFS_RECORD_BYTES;
        tak_put_u16(rec + DEFS_NAME_IDX, (uint16_t)idx);
        tak_put_u8(rec + DEFS_KIND, set.refs[i].kind);
        tak_put_u8(rec + DEFS_PAD, 0);
        tak_put_u64(rec + DEFS_HASH, hash);
        defords_set(&ords, set.refs[i].kind, set.refs[i].index, written);
        written++;
    }
    tak_free(set.refs);

    int proj_written = 0;
    if (!oom) {
        for (int i = 0; i < slots; i++) {
            encode_unit(unit_recs + (size_t)i * TAK_UNIT_RECORD_BYTES,
                        &units[i], &ords);
        }
        encode_paths(&paths, units, slots);
        encode_cob(&cob, units, slots);
        proj_written = encode_projectiles(proj_recs, projs, proj_slots, strings);
        if (proj_written < 0) oom = 1;
        for (int i = 0; i < w->feature_count && w->features; i++) {
            encode_feature(feat_recs + (size_t)i * TAK_FEAT_RECORD_BYTES,
                           &w->features[i], &ords);
        }
        encode_fog(&fog, w);
        encode_occ(&occ, w);
        encode_cmdq(&cmdq);
        TAK_AI_SaveState(ai_bytes);
        hdr.rng_ai = tak_get_u32(ai_bytes);
        mscr_len = MissionScript_SaveSize();
        if (mscr_len > 0) {
            mscr = (uint8_t *)tak_malloc(mscr_len);
            if (mscr) MissionScript_SaveState(mscr);
            else oom = 1;
        }
        scen_len = MapScenario_SaveSize();
        if (scen_len > 0) {
            scen = (uint8_t *)tak_malloc(scen_len);
            if (scen) MapScenario_SaveState(scen);
            else oom = 1;
        }
    }
    defords_free(&ords);

    size_t strt_len = 0;
    uint8_t *strt = oom ? NULL : StringTable_Serialize(strings, &strt_len);
    StringTable_Free(strings);
    if (oom || !strt || paths.failed || cob.failed || fog.failed || occ.failed ||
        cmdq.failed) {
        tak_free(strt);
        tak_free(defs);
        tak_free(unit_recs);
        tak_free(proj_recs);
        tak_free(feat_recs);
        tak_free(ai_bytes);
        tak_free(mscr);
        tak_free(scen);
        buf_free(&paths);
        buf_free(&cob);
        buf_free(&fog);
        buf_free(&occ);
        buf_free(&cmdq);
        set_err(err, err_cap, "Ran out of memory building the save.");
        return NULL;
    }

    uint8_t cfgb[CFGB_WRITE_BYTES];
    uint8_t wrld[WRLD_WRITE_BYTES];
    uint8_t camr[TAK_CAMR_BYTES];
    uint8_t econ[TAK_ECON_BYTES];
    encode_cfgb(cfgb, &w->cfg);
    encode_wrld(wrld, w);
    encode_econ(econ, &w->economy);
    tak_put_i32(camr + CAMR_X, w->cam_x);
    tak_put_i32(camr + CAMR_Y, w->cam_y);

    TAK_SaveWriter *writer = Save_BeginWrite(&hdr);
    int rc = writer ? 0 : -1;
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_STRT, VER_STRT,
                                      TAK_SECT_F_REQUIRED, strt, strt_len);
    if (rc == 0) rc = Save_AddRecords(writer, TAK_SECT_DEFS, VER_DEFS,
                                      TAK_SECT_F_REQUIRED, (uint32_t)written,
                                      TAK_DEFS_RECORD_BYTES, defs);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_CFGB,
                                      cfgb_version(&w->cfg),
                                      TAK_SECT_F_REQUIRED, cfgb, sizeof(cfgb));
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_WRLD, VER_WRLD,
                                      TAK_SECT_F_REQUIRED, wrld, sizeof(wrld));
    /* The battle. Every one of these is required: each carries state
     * the simulation hash covers. */
    if (rc == 0) rc = Save_AddRecords(writer, TAK_SECT_UNIT, VER_UNIT,
                                      TAK_SECT_F_REQUIRED, (uint32_t)slots,
                                      TAK_UNIT_RECORD_BYTES, unit_recs);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_UPTH, VER_UPTH,
                                      TAK_SECT_F_REQUIRED, paths.p, paths.len);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_UCOB, VER_UCOB,
                                      TAK_SECT_F_REQUIRED, cob.p, cob.len);
    if (rc == 0) rc = Save_AddRecords(writer, TAK_SECT_PROJ, VER_PROJ,
                                      TAK_SECT_F_REQUIRED,
                                      (uint32_t)proj_written,
                                      TAK_PROJ_RECORD_BYTES, proj_recs);
    if (rc == 0) rc = Save_AddRecords(writer, TAK_SECT_FEAT, VER_FEAT,
                                      TAK_SECT_F_REQUIRED,
                                      (uint32_t)(w->feature_count > 0
                                                 ? w->feature_count : 0),
                                      TAK_FEAT_RECORD_BYTES, feat_recs);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_FOGV, VER_FOGV,
                                      TAK_SECT_F_REQUIRED, fog.p, fog.len);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_OCCU, VER_OCCU,
                                      TAK_SECT_F_REQUIRED, occ.p, occ.len);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_CMDQ, VER_CMDQ,
                                      TAK_SECT_F_REQUIRED, cmdq.p, cmdq.len);
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_ECON, VER_ECON,
                                      TAK_SECT_F_REQUIRED, econ, sizeof(econ));
    if (rc == 0) rc = Save_AddSection(writer, TAK_SECT_AIST, VER_AIST,
                                      TAK_SECT_F_REQUIRED, ai_bytes,
                                      TAK_AI_StateBytes());
    if (rc == 0 && mscr_len > 0) {
        rc = Save_AddSection(writer, TAK_SECT_MSCR, VER_MSCR,
                             TAK_SECT_F_REQUIRED, mscr, mscr_len);
    }
    if (rc == 0 && scen_len > 0) {
        rc = Save_AddSection(writer, TAK_SECT_SCEN, VER_SCEN,
                             TAK_SECT_F_REQUIRED, scen, scen_len);
    }
    /* The end screen's record. Nothing in the simulation reads it, so
     * an older reader may skip it. */
    if (rc == 0) {
        Buf brec = { 0 };
        encode_brec(&brec, w);
        rc = brec.failed ? -1
           : Save_AddSection(writer, TAK_SECT_BREC, VER_BREC, 0, brec.p, brec.len);
        buf_free(&brec);
    }
    /* The camera is local view state, so an older reader may skip it. */
    if (rc == 0 && keep) rc = Save_AddSection(writer, TAK_SECT_CAMR, VER_CAMR, 0,
                                              camr, sizeof(camr));

    /* And the picture of the battle, when the caller gave one. It is
     * the last thing added and the only one that may be missing: a
     * save without a picture is a save, and a battle the player cannot
     * write because no panel could be painted is not. */
    if (rc == 0 && keep && s_thumb && s_thumb_w > 0 && s_thumb_h > 0) {
        size_t thmb_px = (size_t)s_thumb_w * (size_t)s_thumb_h * 3u;
        uint8_t *thmb = (uint8_t *)tak_malloc(TAK_THMB_HEADER_BYTES + thmb_px);
        if (thmb) {
            tak_put_u16(thmb + 0, (uint16_t)s_thumb_w);
            tak_put_u16(thmb + 2, (uint16_t)s_thumb_h);
            thmb[4] = 3;
            thmb[5] = 0;
            memcpy(thmb + TAK_THMB_HEADER_BYTES, s_thumb, thmb_px);
            rc = Save_AddSection(writer, TAK_SECT_THMB, VER_THMB, 0, thmb,
                                 TAK_THMB_HEADER_BYTES + thmb_px);
            tak_free(thmb);
        }
    }
    /* Used or not, it belongs to that save and not to the next one. */
    if (keep) Save_SetThumbnail(NULL, 0, 0);
    tak_free(strt);
    tak_free(defs);
    tak_free(unit_recs);
    tak_free(proj_recs);
    tak_free(feat_recs);
    tak_free(ai_bytes);
    tak_free(mscr);
    tak_free(scen);
    buf_free(&paths);
    buf_free(&cob);
    buf_free(&fog);
    buf_free(&occ);
    buf_free(&cmdq);
    if (rc != 0) {
        Save_EndWrite(writer);
        set_err(err, err_cap, "Ran out of memory building the save.");
        return NULL;
    }
    return writer;
}

int Save_Write(const char *path, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    if (!path) {
        set_err(err, err_cap, "No file name was given for the save.");
        return -1;
    }
    TAK_SaveWriter *writer = save_compose(1, err, err_cap);
    if (!writer) return -1;
    int rc = Save_FinishToFile(writer, path, err, err_cap);
    Save_EndWrite(writer);
    return rc;
}

uint8_t *Save_WriteMemory(size_t *out_len, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    if (out_len) *out_len = 0;
    TAK_SaveWriter *writer = save_compose(0, err, err_cap);
    if (!writer) return NULL;
    size_t len = 0;
    const uint8_t *bytes = Save_FinishToMemory(writer, &len);
    uint8_t *copy = bytes && len ? (uint8_t *)tak_malloc(len) : NULL;
    if (copy) memcpy(copy, bytes, len);
    Save_EndWrite(writer);
    if (!copy) {
        set_err(err, err_cap, "Ran out of memory building the save.");
        return NULL;
    }
    if (out_len) *out_len = len;
    return copy;
}


/* ── reading ──────────────────────────────────────────────────────── */

/* A save written by a build that could not resolve its map carries all
 * zero, which is unknown rather than a mismatch. */
static int fingerprint_is_absent(const uint8_t fp[TAK_SHA256_BYTES]) {
    for (int i = 0; i < TAK_SHA256_BYTES; i++) {
        if (fp[i] != 0) return 0;
    }
    return 1;
}

static void declare_known(TAK_SaveReader *r) {
    Save_DeclareKnown(r, TAK_SECT_SUMM, VER_SUMM);
    Save_DeclareKnown(r, TAK_SECT_STRT, VER_STRT);
    Save_DeclareKnown(r, TAK_SECT_DEFS, VER_DEFS);
    Save_DeclareKnown(r, TAK_SECT_CFGB, VER_CFGB);
    Save_DeclareKnown(r, TAK_SECT_WRLD, VER_WRLD);
    Save_DeclareKnown(r, TAK_SECT_CAMR, VER_CAMR);
    Save_DeclareKnown(r, TAK_SECT_THMB, VER_THMB);
    Save_DeclareKnown(r, TAK_SECT_UNIT, VER_UNIT);
    Save_DeclareKnown(r, TAK_SECT_UPTH, VER_UPTH);
    Save_DeclareKnown(r, TAK_SECT_UCOB, VER_UCOB);
    Save_DeclareKnown(r, TAK_SECT_PROJ, VER_PROJ);
    Save_DeclareKnown(r, TAK_SECT_FEAT, VER_FEAT);
    Save_DeclareKnown(r, TAK_SECT_FOGV, VER_FOGV);
    Save_DeclareKnown(r, TAK_SECT_ECON, VER_ECON);
    Save_DeclareKnown(r, TAK_SECT_AIST, VER_AIST);
    Save_DeclareKnown(r, TAK_SECT_OCCU, VER_OCCU);
    Save_DeclareKnown(r, TAK_SECT_CMDQ, VER_CMDQ);
    Save_DeclareKnown(r, TAK_SECT_MSCR, VER_MSCR);
    Save_DeclareKnown(r, TAK_SECT_SCEN, VER_SCEN);
    Save_DeclareKnown(r, TAK_SECT_BREC, VER_BREC);
}

static TAK_SaveGame *save_open(TAK_SaveReader *r, char *err, size_t err_cap);

TAK_SaveGame *Save_Read(const char *path, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    if (!path) {
        set_err(err, err_cap, "No file name was given for the save.");
        return NULL;
    }
    TAK_SaveReader *r = Save_OpenFile(path, err, err_cap);
    return r ? save_open(r, err, err_cap) : NULL;
}

TAK_SaveGame *Save_ReadMemory(const void *bytes, size_t len, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    TAK_SaveReader *r = bytes && len ? Save_OpenMemory(bytes, len, err, err_cap) : NULL;
    if (!r && err && err_cap && !err[0]) set_err(err, err_cap, "The save is empty.");
    return r ? save_open(r, err, err_cap) : NULL;
}

/* Validate an opened container and decode its light state. */
static TAK_SaveGame *save_open(TAK_SaveReader *r, char *err, size_t err_cap) {
    declare_known(r);
    if (Save_Validate(r, err, err_cap) != 0) {
        Save_Close(r);
        return NULL;
    }

    const TAK_SaveHeader *h = Save_ReaderHeader(r);
    if (h->schema_version != TAK_SAVE_SCHEMA_VERSION) {
        set_err(err, err_cap,
                "This save was written by a different version of the game "
                "(state layout %u, this build reads %u).",
                (unsigned)h->schema_version,
                (unsigned)TAK_SAVE_SCHEMA_VERSION);
        Save_Close(r);
        return NULL;
    }
    if (h->determinism_class != TAK_DETERMINISM_FLOAT) {
        set_err(err, err_cap,
                "This save came from a build whose simulation works "
                "differently and cannot be loaded here.");
        Save_Close(r);
        return NULL;
    }

    size_t len = 0;
    const uint8_t *cfgb = (const uint8_t *)Save_Section(r, TAK_SECT_CFGB, NULL, &len);
    size_t cfgb_len = len;
    if (!cfgb || len < TAK_CFGB_BYTES) {
        set_err(err, err_cap, "This save is missing the battle it was set up as.");
        Save_Close(r);
        return NULL;
    }
    const uint8_t *wrld = (const uint8_t *)Save_Section(r, TAK_SECT_WRLD, NULL, &len);
    if (!wrld || len < TAK_WRLD_BYTES) {
        set_err(err, err_cap, "This save is missing the state of its world.");
        Save_Close(r);
        return NULL;
    }
    BattleConfig rules;
    decode_cfgb(cfgb, cfgb_len, &rules);
    if (TAK_Rules_Check(rules.enhancements, NULL, 0) != 0) {
        set_err(err, err_cap, "This save plays an enhancement this build does not have.");
        Save_Close(r);
        return NULL;
    }

    TAK_SaveGame *sg = (TAK_SaveGame *)tak_malloc(sizeof(*sg));
    if (!sg) {
        set_err(err, err_cap, "Ran out of memory reading the save.");
        Save_Close(r);
        return NULL;
    }
    memset(sg, 0, sizeof(*sg));
    sg->reader = r;

    decode_cfgb(cfgb, cfgb_len, &sg->info.cfg);
    get_text(sg->info.map_name, sizeof(sg->info.map_name),
             wrld + WRLD_MAP_NAME, WRLD_MAP_NAME_CAP);
    get_text(sg->info.map_kingdom, sizeof(sg->info.map_kingdom),
             wrld + WRLD_KINGDOM, WRLD_KINGDOM_CAP);
    sg->info.schema_version = h->schema_version;
    sg->info.sim_tick = h->sim_tick;
    sg->info.sim_state_hash = h->sim_state_hash;
    sg->info.saved_at_utc = h->saved_at_utc;
    sg->info.save_kind = h->save_kind;
    memcpy(sg->info.engine_build, h->engine_build, sizeof(sg->info.engine_build));
    memcpy(sg->info.map_fingerprint, h->map_fingerprint,
           sizeof(sg->info.map_fingerprint));

    const uint8_t *camr = (const uint8_t *)Save_Section(r, TAK_SECT_CAMR, NULL, &len);
    if (camr && len >= TAK_CAMR_BYTES) {
        sg->info.cam_x = tak_get_i32(camr + CAMR_X);
        sg->info.cam_y = tak_get_i32(camr + CAMR_Y);
        sg->info.has_camera = 1;
    }

    /* Two installs can serve different terrain under one name, and a
     * save restores exact positions, so loading onto the wrong ground
     * puts units inside hills. The map is named in the refusal because
     * it is the one thing the player can act on. */
    if (!fingerprint_is_absent(sg->info.map_fingerprint)) {
        uint8_t here[TAK_MAP_FINGERPRINT_BYTES];
        if (TAK_MapFingerprint_FromName(sg->info.map_name, here) != 0) {
            set_err(err, err_cap,
                    "This save was played on the map \"%s\", which is not "
                    "installed.", sg->info.map_name);
            Save_ReadClose(sg);
            return NULL;
        }
        if (memcmp(here, sg->info.map_fingerprint, sizeof(here)) != 0) {
            set_err(err, err_cap,
                    "The map \"%s\" on this system is not the one this save "
                    "was played on.", sg->info.map_name);
            Save_ReadClose(sg);
            return NULL;
        }
    }

    return sg;
}

const uint8_t *Save_Thumbnail(TAK_SaveGame *sg, int *w, int *h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (!sg || !sg->reader) return NULL;
    size_t len = 0;
    const uint8_t *p = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_THMB,
                                                     NULL, &len);
    if (!p || len < TAK_THMB_HEADER_BYTES) return NULL;
    int tw = (int)tak_get_u16(p + 0);
    int th = (int)tak_get_u16(p + 2);
    int bpp = p[4];
    if (tw <= 0 || th <= 0 || bpp != 3) return NULL;
    if (len - TAK_THMB_HEADER_BYTES < (size_t)tw * (size_t)th * 3u) return NULL;
    if (w) *w = tw;
    if (h) *h = th;
    return p + TAK_THMB_HEADER_BYTES;
}

const TAK_SaveInfo *Save_Info(const TAK_SaveGame *sg) {
    return sg ? &sg->info : NULL;
}

/* Every definition the save names has to still be here and still be
 * the same, or a unit loads with someone else's statistics. The
 * resolved indices are kept: a unit record names its definition by
 * DEFS ordinal, never by a registry index, because a loose file
 * install or a mod changes the registry order. */
static int check_defs(TAK_SaveGame *sg, char *err, size_t err_cap) {
    uint32_t count = 0;
    uint16_t stored = 0;
    const uint8_t *recs = (const uint8_t *)Save_Records(sg->reader, TAK_SECT_DEFS,
                                                        NULL, &count, &stored);
    if (!recs || stored == 0) {
        set_err(err, err_cap, "This save is missing the list of units it used.");
        return -1;
    }

    size_t strt_len = 0;
    const void *strt = Save_Section(sg->reader, TAK_SECT_STRT, NULL, &strt_len);
    TAK_StringTable *t = strt ? StringTable_Parse(strt, strt_len) : NULL;
    if (!t) {
        set_err(err, err_cap, "This save is missing the names it refers to.");
        return -1;
    }

    tak_free(sg->def_index);
    tak_free(sg->def_kind);
    sg->def_index = (int32_t *)tak_malloc(sizeof(int32_t) * (size_t)count + 1);
    sg->def_kind = (uint8_t *)tak_malloc((size_t)count + 1);
    if (!sg->def_index || !sg->def_kind) {
        set_err(err, err_cap, "Ran out of memory reading the save.");
        StringTable_Free(t);
        return -1;
    }
    sg->def_count = count;

    for (uint32_t i = 0; i < count; i++) {
        uint8_t rec[TAK_DEFS_RECORD_BYTES];
        take_record(rec, sizeof(rec), recs + (size_t)i * stored, stored);

        /* The name belongs to the table, so a message that carries
         * it has to be built before the table is freed. */
        const char *name = StringTable_Get(t, (int)tak_get_u16(rec + DEFS_NAME_IDX));
        uint8_t kind = tak_get_u8(rec + DEFS_KIND);
        uint64_t want = tak_get_u64(rec + DEFS_HASH);
        if (!name) {
            set_err(err, err_cap, "This save refers to a name it does not carry.");
            StringTable_Free(t);
            return -1;
        }

        DefRef ref;
        ref.kind = kind;
        ref.index = (kind == TAK_DEF_KIND_UNIT) ? Units_FindDefByName(name)
                                                : Features_FindByName(name);
        if (ref.index < 0) {
            set_err(err, err_cap,
                    "This save needs \"%s\", which this installation does "
                    "not have.", name);
            StringTable_Free(t);
            return -1;
        }
        uint64_t got = 0;
        if (defref_hash(&ref, &got) != 0 || got != want) {
            set_err(err, err_cap,
                    "\"%s\" has changed since this save was written, so the "
                    "battle would not play out the same way.", name);
            StringTable_Free(t);
            return -1;
        }
        sg->def_index[i] = ref.index;
        sg->def_kind[i] = kind;
    }
    StringTable_Free(t);
    return 0;
}

/* The unit array, its routes and its scripts. Slot i goes back in slot
 * i, dead slots included: that is what keeps every handle the
 * simulation holds pointing at the same thing it did. */
static int apply_units(TAK_SaveGame *sg, char *err, size_t err_cap) {
    uint32_t count = 0;
    uint16_t stored = 0, ver = 0;
    const uint8_t *recs = (const uint8_t *)Save_Records(sg->reader, TAK_SECT_UNIT,
                                                        &ver, &count, &stored);
    if (count != 0 && (!recs || stored == 0)) {
        set_err(err, err_cap, "This save is missing the units it was played with.");
        return -1;
    }
    const TAK_SaveHeader *h = Save_ReaderHeader(sg->reader);
    if (Units_LoadBegin((int)count, h->unit_stable_id_next) != 0) {
        set_err(err, err_cap,
                "This save holds more units than this build can bring up.");
        return -1;
    }
    for (uint32_t i = 0; i < count && stored; i++) {
        uint8_t rec[TAK_UNIT_RECORD_BYTES];
        take_record(rec, sizeof(rec), recs + (size_t)i * stored, stored);
        Unit *u = Units_LoadSlot((int)i);
        if (!u) continue;
        if (decode_unit(u, rec, sg, err, err_cap) != 0) return -1;
        if (u->alive == UNIT_ALIVE_DEAD) continue;
        /* The engine is allocated and bound here and left with all
         * sixteen threads clear. Create is not run: the file carries
         * the threads mid execution and Create would replay its side
         * effects on top of them. */
        if (tak_get_u8(rec + U_HAS_COB) && Units_LoadAttachScript((int)i) <= 0) {
            const UnitDef *d = Units_GetDef(u->def_idx);
            set_err(err, err_cap,
                    "\"%s\" had a running script when this save was written "
                    "and this installation gives it none.",
                    d && d->unitname[0] ? d->unitname : "A unit");
            return -1;
        }
    }

    /* Before 19 a hover attacker kept its point off its target unit. */
    if (ver < 19) {
        int n = 0;
        Unit *all = (Unit *)Units_GetActive(&n);
        for (int i = 0; i < n; i++) {
            Unit *u = &all[i];
            if (u->alive != UNIT_ALIVE_ACTIVE || u->hover_state == UNIT_HOVER_NONE ||
                u->target < 0 || u->target >= n) continue;
            u->hover_x += all[u->target].world_x;
            u->hover_y += all[u->target].world_y;
        }
    }

    size_t len = 0;
    const uint8_t *pth = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_UPTH,
                                                       NULL, &len);
    if (!pth) {
        set_err(err, err_cap, "This save is missing the routes its units were on.");
        return -1;
    }
    Cur pc = { pth, len, 0, 0 };
    if (apply_paths(&pc, (int)count, err, err_cap) != 0) return -1;

    const uint8_t *cb = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_UCOB,
                                                      NULL, &len);
    if (!cb) {
        set_err(err, err_cap, "This save is missing the state of its scripts.");
        return -1;
    }
    Cur cc = { cb, len, 0, 0 };
    if (apply_cob(&cc, (int)count, err, err_cap) != 0) return -1;
    return 0;
}

static int apply_projectiles(TAK_SaveGame *sg, char *err, size_t err_cap) {
    uint32_t count = 0;
    uint16_t stored = 0;
    const uint8_t *recs = (const uint8_t *)Save_Records(sg->reader, TAK_SECT_PROJ,
                                                        NULL, &count, &stored);
    if (!recs && count != 0) {
        set_err(err, err_cap, "This save is missing the shots that were in flight.");
        return -1;
    }
    size_t strt_len = 0;
    const void *strt = Save_Section(sg->reader, TAK_SECT_STRT, NULL, &strt_len);
    TAK_StringTable *t = strt ? StringTable_Parse(strt, strt_len) : NULL;
    if (!t) {
        set_err(err, err_cap, "This save is missing the names it refers to.");
        return -1;
    }

    /* One record per pool slot, so the record count is the pool's high
     * water mark. The hash covers that mark, not just the live ones. */
    Projectile *pool = Units_LoadProjectiles((int)count);
    if (!pool && count > 0) {
        StringTable_Free(t);
        set_err(err, err_cap,
                "This save holds more shots in flight than this build can "
                "bring up.");
        return -1;
    }
    for (uint32_t i = 0; i < count && stored; i++) {
        uint8_t rec[TAK_PROJ_RECORD_BYTES];
        take_record(rec, sizeof(rec), recs + (size_t)i * stored, stored);
        if (!tak_get_u8(rec + P_ALIVE)) continue;
        decode_projectile(&pool[i], rec, t);
    }
    StringTable_Free(t);
    return 0;
}

/* Features and the corpses among them. A corpse keeps the exact spot,
 * facing and tilt of the unit that fell, and its countdown runs in
 * seconds, so a save catches these mid flight. */
static int apply_features(TAK_SaveGame *sg, GameWorld *w, char *err,
                          size_t err_cap) {
    uint32_t count = 0;
    uint16_t stored = 0;
    const uint8_t *recs = (const uint8_t *)Save_Records(sg->reader, TAK_SECT_FEAT,
                                                        NULL, &count, &stored);
    if (!recs && count != 0) {
        set_err(err, err_cap, "This save is missing the features on its map.");
        return -1;
    }
    if ((int)count > w->feature_cap || !w->features) {
        size_t want = (size_t)count ? (size_t)count : 1u;
        struct MapFeature *grown = (struct MapFeature *)tak_realloc(
            w->features, want * sizeof(*w->features));
        if (!grown) {
            set_err(err, err_cap, "Ran out of memory reading the save.");
            return -1;
        }
        w->features = grown;
        w->feature_cap = (int)want;
    }
    for (uint32_t i = 0; i < count && stored; i++) {
        uint8_t rec[TAK_FEAT_RECORD_BYTES];
        take_record(rec, sizeof(rec), recs + (size_t)i * stored, stored);
        decode_feature(&w->features[i], rec, sg);
    }
    w->feature_count = (int)count;
    Features_NoteListReplaced();
    Features_MarkChanged(w);
    return 0;
}

/* Past the definition check the world holds part of a battle. A
 * refusal there puts the loaded flag down, so a caller that shows the
 * message and forgets the teardown gets an inert screen rather than
 * half a battle it can walk around in. The World_End is still the
 * caller's: this module has no platform to release the map with. */
static int apply_refused(GameWorld *w) {
    w->loaded = 0;
    return -1;
}

int Save_Apply(TAK_SaveGame *sg, char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    if (!sg) {
        set_err(err, err_cap, "There is no save to apply.");
        return -1;
    }
    GameWorld *w = World_Get();
    if (!w) {
        set_err(err, err_cap, "The world has to be brought up before a save "
                              "can be applied to it.");
        return -1;
    }
    if (check_defs(sg, err, err_cap) != 0) return -1;

    size_t len = 0;
    const uint8_t *wrld = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_WRLD,
                                                        NULL, &len);
    if (!wrld || len < TAK_WRLD_BYTES) {
        set_err(err, err_cap, "This save is missing the state of its world.");
        return -1;
    }
    w->cfg = sg->info.cfg;
    apply_wrld(wrld, w);
    apply_wrld_console(wrld, len, w);
    apply_wrld_kills(wrld, len, w);
    if (sg->info.has_camera) {
        w->cam_x = sg->info.cam_x;
        w->cam_y = sg->info.cam_y;
    }

    if (apply_units(sg, err, err_cap) != 0) return apply_refused(w);
    /* After the units, whose restore starts the engine tick afresh. */
    Units_SetSimTick(wrld_sim_tick(wrld, len, sg->info.save_kind, w));
    if (apply_projectiles(sg, err, err_cap) != 0) return apply_refused(w);
    if (apply_features(sg, w, err, err_cap) != 0) return apply_refused(w);

    const uint8_t *fog = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_FOGV,
                                                       NULL, &len);
    if (!fog) {
        set_err(err, err_cap, "This save is missing the ground its players "
                              "had explored.");
        return apply_refused(w);
    }
    Cur fc = { fog, len, 0, 0 };
    if (apply_fog(&fc, w, err, err_cap) != 0) return apply_refused(w);

    const uint8_t *occ = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_OCCU,
                                                       NULL, &len);
    if (!occ) {
        set_err(err, err_cap, "This save is missing the ground its units "
                              "were standing on.");
        return apply_refused(w);
    }
    Cur oc = { occ, len, 0, 0 };
    if (apply_occ(&oc, w, err, err_cap) != 0) return apply_refused(w);

    const uint8_t *cmdq = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_CMDQ,
                                                        NULL, &len);
    if (!cmdq) {
        set_err(err, err_cap, "This save is missing the orders its players "
                              "had given.");
        return apply_refused(w);
    }
    Cur qc = { cmdq, len, 0, 0 };
    if (apply_cmdq(&qc, err, err_cap) != 0) return apply_refused(w);

    const uint8_t *econ = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_ECON,
                                                        NULL, &len);
    if (!econ || len < TAK_ECON_BYTES) {
        set_err(err, err_cap, "This save is missing its players' mana.");
        return apply_refused(w);
    }
    apply_econ(econ, &w->economy);
    /* After the pool, whose totals the record carries. A save from
     * before it starts the record afresh. */
    const uint8_t *brec = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_BREC,
                                                        NULL, &len);
    apply_brec(brec, brec ? len : 0, w);

    const uint8_t *ai = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_AIST,
                                                      NULL, &len);
    if (!ai || TAK_AI_LoadState(ai, (unsigned int)len) != 0) {
        set_err(err, err_cap, "This save is missing what its opponents were "
                              "doing.");
        return apply_refused(w);
    }

    /* The loading screen has started the mission's script afresh. What
     * the save holds replaces that, and a save from before missions
     * kept any of it goes on with no script rather than run Start a
     * second time over units that are already there. */
    const uint8_t *mscr = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_MSCR,
                                                        NULL, &len);
    if (mscr) {
        if (MissionScript_LoadState(mscr, (unsigned int)len) != 0) {
            set_err(err, err_cap, "This save is missing what its mission "
                                  "was doing.");
            return apply_refused(w);
        }
    } else if (MissionScript_Active()) {
        MissionScript_End();
    }
    /* A scripted map's rules the same way: the file's are read again by
     * the loading screen, where they had got to comes from the save. */
    const uint8_t *scen = (const uint8_t *)Save_Section(sg->reader, TAK_SECT_SCEN,
                                                        NULL, &len);
    if (scen) {
        if (MapScenario_LoadState(scen, (unsigned int)len) != 0) {
            set_err(err, err_cap, "This save is missing what its map's "
                                  "script was doing.");
            return apply_refused(w);
        }
    } else if (MapScenario_Active()) {
        MapScenario_End();
    }

    /* Last, because the spatial grid reads every restored unit's final
     * position and the caches it drops are the ones built against the
     * world as the loading screen left it. */
    Units_LoadFinish();
    return 0;
}

void Save_ReadClose(TAK_SaveGame *sg) {
    if (!sg) return;
    Save_Close(sg->reader);
    tak_free(sg->def_index);
    tak_free(sg->def_kind);
    tak_free(sg);
}
