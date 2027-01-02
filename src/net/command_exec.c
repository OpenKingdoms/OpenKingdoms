/*
 * command_exec.c: where a player command becomes a change in the
 * simulation.
 *
 * One ownership check lives here and nowhere else. Every unit a
 * command names has to belong to the seat the server stamped on it,
 * so the order primitives below the check take no owner and no
 * selection, and a client cannot order an army it does not own.
 */

#include "tak_command_exec.h"

#include "tak_battle_config.h"
#include "tak_economy.h"
#include "tak_fog.h"
#include "tak_mission_script.h"
#include "tak_trig.h"
#include "tak_unit.h"
#include "tak_world.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Units a command may reach in one go. The wire caps a command at
 * TAK_COMMAND_MAX_UNITS, and this holds exactly that many. */
static int g_exec_handles[TAK_COMMAND_MAX_UNITS];
/* Where each kept unit stood in the command, for per-unit data. */
static int g_exec_slot[TAK_COMMAND_MAX_UNITS];

static int exec_seat_valid(unsigned seat) {
    return seat >= 1u && seat <= (unsigned)TAK_MAX_PLAYERS;
}

/* The commands that give a unit an order, which a mission list on an
 * attack refuses. */
static int exec_gives_orders(const TAK_GameCommand *cmd) {
    switch (cmd->type) {
        case TAK_CMD_MOVE: case TAK_CMD_MOVE_FORMATION: case TAK_CMD_PATROL:
        case TAK_CMD_ATTACK: case TAK_CMD_ATTACK_GROUND: case TAK_CMD_GUARD:
        case TAK_CMD_REPAIR: case TAK_CMD_RECLAIM: case TAK_CMD_RECLAIM_FEATURE:
        case TAK_CMD_RESURRECT_FEATURE: case TAK_CMD_CAPTURE: case TAK_CMD_LOAD:
        case TAK_CMD_LOAD_UNITS: case TAK_CMD_UNLOAD: case TAK_CMD_STOP:
        case TAK_CMD_SPECIAL_WEAPON: case TAK_CMD_BUILD:
            return 1;
        case TAK_CMD_RALLY:
            /* Without Shift or Ctrl it only sets a factory's rally point. */
            return (cmd->arg & (TAK_CMD_ARG_QUEUE | TAK_CMD_ARG_KEEP |
                                TAK_CMD_ARG_FRONT)) != 0;
        default:
            return 0;
    }
}

/* ── the one ownership check ──────────────────────────────────────
 *
 * Resolve the command's stable ids into slots and drop every unit the
 * stamped seat does not own, and from an order every unit a mission
 * list holds on an attack. Nothing further down this file looks at a
 * seat again. */
static int exec_owned_units(const TAK_GameCommand *cmd) {
    int n = 0;
    for (uint16_t i = 0; i < cmd->unit_count && n < TAK_COMMAND_MAX_UNITS; i++) {
        int h = Units_FindByStableId(cmd->unit_ids[i]);
        if (h < 0) continue;
        if (g_units_get_player(h) != (int)cmd->seat) continue;
        if (exec_gives_orders(cmd) && MissionOrders_Locked(h)) continue;
        g_exec_slot[n] = i;
        g_exec_handles[n++] = h;
    }
    return n;
}

/* A target the command points at, which the seat need not own: you
 * attack an enemy and you heal a friend. -1 when it names none or the
 * unit has gone. */
static int exec_target(const TAK_GameCommand *cmd) {
    return cmd->target_unit_id ? Units_FindByStableId(cmd->target_unit_id) : -1;
}

/* arg as the diplomacy commands pack it: the other seat in the low
 * byte, the new setting in the high byte. */
static int exec_other_seat(const TAK_GameCommand *cmd) {
    unsigned other = cmd->arg & 0xffu;
    return exec_seat_valid(other) ? (int)other : -1;
}

static int exec_flag(const TAK_GameCommand *cmd) {
    return (cmd->arg >> 8) != 0;
}

/* ── the console codes ────────────────────────────────────────────
 *
 * The original ran these on the machine that typed them and let the
 * others find out, which lockstep cannot allow, so each is a command
 * every machine applies. What each changes is the original's handler,
 * found through its command table (legacy:38938-38946). */

/* A campaign mission with at most one human seat, so no peer to forge a
 * code: every machine and a replay read the same seats. */
static int exec_lone_mission(const GameWorld *w) {
    if (!World_IsMission(w)) return 0;
    int humans = 0;
    for (int i = 0; i < TAK_MAX_PLAYERS; i++)
        humans += w->cfg.players[i].kind == TAK_SLOT_HUMAN;
    return humans <= 1;
}

/* A share setting's 16.16, from 0 to 1 as the original insists. */
static int exec_unit_fraction(int32_t v, float *out) {
    if (v < 0 || v > 0x10000) return 0;
    *out = (float)v / 65536.0f;
    return 1;
}

static int exec_console_code(const TAK_GameCommand *cmd, GameWorld *w) {
    int seat = (int)cmd->seat;
    unsigned code = cmd->arg & 0xffu;
    unsigned param = cmd->arg >> 8;
    WorldConsole *c = &w->console;
    /* Refused unless the room turned them on, so a client that sends
     * one anyway changes nothing anywhere. A campaign mission has no room
     * and one typist, whose console let it through in developer mode. */
    if (TAK_ConsoleCodeNeedsRoom(code) && !w->cfg.power_codes && !exec_lone_mission(w))
        return 0;
    switch (code) {
        case TAK_CODE_ATM: {
            /* The pool to its cap, the difference counted as earned. */
            const PlayerEconomy *e = &w->economy.players[seat - 1];
            float room = (float)e->max_mana - e->mana;
            if (room > 0.0f) Economy_EarnF(&w->economy, seat, room);
            return 1;
        }
        case TAK_CODE_RADAR:
            c->radar[seat] = !c->radar[seat];
            return 1;
        case TAK_CODE_VIEW:
            /* Only a seat that plays can be looked through, and the
             * seat's own number goes back to its own view. */
            if (!exec_seat_valid(param)) return 0;
            if (w->cfg.players[param - 1].kind == TAK_SLOT_CLOSED) return 0;
            c->view[seat] = (uint8_t)(param == (unsigned)seat ? 0 : param);
            return 1;
        case TAK_CODE_LOS:
            if (param == TAK_CODE_LOS_OFF) w->cfg.line_of_sight = 0;
            else if (param == TAK_CODE_LOS_ON) w->cfg.line_of_sight = 1;
            else w->cfg.line_of_sight = !w->cfg.line_of_sight;
            Fog_Refresh(w);
            return 1;
        case TAK_CODE_MAPPING:
            w->cfg.map_revealed = !w->cfg.map_revealed;
            Fog_Refresh(w);
            return 1;
        case TAK_CODE_NOW_I_SEE:
            w->cfg.line_of_sight = 0;
            w->cfg.map_revealed = 1;
            Fog_Refresh(w);
            return 1;
        case TAK_CODE_DOUBLE_SHOT:
            c->double_shot = !c->double_shot;
            if (c->double_shot) c->half_shot = 0;
            return 1;
        case TAK_CODE_HALF_SHOT:
            c->half_shot = !c->half_shot;
            if (c->half_shot) c->double_shot = 0;
            return 1;
        case TAK_CODE_MANA_ME:
        case TAK_CODE_NO_MANA: {
            /* The original fills or empties the typist's selection,
             * which arrives here as the command's units. */
            int n = exec_owned_units(cmd);
            for (int i = 0; i < n; i++)
                Units_FillOwnMana(g_exec_handles[i], code == TAK_CODE_MANA_ME);
            return 1;
        }
        case TAK_CODE_I_WIN:
            /* Every seat the typist is at war with loses its army. */
            for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
                if (p == seat || !Units_PlayersAreEnemies(seat, p)) continue;
                Units_KillAllOf(p);
                w->stats[p].eliminated = 1;
            }
            /* The battle ends on the spot, not on the unit count, and
             * the verdict reads the call this same tick. */
            if (!c->called[seat]) c->called[seat] = 1;
            return 1;
        case TAK_CODE_I_LOSE:
            Units_KillAllOf(seat);
            w->stats[seat].eliminated = 1;
            if (!c->called[seat]) c->called[seat] = -1;
            return 1;
        case TAK_CODE_KILL:
            Units_KillAllOf(0);
            return 1;
        case TAK_CODE_SHARE_LIMIT:
            return exec_unit_fraction(cmd->target_x, &c->share_limit[seat]);
        case TAK_CODE_SHARE_PCT:
            return exec_unit_fraction(cmd->target_x, &c->share_pct[seat]);
        case TAK_CODE_AI: {
            /* +AI: the computer leaves the seat or takes it, as when a
             * player drops in or out. */
            if (!exec_seat_valid(param) || w->resigned[param]) return 0;
            PlayerSlot *slot = &w->cfg.players[param - 1];
            if (slot->kind == TAK_SLOT_AI) {
                slot->kind = TAK_SLOT_HUMAN;
                Units_EndComputerFights((int)param);
            } else if (slot->kind == TAK_SLOT_HUMAN) {
                slot->kind = TAK_SLOT_AI;
            } else {
                return 0;
            }
            return 1;
        }
        case TAK_CODE_UNIT: {
            /* +UNITNAME: finished units of that type at the point, for
             * the seat named, set out in a square. */
            int def = (int)cmd->build_type_id;
            unsigned owner = cmd->target_unit_id;
            int n = param ? (int)param : 1;
            if (!Units_GetDef(def) || !exec_seat_valid(owner) ||
                w->cfg.players[owner - 1].kind == TAK_SLOT_CLOSED ||
                w->resigned[owner] || n > TAK_CODE_UNIT_MAX)
                return 0;
            int cols = 1;
            while (cols * cols < n) cols++;
            /* Spaced by the cells the unit blocks with, from its move
             * class, and a ship's hull, which spawns lying north to south.
             * A hull no longer than its beam is a circle of that radius. */
            int fx = 1, fz = 1, fore = 0, aft = 0, beam = 0;
            Units_DefMobileFootprint(def, &fx, &fz);
            int32_t gap_x = (fx > fz ? fx : fz) * 16, gap_y = gap_x;
            if (Units_DefHull(def, &fore, &aft, &beam)) {
                int32_t len = fore + aft > 2 * beam ? fore + aft : 2 * beam;
                if (2 * beam > gap_x) gap_x = 2 * beam;
                if (len > gap_y) gap_y = len;
            }
            /* 8 px between bodies. */
            gap_x += 8;
            gap_y += 8;
            int32_t gap = gap_x > gap_y ? gap_x : gap_y;
            int made = 0;
            for (int k = 0; k < n; k++) {
                int64_t x = (int64_t)cmd->target_x + (k % cols) * gap_x - (cols - 1) * gap_x / 2;
                int64_t y = (int64_t)cmd->target_y + (k / cols) * gap_y - (cols - 1) * gap_y / 2;
                if (x < 16) x = 16;
                if (y < 16) y = 16;
                if (x > w->map_pixels_w - 16) x = w->map_pixels_w - 16;
                if (y > w->map_pixels_h - 16) y = w->map_pixels_h - 16;
                /* Round what stands there already. The first unit with no spot
                 * ends the batch, so a point with no room costs one search. */
                int32_t sx, sy;
                if (!Units_NearestFreeSpot(def, (int32_t)x, (int32_t)y,
                                           cols * gap + 128, &sx, &sy))
                    break;
                if (Units_Spawn(def, (int)owner, Units_PlayerColorIndex((int)owner),
                                sx, sy) >= 0) made++;
            }
            return made > 0;
        }
        default:
            return 0;
    }
}

/* ── the seat-wide commands ───────────────────────────────────────── */

static int exec_seat_command(const TAK_GameCommand *cmd, GameWorld *w) {
    int seat = (int)cmd->seat;
    switch (cmd->type) {
        case TAK_CMD_ALLIANCE: {
            int other = exec_other_seat(cmd);
            if (other < 0 || other == seat) return 0;
            w->allied[seat][other] = (uint8_t)exec_flag(cmd);
            return 1;
        }
        case TAK_CMD_SHARE_VISION: {
            int other = exec_other_seat(cmd);
            if (other < 0 || other == seat) return 0;
            w->share_vision[seat][other] = (uint8_t)exec_flag(cmd);
            return 1;
        }
        case TAK_CMD_SHARE_UNITS: {
            int other = exec_other_seat(cmd);
            if (other < 0 || other == seat) return 0;
            w->share_units[seat][other] = (uint8_t)exec_flag(cmd);
            return 1;
        }
        case TAK_CMD_SHARE_MANA: {
            int other = exec_other_seat(cmd);
            if (other < 0 || other == seat) return 0;
            w->share_mana[seat][other] = (uint8_t)exec_flag(cmd);
            return 1;
        }
        case TAK_CMD_MANA_GIFT: {
            int other = exec_other_seat(cmd);
            if (other < 0 || other == seat) return 0;
            /* target_x is 16.16, so a gift is exact on every machine
             * however the sender's slider rounded it. Any amount above
             * 0 goes, fractions too. */
            if (cmd->target_x <= 0) return 0;
            /* What the giver holds and the receiver has room for goes,
             * the rest stays with the giver (legacy:206055-206087). */
            return Economy_Transfer(&w->economy, seat, other,
                                    (float)cmd->target_x / 65536.0f) > 0.0f;
        }
        case TAK_CMD_RESIGN:
            if (w->resigned[seat]) return 0;
            w->resigned[seat] = 1;
            return 1;
        case TAK_CMD_POWER_CODE:
            return exec_console_code(cmd, w);
        default:
            return 0;
    }
}

/* Who plays a seat. The match makes this from the relay's own entry in
 * a turn, so every machine hands the seat over on the same tick and the
 * computer thinks for it up to that tick and not after. */
static int exec_seat_control(const TAK_GameCommand *cmd, GameWorld *w) {
    int seat = (int)cmd->seat;
    PlayerSlot *slot = &w->cfg.players[seat - 1];
    switch (cmd->arg) {
        case TAK_SEAT_TO_COMPUTER:
            if (slot->kind != TAK_SLOT_HUMAN || w->resigned[seat]) return 0;
            slot->kind = TAK_SLOT_AI;
            return 1;
        case TAK_SEAT_TO_HUMAN:
            if (slot->kind != TAK_SLOT_AI) return 0;
            slot->kind = TAK_SLOT_HUMAN;
            Units_EndComputerFights(seat);
            return 1;
        case TAK_SEAT_ARMY_REMOVED:
            /* The original took a departed player's army off the map. */
            Units_KillAllOf(seat);
            w->stats[seat].eliminated = 1;
            w->resigned[seat] = 1;
            return 1;
        case TAK_SEAT_RESIGNED:
            if (w->resigned[seat]) return 0;
            w->resigned[seat] = 1;
            return 1;
        default:
            return 0;
    }
}

/* ── the unit commands ────────────────────────────────────────────── */

/* A Shift order goes behind what the unit holds, a Ctrl one replaces
 * the order in hand and keeps the rest. 0 for neither. */
static int g_exec_mode;

/* The orders that take TAK_CMD_ARG_FRONT: those a unit can queue. */
static int exec_takes_front(int type) {
    switch (type) {
        case TAK_CMD_MOVE: case TAK_CMD_ATTACK: case TAK_CMD_ATTACK_GROUND:
        case TAK_CMD_PATROL: case TAK_CMD_GUARD: case TAK_CMD_REPAIR:
        case TAK_CMD_RECLAIM: case TAK_CMD_RECLAIM_FEATURE:
        case TAK_CMD_RESURRECT_FEATURE: case TAK_CMD_CAPTURE:
        case TAK_CMD_UNLOAD: case TAK_CMD_SPECIAL_WEAPON: case TAK_CMD_RALLY:
        case TAK_CMD_BUILD:
            return 1;
        default:
            return 0;
    }
}

static int exec_mode(const TAK_GameCommand *cmd) {
    if ((cmd->arg & TAK_CMD_ARG_FRONT) && exec_takes_front(cmd->type))
        return UNIT_ORDER_FRONT;
    if (cmd->arg & TAK_CMD_ARG_QUEUE) return 1;
    if (cmd->arg & TAK_CMD_ARG_KEEP) return UNIT_ORDER_KEEP;
    return 0;
}

static int exec_leg(int handle, int kind, const TAK_GameCommand *cmd,
                    int target) {
    UnitMoveLeg leg;
    memset(&leg, 0, sizeof leg);
    leg.kind = (uint8_t)kind;
    leg.x = cmd->target_x;
    leg.y = cmd->target_y;
    leg.target = target >= 0 ? Units_GetStableId(target) : 0u;
    if (kind == UNIT_LEG_BUILD) {
        leg.def = (int16_t)cmd->build_type_id;
        leg.facing = (uint8_t)(cmd->arg & 3u);
        leg.endless = (cmd->arg & TAK_CMD_ARG_ENDLESS) ? 1 : 0;
    }
    return Units_OrderLeg(handle, &leg, g_exec_mode);
}

static const UnitDef *exec_def(int handle) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    return handle >= 0 && handle < n ? Units_GetDef(units[handle].def_idx) : NULL;
}

/* Where slot number `slot` of a flock lies round (x, y), kept on the map:
 * slot 0 on the point and ring r, of 6r slots, r spacings out. */
static void exec_air_slot(int slot, int spacing, int32_t *x, int32_t *y) {
    if (slot <= 0 || spacing <= 0) return;
    /* Ring r starts at slot 1 + 3r(r - 1). */
    int r = 1;
    while (1 + 3 * r * (r + 1) <= slot) r++;
    int j = slot - (1 + 3 * r * (r - 1));
    float a = 6.2831853f * (float)j / (float)(6 * r);
    float reach = (float)(r * spacing);
    const GameWorld *w = World_Get();
    int64_t nx = (int64_t)*x + (int32_t)floorf(tak_sinf(a) * reach + 0.5f);
    int64_t ny = (int64_t)*y + (int32_t)floorf(-tak_cosf(a) * reach + 0.5f);
    int64_t max_x = w && w->map_pixels_w > 0 ? w->map_pixels_w - 1 : INT32_MAX;
    int64_t max_y = w && w->map_pixels_h > 0 ? w->map_pixels_h - 1 : INT32_MAX;
    *x = (int32_t)(nx < 0 ? 0 : nx > max_x ? max_x : nx);
    *y = (int32_t)(ny < 0 ? 0 : ny > max_y ? max_y : ny);
}

/* Flyers sent to one point each take a slot round it, where the original
 * has them contend for the point (M-017). Gives the slots' spacing, a
 * footprint and a cell, or 0 with under two flyers in the command. */
static int exec_air_group(int count) {
    int flyers = 0, widest = 1;
    for (int i = 0; i < count; i++) {
        const UnitDef *d = exec_def(g_exec_handles[i]);
        if (!d || !d->can_fly) continue;
        flyers++;
        if (d->footprint_x > widest) widest = d->footprint_x;
        if (d->footprint_z > widest) widest = d->footprint_z;
    }
    return flyers < 2 ? 0 : widest * 16 + 16;
}

/* A plain move for one unit of a command, a flyer of a group to its
 * slot. *next is the next slot to deal. */
static int exec_plain_move(int handle, const TAK_GameCommand *cmd, int mode,
                           int spacing, int *next) {
    TAK_GameCommand c = *cmd;
    const UnitDef *d = exec_def(handle);
    if (spacing > 0 && d && d->can_fly)
        exec_air_slot((*next)++, spacing, &c.target_x, &c.target_y);
    return mode ? exec_leg(handle, UNIT_LEG_MOVE, &c, -1)
                : Units_OrderMove(handle, c.target_x, c.target_y);
}

/* How many a factory command names, TAK_FACTORY_ALL standing for the
 * original's ten million. */
static int exec_factory_count(const TAK_GameCommand *cmd) {
    unsigned n = cmd->arg & TAK_FACTORY_COUNT_MASK;
    if (n == TAK_FACTORY_ALL) return (int)UNIT_PROD_ENDLESS;
    return n ? (int)n : 1;
}

static int exec_unit_command(const TAK_GameCommand *cmd, int count) {
    int target = exec_target(cmd);
    int applied = 0;
    int mode = exec_mode(cmd);
    g_exec_mode = mode;

    switch (cmd->type) {
        case TAK_CMD_MOVE: {
            int spacing = exec_air_group(count), next = 0;
            for (int i = 0; i < count; i++)
                applied += exec_plain_move(g_exec_handles[i], cmd, mode,
                                           spacing, &next);
            break;
        }
        case TAK_CMD_MOVE_FORMATION: {
            /* The group is the seat's and the number the sender gave the
             * move, so the commands of one big move keep one pace. The
             * pace itself is worked out each tick from those walking. */
            const GameWorld *w = World_Get();
            UnitMoveLeg leg;
            memset(&leg, 0, sizeof leg);
            leg.group = ((uint32_t)cmd->seat << 24) | (cmd->target_unit_id & 0xFFFFFFu);
            leg.paced = (cmd->arg & TAK_FORMATION_GROUP_PACE) ? 1 : 0;
            leg.face = (cmd->arg & TAK_FORMATION_FACE) ? 1 : 0;
            leg.heading = leg.face ? cmd->build_type_id : 0;
            int queued = (cmd->arg & TAK_FORMATION_QUEUE) != 0;
            int64_t max_x = w && w->map_pixels_w > 0 ? w->map_pixels_w - 1 : INT32_MAX;
            int64_t max_y = w && w->map_pixels_h > 0 ? w->map_pixels_h - 1 : INT32_MAX;
            for (int i = 0; i < count; i++) {
                int k = g_exec_slot[i];
                /* Wide enough that no command can wrap it, and on the map. */
                int64_t x = (int64_t)cmd->target_x + cmd->unit_dx[k];
                int64_t y = (int64_t)cmd->target_y + cmd->unit_dy[k];
                leg.x = (int32_t)(x < 0 ? 0 : x > max_x ? max_x : x);
                leg.y = (int32_t)(y < 0 ? 0 : y > max_y ? max_y : y);
                applied += Units_OrderMoveLeg(g_exec_handles[i], &leg, queued);
            }
            break;
        }
        case TAK_CMD_PATROL:
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_PATROL, cmd, -1)
                    : Units_OrderPatrol(g_exec_handles[i],
                                        cmd->target_x, cmd->target_y);
            break;
        case TAK_CMD_ATTACK:
            if (target < 0) break;
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_ATTACK, cmd, target)
                    : Units_OrderAttack(g_exec_handles[i], target);
            break;
        case TAK_CMD_ATTACK_GROUND:
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_ATTACK_GROUND, cmd, -1)
                    : Units_OrderAttackGround(g_exec_handles[i],
                                              cmd->target_x, cmd->target_y);
            break;
        case TAK_CMD_GUARD:
            if (target < 0) break;
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_GUARD, cmd, target)
                    : Units_OrderGuard(g_exec_handles[i], target);
            break;
        case TAK_CMD_REPAIR:
            if (target < 0) break;
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_REPAIR, cmd, target)
                    : Units_OrderRepair(g_exec_handles[i], target);
            break;
        case TAK_CMD_RECLAIM:
            if (target < 0) break;
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_RECLAIM, cmd, target)
                    : Units_OrderReclaim(g_exec_handles[i], target);
            break;
        case TAK_CMD_LOAD: {
            /* One transport among the units picks the target up, and
             * arg bit 0 keeps its earlier pickups (legacy:181670-181671). */
            if (target < 0) break;
            int n = count;
            /* The pickup orders the target too, so a locked one takes
             * nothing. Units that can board and are not transports still
             * walk to it, as on any load. */
            if (MissionOrders_Locked(target)) {
                n = 0;
                for (int i = 0; i < count; i++) {
                    const UnitDef *d = exec_def(g_exec_handles[i]);
                    if (d && (d->cap_flags & UNIT_CAP_TRANSPORT)) continue;
                    g_exec_handles[n++] = g_exec_handles[i];
                }
            }
            if (n > 0)
                applied = Units_OrderLoadGroup(g_exec_handles, n, target,
                                               cmd->arg & 1u);
            break;
        }
        case TAK_CMD_UNLOAD:
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_UNLOAD, cmd, -1)
                    : Units_OrderUnload(g_exec_handles[i],
                                        cmd->target_x, cmd->target_y);
            break;
        case TAK_CMD_STOP:
            for (int i = 0; i < count; i++)
                applied += Units_OrderStop(g_exec_handles[i]);
            break;
        case TAK_CMD_SET_AGGRO:
            for (int i = 0; i < count; i++)
                applied += Units_OrderSetAggro(g_exec_handles[i], (int)cmd->arg);
            break;
        case TAK_CMD_SET_WEAPON:
            for (int i = 0; i < count; i++)
                applied += Units_OrderSwitchWeapon(g_exec_handles[i],
                                                   (int)cmd->arg);
            break;
        case TAK_CMD_SPECIAL_WEAPON:
            /* Slot 2 is the special one. With a unit under the click the
             * shot follows on the next combat tick, and with none the
             * units walk to the spot, as the cursor always has. */
            for (int i = 0; i < count; i++) {
                int h = g_exec_handles[i];
                if (mode) {
                    applied += exec_leg(h, UNIT_LEG_SPECIAL, cmd, target);
                    continue;
                }
                Units_OrderSetWeaponSlot(h, 2);
                applied += target >= 0
                         ? Units_OrderAttack(h, target)
                         : Units_OrderMove(h, cmd->target_x, cmd->target_y);
            }
            break;
        case TAK_CMD_RECLAIM_FEATURE:
            if (cmd->arg & TAK_CMD_ARG_AREA) {
                /* A dragged sweep clears its box one thing at a time
                 * (legacy:187201-187210). */
                UnitMoveLeg leg;
                memset(&leg, 0, sizeof leg);
                leg.kind = UNIT_LEG_SWEEP_AREA;
                leg.x = cmd->target_x;
                leg.y = cmd->target_y;
                leg.heading = cmd->build_type_id;
                for (int i = 0; i < count; i++)
                    applied += Units_OrderLeg(g_exec_handles[i], &leg, mode);
                break;
            }
            /* The sweep resolves on the map cell first and on what
             * stands there second, once per unit ordered
             * (legacy:187131-187199). Deciding here, on the tick, is
             * what keeps the choice the same on every machine. */
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_SWEEP, cmd, target)
                    : Units_OrderReclaimFeature(g_exec_handles[i],
                                                cmd->target_x,
                                                cmd->target_y,
                                                target);
            break;
        case TAK_CMD_RESURRECT_FEATURE:
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_RAISE, cmd, -1)
                    : Units_OrderResurrectFeature(g_exec_handles[i],
                                                  cmd->target_x,
                                                  cmd->target_y);
            break;
        case TAK_CMD_GATE:
            for (int i = 0; i < count; i++) {
                if (Units_OnOffState(g_exec_handles[i]) < 0) continue;
                Units_SetOnOff(g_exec_handles[i], cmd->arg != 0);
                applied++;
            }
            break;
        case TAK_CMD_BUILD: {
            /* Every walker named that can build it takes it, as the original
             * orders each selected builder (legacy:39198-39256), else the
             * first structure that can. */
            int def = (int)cmd->build_type_id;
            int walkers = 0;
            for (int i = 0; i < count; i++)
                walkers += Units_BuildOrderTaker(g_exec_handles[i], def, 0) ==
                           UNITS_BUILD_TAKER_WALKS;
            /* In a group each takes only a type its own menu offers. */
            int own_list = walkers > 1;
            for (int pass = UNITS_BUILD_TAKER_WALKS;
                 pass <= UNITS_BUILD_TAKER_STRUCTURE && !applied; pass++) {
                for (int i = 0; i < count; i++) {
                    if (Units_BuildOrderTaker(g_exec_handles[i], def, own_list) != pass)
                        continue;
                    int took = mode
                        ? exec_leg(g_exec_handles[i], UNIT_LEG_BUILD, cmd, -1)
                        : Units_OrderBuild(g_exec_handles[i], def,
                                           cmd->target_x, cmd->target_y,
                                           (int)(cmd->arg & 3u),
                                           (cmd->arg & TAK_CMD_ARG_ENDLESS) != 0);
                    if (!took) continue;
                    applied++;
                    if (pass == UNITS_BUILD_TAKER_STRUCTURE) break;
                }
            }
            break;
        }
        case TAK_CMD_FACTORY_ENQUEUE: {
            int n = exec_factory_count(cmd);
            int unfinished = (cmd->arg & TAK_FACTORY_UNFINISHED) != 0;
            for (int i = 0; i < count; i++)
                applied += Units_FactoryAdd(g_exec_handles[i],
                                            (int)cmd->build_type_id, n,
                                            unfinished) == 0;
            break;
        }
        case TAK_CMD_FACTORY_DEQUEUE: {
            int n = exec_factory_count(cmd);
            for (int i = 0; i < count; i++)
                applied += Units_FactoryRemove(g_exec_handles[i],
                                               (int)cmd->build_type_id, n) == 0;
            break;
        }
        case TAK_CMD_FACTORY_CANCEL:
            for (int i = 0; i < count; i++)
                applied += Units_FactoryCancelCurrent(g_exec_handles[i]) == 0;
            break;
        case TAK_CMD_RALLY:
            for (int i = 0; i < count; i++) {
                if (mode) {
                    applied += exec_leg(g_exec_handles[i], UNIT_LEG_MOVE, cmd, -1);
                    continue;
                }
                Units_FactorySetRally(g_exec_handles[i],
                                      cmd->target_x, cmd->target_y);
                applied++;
            }
            break;
        case TAK_CMD_GIVE_UNITS: {
            /* The original's own player action (legacy:155766-155797).
             * arg names the seat receiving. */
            int other = exec_other_seat(cmd);
            if (other < 0 || other == (int)cmd->seat) break;
            int color = Units_PlayerColorIndex(other);
            int live = 0;
            const Unit *units = Units_GetActive(&live);
            for (int i = 0; i < count; i++) {
                /* A transport with riders stays where it is (legacy:155789). */
                if (units[g_exec_handles[i]].cargo_count > 0) continue;
                /* Nor one the receiver owns totalallowed of already. */
                if (Units_TypeCapReached(other, units[g_exec_handles[i]].def_idx))
                    continue;
                Units_SetOwner(g_exec_handles[i], other, color);
                applied++;
            }
            break;
        }
        case TAK_CMD_LOAD_UNITS: {
            /* unit_ids[0] is the transport. When the check dropped it the
             * riders have no one to board. */
            int carrier = Units_FindByStableId(cmd->unit_ids[0]);
            if (count < 2 || g_exec_handles[0] != carrier) break;
            applied = Units_OrderLoadList(carrier, g_exec_handles + 1,
                                          count - 1, cmd->arg & 1u);
            break;
        }
        case TAK_CMD_CAPTURE:
            /* The attack, for the units that carry cancapture. The
             * mind control shot does the taking (legacy:247761). */
            if (target < 0) break;
            for (int i = 0; i < count; i++)
                applied += mode
                    ? exec_leg(g_exec_handles[i], UNIT_LEG_CAPTURE, cmd, target)
                    : Units_OrderCapture(g_exec_handles[i], target);
            break;
        case TAK_CMD_SELF_DESTRUCT:
            applied = Units_ToggleSelfDestruct(g_exec_handles, count);
            break;
        case TAK_CMD_CLOAK:
            for (int i = 0; i < count; i++)
                applied += Units_OrderCloak(g_exec_handles[i], cmd->arg != 0);
            break;
        case TAK_CMD_WAIT:
            /* Declared on the wire, not yet simulated. Refusing it
             * everywhere alike is what keeps the machines in step. */
            break;
        default:
            break;
    }
    return applied;
}

int TAK_CommandExec_Apply(const TAK_GameCommand *cmd) {
    if (!cmd) return 0;
    if (!TAK_CommandTypeIsValid(cmd->type)) return 0;
    if (!exec_seat_valid(cmd->seat)) return 0;
    if (cmd->unit_count > TAK_COMMAND_MAX_UNITS) return 0;

    GameWorld *w = World_Get();
    if (!w) return 0;
    /* A seat that resigned still loses its army when its player goes. */
    if (cmd->type == TAK_CMD_SEAT_CONTROL) return exec_seat_control(cmd, w);
    /* A seat that resigned issues nothing further. */
    if (w->resigned[cmd->seat]) return 0;

    if (!TAK_CommandTypeTakesUnits(cmd->type)) {
        return exec_seat_command(cmd, w);
    }
    int count = exec_owned_units(cmd);
    if (count <= 0) return 0;
    return exec_unit_command(cmd, count);
}
