/*
 * mission_script.c -- a campaign mission's order lists and map script.
 *
 * See tak_mission_script.h for what the two are. Everything here is
 * simulation state: it is in the hash and in the save.
 */

#include "tak_mission_script.h"
#include "tak_mission.h"
#include "tak_bytes.h"
#include "tak_cob.h"
#include "tak_cob_vm.h"
#include "tak_memory.h"
#include "tak_sim_hash.h"
#include "tak_sim_rand.h"
#include "tak_unit.h"
#include "tak_util.h"

#include <stdio.h>
#include <string.h>

#define MS_CELL          16     /* a script square, in pixels */
#define MS_TICKS_PER_SEC 60
#define MS_MAX_UNITS     TAK_MAX_UNITS
#define MS_PROGRAMS      1024
#define MS_STEPS         16384
#define MS_IDENTS        256
#define MS_IDENT_LEN     32
/* Orders that take no time are worked through in one tick, this many
 * at most so a list of nothing else cannot hold the tick. */
#define MS_STEPS_PER_TICK 16

#define MS_CREATED_BIT 0x80000000u   /* legacy:178229 */

enum {
    MS_STEP_NONE = 0,
    MS_STEP_WAIT,           /* a seconds, b squares to wake at */
    MS_STEP_WAIT_ATTACK,    /* ref ident, or -1 for the unit itself */
    MS_STEP_MOVE,           /* a, b squares */
    MS_STEP_PATROL,         /* a, b squares */
    MS_STEP_ATTACK_TYPE,    /* ref unit type */
    MS_STEP_ATTACK_IDENT,   /* ref ident */
    MS_STEP_ATTACK_PLACE,   /* a, b squares */
    MS_STEP_BUILD,          /* ref unit type, a count, b, c squares */
    MS_STEP_BOARD,          /* ref ident */
    MS_STEP_SELF_DESTRUCT = 11, /* saves keep the numbers, 10 was an `o` step */
    MS_STEP_UNLOAD,         /* a, b squares */
    MS_STEP_SKIP,           /* speed, unknown */
    MS_STEP_CLOAK,
    MS_STEP_RELEASE,        /* `s`: the computer may use the unit again */
    MS_STEP_GUARD           /* ref ident */
};

typedef struct MsStep {
    uint8_t type;
    uint8_t pad;
    int16_t ref;
    int16_t a, b, c;
} MsStep;

typedef struct MsProgram {
    int16_t  unit;          /* -1 when the slot is free */
    uint8_t  started;       /* the order at pc has been given */
    uint8_t  holds;         /* it gives orders, so the computer keeps off */
    uint32_t stable_id;
    uint16_t first, count, pc;
    int16_t  watch;         /* wait-for-attack: whose health is marked */
    int32_t  wait_left;
    int32_t  mark;
    /* A patrol too long for the unit's queue has started 2, its place round
     * the route in watch and the place it began in wait_left and mark. */
} MsProgram;

typedef struct MsTrigger {
    uint8_t used;
    uint8_t round;
    int16_t x, z, x2, z2;
    int32_t radius;
} MsTrigger;

static struct {
    int        active;
    int        local_player;
    int        unit_limit;
    int        verdict;
    int        done_orders;
    int        shake_magnitude, shake_frames;
    uint32_t   tick;

    CobScript *script;
    int        script_owned;
    CobEngine  engine;
    int        engine_up;

    MsTrigger  trigger[TAK_MS_TRIGGERS];
    uint32_t   unit_id[MS_MAX_UNITS];
    uint32_t   unit_bits[MS_MAX_UNITS];
    int16_t    unit_def[MS_MAX_UNITS];     /* -1 when not known */
    uint8_t    unit_owner[MS_MAX_UNITS];

    MsProgram  program[MS_PROGRAMS];
    int16_t    program_of[MS_MAX_UNITS];   /* slot + 1, 0 for none */
    /* The stable id of a unit a list keeps from the computer player for
     * good, until an `s`, 0 for none (legacy:228755-228765, legacy:8911). */
    uint32_t   held_id[MS_MAX_UNITS];
    MsStep     step[MS_STEPS];
    int        steps_used;

    char       ident[MS_IDENTS][MS_IDENT_LEN];
    int16_t    ident_unit[MS_IDENTS];
    uint32_t   ident_id[MS_IDENTS];
    int        ident_count;
} ms;

static MissionScript_SoundFn g_ms_sound;
static MissionScript_SpawnFn g_ms_spawn;
static MissionScript_ManaFn  g_ms_mana;

/* ── units ────────────────────────────────────────────────────────── */

/* A unit still in the mission, on the map or aboard a transport: the
 * events and ports read only its live flag (legacy:178218-178250,
 * legacy:178769-178810). */
static const Unit *ms_unit(int handle) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    if (!units || handle < 0 || handle >= n) return NULL;
    if (units[handle].alive != UNIT_ALIVE_ACTIVE &&
        units[handle].alive != UNIT_ALIVE_TRANSPORTED) return NULL;
    return &units[handle];
}

static const Unit *ms_unit_of_script(int32_t id) {
    return id > 0 ? ms_unit((int)id - 1) : NULL;
}

/* The unit UnitDestroyed speaks of still answers the ports: the event
 * runs before its record is freed (legacy:227287, legacy:178769-178775).
 * Its type and owner are kept here, since a save or a new unit in the
 * slot may have wiped ours by the time the event runs. */
static int g_ms_going = -1;
static uint32_t g_ms_going_id;

static int ms_is_going(int32_t id) {
    return id > 0 && (int)id - 1 == g_ms_going;
}

static const Unit *ms_unit_to_read(int32_t id) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    if (ms_is_going(id) && g_ms_going < n) return &units[g_ms_going];
    return ms_unit_of_script(id);
}

/* max + min / 4, the original's distance (legacy:254574). */
static int32_t ms_distance(int32_t dx, int32_t dz) {
    if (dx < 0) dx = -dx;
    if (dz < 0) dz = -dz;
    return dz < dx ? (dz >> 2) + dx : (dx >> 2) + dz;
}

static int16_t ms_clamp16(int v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

/* ── idents ───────────────────────────────────────────────────────── */

static int ms_ident_index(const char *name, int create) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < ms.ident_count; i++) {
        if (tak_stricmp(ms.ident[i], name) == 0) return i;
    }
    if (!create || ms.ident_count >= MS_IDENTS) return -1;
    int i = ms.ident_count++;
    memset(ms.ident[i], 0, MS_IDENT_LEN);
    strncpy(ms.ident[i], name, MS_IDENT_LEN - 1);
    ms.ident_unit[i] = -1;
    ms.ident_id[i] = 0;
    return i;
}

static int ms_ident_unit(int index) {
    if (index < 0 || index >= ms.ident_count) return -1;
    int h = ms.ident_unit[index];
    const Unit *u = ms_unit(h);
    if (!u || u->stable_id != ms.ident_id[index]) return -1;
    return h;
}

/* Two units may share a name, and the first placed answers to it
 * (legacy:228197-228238). */
void MissionOrders_NameUnit(const char *ident, int handle) {
    const Unit *u = ms_unit(handle);
    int i = ms_ident_index(ident, 1);
    if (i < 0 || !u || ms_ident_unit(i) >= 0) return;
    ms.ident_unit[i] = (int16_t)handle;
    ms.ident_id[i] = u->stable_id;
}

/* ── order lists ──────────────────────────────────────────────────── */

static void ms_program_free(MsProgram *p) {
    if (p->unit >= 0 && p->unit < MS_MAX_UNITS) ms.program_of[p->unit] = 0;
    p->unit = -1;
}

static void ms_let_go(int handle) {
    if (handle >= 0 && handle < MS_MAX_UNITS) ms.held_id[handle] = 0;
}

/* Close the holes finished lists leave in the step pool. */
static void ms_steps_compact(void) {
    static MsStep packed[MS_STEPS];
    int used = 0;
    for (int i = 0; i < MS_PROGRAMS; i++) {
        MsProgram *p = &ms.program[i];
        if (p->unit < 0) continue;
        memcpy(&packed[used], &ms.step[p->first],
               (size_t)p->count * sizeof(MsStep));
        p->first = (uint16_t)used;
        used += p->count;
    }
    memset(ms.step, 0, sizeof(ms.step));
    memcpy(ms.step, packed, (size_t)used * sizeof(MsStep));
    ms.steps_used = used;
}

static void ms_step_from(const MissionCommand *c, MsStep *s) {
    memset(s, 0, sizeof(*s));
    s->ref = -1;
    s->a = ms_clamp16(c->a);
    s->b = ms_clamp16(c->b);
    s->c = ms_clamp16(c->c);
    switch (c->type) {
    case MISSION_CMD_WAIT:   s->type = MS_STEP_WAIT; break;
    case MISSION_CMD_WAIT_ANIMATION:
        s->type = MS_STEP_WAIT_ATTACK;
        s->ref = ms_clamp16(ms_ident_index(c->text, 1));
        break;
    case MISSION_CMD_MOVE:   s->type = MS_STEP_MOVE; break;
    case MISSION_CMD_PATROL: s->type = MS_STEP_PATROL; break;
    case MISSION_CMD_UNLOAD: s->type = MS_STEP_UNLOAD; break;
    case MISSION_CMD_ATTACK:
        if (!c->text[0]) { s->type = MS_STEP_ATTACK_PLACE; break; }
        /* A unit type when there is one of that name, and an Ident
         * when there is not (legacy:228381-228398). */
        {
            int def = Units_FindDefByName(c->text);
            if (def >= 0) {
                s->type = MS_STEP_ATTACK_TYPE;
                s->ref = ms_clamp16(def);
            } else {
                s->type = MS_STEP_ATTACK_IDENT;
                s->ref = ms_clamp16(ms_ident_index(c->text, 1));
            }
        }
        break;
    case MISSION_CMD_BUILD: {
        int def = Units_FindDefByName(c->text);
        s->type = def >= 0 ? MS_STEP_BUILD : MS_STEP_SKIP;
        s->ref = ms_clamp16(def);
        break;
    }
    case MISSION_CMD_BOARD:
        s->type = MS_STEP_BOARD;
        s->ref = ms_clamp16(ms_ident_index(c->text, 1));
        break;
    case MISSION_CMD_SELF_DESTRUCT: s->type = MS_STEP_SELF_DESTRUCT; break;
    case MISSION_CMD_CLOAK:         s->type = MS_STEP_CLOAK; break;
    case MISSION_CMD_SELECTABLE:    s->type = MS_STEP_RELEASE; break;
    case MISSION_CMD_GUARD:
        s->type = MS_STEP_GUARD;
        s->ref = ms_clamp16(ms_ident_index(c->text, 1));
        break;
    default:                        s->type = MS_STEP_SKIP; break;
    }
}

/* The orders the original queues as a unit mission, which is what
 * takes the unit (legacy:228246-228770). `o`, `c`, `v` and `i` set
 * fields or board at once. */
static int ms_cmd_holds(MissionCommandType t) {
    switch (t) {
    case MISSION_CMD_WAIT: case MISSION_CMD_WAIT_ANIMATION:
    case MISSION_CMD_MOVE: case MISSION_CMD_PATROL: case MISSION_CMD_ATTACK:
    case MISSION_CMD_BUILD: case MISSION_CMD_SELF_DESTRUCT:
    case MISSION_CMD_SELECTABLE: case MISSION_CMD_UNLOAD:
    case MISSION_CMD_GUARD:
        return 1;
    default:
        return 0;
    }
}

int MissionOrders_Give(int handle, const char *text) {
    const Unit *u = ms_unit(handle);
    if (!ms.active || !u || handle >= MS_MAX_UNITS) return 0;
    if (ms.program_of[handle]) {
        ms_program_free(&ms.program[ms.program_of[handle] - 1]);
    }

    MissionCommand *cmds = NULL;
    int n = 0;
    if (Mission_ParseInitialMission(text, &cmds, &n) != 0 || n <= 0) {
        Mission_FreeCommands(cmds);
        return 0;
    }
    if (n > 0xffff) n = 0xffff;
    /* `o` is no step. Each one sets the standing orders as the list is
     * read, so the last holds from the start (legacy:228595). */
    int level = -1, steps = 0, holds = 0, keeps = 0;
    for (int i = 0; i < n; i++) {
        if (cmds[i].type != MISSION_CMD_ORDERS) steps++;
        else if (cmds[i].a >= 0 && cmds[i].a <= 2) level = cmds[i].a;
        holds |= ms_cmd_holds(cmds[i].type);
        keeps |= cmds[i].type == MISSION_CMD_PATROL ||
                 cmds[i].type == MISSION_CMD_GUARD ||
                 cmds[i].type == MISSION_CMD_SELF_DESTRUCT;
    }
    if (ms.steps_used + steps > MS_STEPS) ms_steps_compact();
    int slot = -1;
    for (int i = 0; i < MS_PROGRAMS && slot < 0; i++) {
        if (ms.program[i].unit < 0) slot = i;
    }
    if (steps > 0 && (slot < 0 || ms.steps_used + steps > MS_STEPS)) {
        fprintf(stderr, "Mission: no room for the orders of unit %d\n", handle);
        Mission_FreeCommands(cmds);
        return 0;
    }
    if (level >= 0) Units_OrderSetAggro(handle, level);
    /* A list that gives an order takes the unit from the computer player
     * until it ends. A patrol, a `d` or an attack on a place leaves out the
     * MakeSelectable at its end, so only an `s` gives the unit back
     * (legacy:228755-228765). A guard holds it until its charge is gone. */
    if (keeps) ms.held_id[handle] = u->stable_id;
    if (steps > 0) {
        MsProgram *p = &ms.program[slot];
        memset(p, 0, sizeof(*p));
        p->unit = (int16_t)handle;
        p->holds = (uint8_t)holds;
        p->stable_id = u->stable_id;
        p->first = (uint16_t)ms.steps_used;
        p->count = (uint16_t)steps;
        p->watch = -1;
        for (int i = 0; i < n; i++) {
            if (cmds[i].type != MISSION_CMD_ORDERS)
                ms_step_from(&cmds[i], &ms.step[ms.steps_used++]);
        }
        ms.program_of[handle] = (int16_t)(slot + 1);
    }
    Mission_FreeCommands(cmds);
    return steps;
}

int MissionOrders_Running(int handle) {
    if (handle < 0 || handle >= MS_MAX_UNITS) return 0;
    return ms.program_of[handle] != 0;
}

int MissionOrders_Holds(int handle) {
    const Unit *u = ms.active ? ms_unit(handle) : NULL;
    if (!u || handle >= MS_MAX_UNITS) return 0;
    if (ms.held_id[handle] == u->stable_id) return 1;
    /* A list gives the unit back at its end, and what follows an `s`
     * still runs as it did, so one hand at a time moves it. */
    int slot = ms.program_of[handle];
    return slot && ms.program[slot - 1].holds &&
           ms.program[slot - 1].stable_id == u->stable_id;
}

/* A list that gives an order takes the unit out of its player's hand
 * until its first `s` or its end, which a patrol or a `d` leaves out
 * (legacy:228749-228765, legacy:8911). */
int MissionOrders_Selectable(int handle) {
    const Unit *u = ms.active ? ms_unit(handle) : NULL;
    if (!u || handle >= MS_MAX_UNITS) return 1;
    if (ms.held_id[handle] == u->stable_id) return 0;
    int slot = ms.program_of[handle];
    if (!slot) return 1;
    const MsProgram *p = &ms.program[slot - 1];
    if (!p->holds || p->stable_id != u->stable_id) return 1;
    for (int k = 0; k < p->pc; k++)
        if (ms.step[p->first + k].type == MS_STEP_RELEASE) return 1;
    return 0;
}

/* A list on an attack keeps the unit from its player's orders, a stop
 * among them, though an `s` lets it be selected (seen in the original). */
int MissionOrders_Locked(int handle) {
    const Unit *u = ms.active ? ms_unit(handle) : NULL;
    if (!u || handle >= MS_MAX_UNITS) return 0;
    int slot = ms.program_of[handle];
    if (!slot) return 0;
    const MsProgram *p = &ms.program[slot - 1];
    if (p->stable_id != u->stable_id) return 0;
    uint8_t t = ms.step[p->first + p->pc].type;
    return t == MS_STEP_ATTACK_TYPE || t == MS_STEP_ATTACK_IDENT ||
           t == MS_STEP_ATTACK_PLACE;
}

int MissionOrders_DebugDone(void) { return ms.done_orders; }

static int ms_idle(const Unit *u) {
    return u->cmd_kind == UNIT_CMD_NONE;
}

/* Still on the attack the list gave, on a unit of the type or the one
 * named, -1 for any. A target the unit took for itself is not the list's. */
static int ms_on_list_attack(const Unit *u, int def, int who) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    if (u->cmd_kind != UNIT_CMD_ATTACK || u->attack_explicit != UNIT_ATTACK_HELD ||
        u->target < 0 || u->target >= n) return 0;
    const Unit *t = &units[u->target];
    return t->alive == UNIT_ALIVE_ACTIVE && (def < 0 || (int)t->def_idx == def) &&
           (who < 0 || u->target == who);
}

/* An enemy the unit's side sees, a neutral seat's never, within a
 * straight-line reach: the original looks in its seat's list of enemies
 * in sight (legacy:8939-8950, legacy:20639-20664, the list built at
 * legacy:20511-20520). */
static int ms_enemy_within(const Unit *u, int32_t reach) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int64_t r2 = (int64_t)reach * reach;
    for (int i = 0; i < n; i++) {
        const Unit *o = &units[i];
        if (o->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!Units_PlayersAreEnemies(u->player_id, o->player_id) ||
            Units_HoldsFireOn(u->player_id, o->player_id) ||
            !Units_SideSees(u->player_id, i)) continue;
        int64_t dx = (int64_t)o->world_x - u->world_x;
        int64_t dz = (int64_t)o->world_y - u->world_y;
        if (dx * dx + dz * dz <= r2) return 1;
    }
    return 0;
}

/* The nearest unit of a type this one may attack, or -1
 * (legacy:8963-9031, without the jitter the original adds to the
 * distance). */
static int ms_nearest_of_type(int handle, const Unit *u, int def) {
    int n = 0, best = -1;
    int32_t best_d = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        const Unit *o = &units[i];
        if (o->alive != UNIT_ALIVE_ACTIVE || (int)o->def_idx != def) continue;
        if (o->player_id == u->player_id) continue;
        if (!Units_CanAttackTarget(handle, i)) continue;
        int32_t d = ms_distance(o->world_x - u->world_x,
                                o->world_y - u->world_y);
        if (best < 0 || d < best_d) { best = i; best_d = d; }
    }
    return best;
}

/* Where the run of patrol orders that holds `at` begins and ends. */
static void ms_patrol_run(const MsProgram *p, int at, int *from, int *to) {
    const MsStep *s = &ms.step[p->first];
    int a = at, b = at;
    while (a > 0 && s[a - 1].type == MS_STEP_PATROL) a--;
    while (b + 1 < p->count && s[b + 1].type == MS_STEP_PATROL) b++;
    *from = a;
    *to = b;
}

/* Stop i of a patrol too long for the unit's queue: 0 is the place it
 * began, then the run's points from pc on. */
static void ms_route_stop(const MsProgram *p, int from, int to, int i,
                          int32_t *x, int32_t *y) {
    if (i == 0) {
        *x = p->wait_left;
        *y = p->mark;
        return;
    }
    const MsStep *s = &ms.step[p->first + from +
                               (p->pc - from + i - 1) % (to - from + 1)];
    *x = s->a * MS_CELL;
    *y = s->b * MS_CELL;
}

/* The unit holds a window of such a route, slid on as it goes. Each queued
 * point carries its stop number plus one in heading, so equal points differ. */
static int ms_patrol_slide(MsProgram *p, int handle, const Unit *u) {
    int run = 0;
    while (run < u->leg_count && u->legs[run].kind == UNIT_LEG_PATROL) run++;
    if (run == 0) {
        ms_program_free(p);
        return 0;
    }
    if (u->cmd_kind != UNIT_CMD_PATROL) return 0;
    int from, to;
    ms_patrol_run(p, p->pc, &from, &to);
    int m = to - from + 2;
    int tag = u->legs[0].heading, j;
    int32_t x, y;
    if (tag > 0 && tag <= m) {
        /* The place tells the list's queue from a player's. */
        ms_route_stop(p, from, to, tag - 1, &x, &y);
        if (x != u->legs[0].x || y != u->legs[0].y) return 0;
        j = (tag - 1 + m - 2) % m;
    } else {
        /* One point queued: the unit took the list's next and queued the stop
         * it came from. Unless all three places are the list's, leave it. */
        int32_t ax, ay, bx, by;
        ms_route_stop(p, from, to, p->watch, &ax, &ay);
        ms_route_stop(p, from, to, (p->watch + 1) % m, &bx, &by);
        ms_route_stop(p, from, to, (p->watch + 2) % m, &x, &y);
        if (tag != 0 || run != 1 || x != u->cmd_x || y != u->cmd_y ||
            bx != u->patrol_x || by != u->patrol_y ||
            ax != u->legs[0].x || ay != u->legs[0].y) return 0;
        j = (p->watch + 1) % m;
    }
    if (j == p->watch) return 0;
    p->watch = (int16_t)j;
    for (int i = 0; i < run; i++) {
        int k = (j + 2 + i) % m;
        ms_route_stop(p, from, to, k, &x, &y);
        if (u->legs[i].x != x || u->legs[i].y != y || u->legs[i].heading != k + 1)
            Units_SetPatrolLeg(handle, i, x, y, (uint16_t)(k + 1));
    }
    return 0;
}

/* The move the list gives straight after the move at `at`, or NULL. */
static const MsStep *ms_move_behind(const MsProgram *p, int at) {
    const MsStep *s = &ms.step[p->first + at];
    if (s->type != MS_STEP_MOVE || at + 1 >= p->count) return NULL;
    return s[1].type == MS_STEP_MOVE ? s + 1 : NULL;
}

/* A move the list queues carries this in heading, which a move that does
 * not face has no use for, so a player's move to the same place differs. */
#define MS_LIST_MOVE 0xffffu

/* Queues the move after the one at `at`, behind anything the unit holds. */
static void ms_queue_move_behind(const MsProgram *p, int at, int handle) {
    const MsStep *n = ms_move_behind(p, at);
    if (!n) return;
    UnitMoveLeg leg;
    memset(&leg, 0, sizeof leg);
    leg.kind = UNIT_LEG_MOVE;
    leg.x = n->a * MS_CELL;
    leg.y = n->b * MS_CELL;
    leg.heading = MS_LIST_MOVE;
    Units_OrderLeg(handle, &leg, 1);
}

static int ms_list_move_queued(const Unit *u) {
    for (int i = 0; i < u->leg_count; i++)
        if (u->legs[i].kind == UNIT_LEG_MOVE && u->legs[i].heading == MS_LIST_MOVE &&
            !u->legs[i].face && !u->legs[i].group) return 1;
    return 0;
}

/* The unit has the list's queued move in hand: none is queued any more. */
static int ms_move_taken(const Unit *u, const MsStep *n) {
    return u->cmd_kind == UNIT_CMD_MOVE && u->cmd_x == n->a * MS_CELL &&
           u->cmd_y == n->b * MS_CELL && !ms_list_move_queued(u);
}

/* On its guard of the charge, or on work queued ahead of that guard: a
 * fight or a repair the guard took for itself, or a front-of-queue order. */
static int ms_on_guard(const Unit *u, int charge) {
    if (u->cmd_kind == UNIT_CMD_GUARD) return u->target == charge;
    const Unit *c = ms_unit(charge);
    for (int i = 0; c && i < u->leg_count; i++)
        if (u->legs[i].kind == UNIT_LEG_GUARD)
            return u->legs[i].target == c->stable_id;
    return 0;
}

/* 1 when the order at pc is finished and the list moves on, 2 when the next
 * order is already given. */
static int ms_step_run(MsProgram *p, int handle, const Unit *u) {
    MsStep *s = &ms.step[p->first + p->pc];
    switch (s->type) {
    case MS_STEP_WAIT:
        /* So many seconds, or sooner when an enemy comes within the
         * distance given (legacy:8920-8958). */
        if (!p->started) {
            p->started = 1;
            p->wait_left = (int32_t)s->a * MS_TICKS_PER_SEC;
        }
        if (--p->wait_left <= 0) return 1;
        if (s->b > 0 && ((ms.tick + (uint32_t)handle) % 8u) == 0u &&
            ms_enemy_within(u, (int32_t)s->b * MS_CELL)) return 1;
        return 0;

    case MS_STEP_WAIT_ATTACK: {
        /* Until the named unit is hurt, or this one when none is named
         * (legacy:228706 passes the unit itself as the target). */
        int who = s->ref >= 0 ? ms_ident_unit(s->ref) : handle;
        const Unit *w = ms_unit(who);
        if (!w) return 1;
        if (!p->started || p->watch != who) {
            p->started = 1;
            p->watch = (int16_t)who;
            p->mark = w->health;
            return 0;
        }
        if (w->health < p->mark) return 1;
        p->mark = w->health;
        return 0;
    }

    case MS_STEP_MOVE:
    case MS_STEP_UNLOAD:
    case MS_STEP_ATTACK_PLACE:
        if (!p->started) {
            int took;
            if (s->type == MS_STEP_UNLOAD) {
                took = Units_OrderUnload(handle, s->a * MS_CELL, s->b * MS_CELL);
            } else if (s->type == MS_STEP_ATTACK_PLACE) {
                /* Fires on the place until another order. A unit with no
                 * weapon takes none and skips it (legacy:228354, legacy:186915),
                 * and one that takes it is kept (legacy:228367, legacy:228671). */
                took = Units_OrderAttackGround(handle, s->a * MS_CELL, s->b * MS_CELL);
                if (took) ms.held_id[handle] = u->stable_id;
            } else {
                took = Units_OrderMove(handle, s->a * MS_CELL, s->b * MS_CELL);
            }
            if (!took) return 1;
            p->started = 1;
            /* A move after a move goes queued, as Shift does, so a flyer
             * keeps going through the point, as in the original (D-018). */
            ms_queue_move_behind(p, p->pc, handle);
            return 0;
        }
        {
            /* Done once the unit has taken the queued move up. Its step starts
             * as given, since giving it again clears what a player queued. */
            const MsStep *n = ms_move_behind(p, p->pc);
            if (n && ms_move_taken(u, n)) {
                ms_queue_move_behind(p, p->pc + 1, handle);
                return 2;
            }
            /* Between two legs the unit is idle a tick with the move queued. */
            if (n && ms_list_move_queued(u)) return 0;
        }
        return ms_idle(u);

    case MS_STEP_PATROL: {
        /* The unit takes the run as one queued patrol and goes round it, as in
         * the original. The engine gives a frame none and lets it go. */
        if (p->started == 2) return ms_patrol_slide(p, handle, u);
        if (!Units_OrderPatrol(handle, s->a * MS_CELL, s->b * MS_CELL)) {
            ms_let_go(handle);
        } else {
            /* pc is the run's first point, but for a save an older build left
             * part way round. */
            int from, to, stop = 3;
            ms_patrol_run(p, p->pc, &from, &to);
            for (int k = p->pc == to ? from : p->pc + 1; k != p->pc;
                 k = k == to ? from : k + 1) {
                const MsStep *n = &ms.step[p->first + k];
                UnitMoveLeg leg;
                memset(&leg, 0, sizeof leg);
                leg.kind = UNIT_LEG_PATROL;
                leg.x = n->a * MS_CELL;
                leg.y = n->b * MS_CELL;
                leg.heading = (uint16_t)stop++;
                if (!Units_OrderLeg(handle, &leg, 1) &&
                    u->cmd_kind == UNIT_CMD_PATROL &&
                    u->leg_count >= UNIT_MOVE_LEGS_MAX) {
                    /* The rest stays with the list and slides onto the full
                     * queue. It holds the unit as a list ended here would. */
                    p->started = 2;
                    p->holds = 0;
                    p->watch = 0;
                    p->wait_left = u->patrol_x;
                    p->mark = u->patrol_y;
                    return 0;
                }
            }
        }
        ms_program_free(p);
        return 0;
    }

    case MS_STEP_ATTACK_TYPE:
        /* Every unit of the type in turn until none is left. */
        if (p->started && ms_on_list_attack(u, s->ref, -1)) return 0;
        {
            int t = ms_nearest_of_type(handle, u, s->ref);
            if (t < 0) return 1;
            if (!Units_OrderAttackHeld(handle, t)) return 1;
            p->started = 1;
            return 0;
        }

    case MS_STEP_ATTACK_IDENT: {
        int t = ms_ident_unit(s->ref);
        if (t < 0) return 1;
        if (p->started && ms_on_list_attack(u, -1, t)) return 0;
        if (!Units_OrderAttackHeld(handle, t)) return 1;
        p->started = 1;
        return 0;
    }

    case MS_STEP_BUILD: {
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (d && d->max_velocity <= 0.0f) {
            /* A factory: so many of the thing, and the order lasts until
             * they are made (legacy:228486, legacy:9323-9328). */
            if (!p->started) {
                int count = s->a > 0 ? s->a : 1;
                for (int i = 0; i < count; i++) Units_FactoryEnqueue(handle, s->ref);
                p->started = 1;
                return 0;
            }
            return Units_FactoryQueuedCountForDef(handle, s->ref) == 0;
        }
        if (!p->started) {
            if (!Units_OrderBuild(handle, s->ref, s->b * MS_CELL,
                                  s->c * MS_CELL, 0, 0)) return 1;
            p->started = 1;
            return 0;
        }
        return ms_idle(u);
    }

    case MS_STEP_BOARD: {
        /* Aboard at once (legacy:228557-228561). */
        int carrier = ms_ident_unit(s->ref);
        if (carrier >= 0) Units_BoardAtOnce(handle, carrier);
        return 1;
    }

    case MS_STEP_SELF_DESTRUCT:
        /* The self destruct's death, no blow's (legacy:228524). The engine
         * gives a frame none, and lets the list's hold on it go. */
        if (Units_SelfDestructNow(handle) < 0) ms_let_go(handle);
        ms_program_free(p);
        return 0;

    case MS_STEP_CLOAK:
        /* 'c' sets the cloak order of a unit that can cloak
         * (legacy:228515-228519). */
        (void)Units_OrderCloak(handle, 1);
        return 1;

    case MS_STEP_RELEASE:
        /* The original's MakeSelectable (legacy:228658-228670, legacy:8911). */
        ms_let_go(handle);
        return 1;

    case MS_STEP_GUARD: {
        /* Held while the charge lives, then the unit goes back to its
         * house. An order that replaces the guard ends it sooner. */
        int t = ms_ident_unit(s->ref);
        if (t < 0) { ms_let_go(handle); return 1; }
        if (!p->started) {
            if (Units_OrderGuard(handle, t)) { p->started = 1; return 0; }
        } else if (ms_on_guard(u, t)) {
            return 0;
        }
        ms_let_go(handle);
        ms_program_free(p);
        return 0;
    }

    default:
        return 1;
    }
}

static void ms_orders_tick(void) {
    for (int i = 0; i < MS_PROGRAMS; i++) {
        MsProgram *p = &ms.program[i];
        if (p->unit < 0) continue;
        int handle = p->unit;
        const Unit *u = ms_unit(handle);
        if (!u || u->stable_id != p->stable_id) { ms_program_free(p); continue; }
        for (int k = 0; k < MS_STEPS_PER_TICK; k++) {
            /* Aboard, a wait runs out and the rest holds, to start over
             * once the unit is set down (legacy:182203-182225,
             * legacy:184105-184124). */
            if (u->alive == UNIT_ALIVE_TRANSPORTED &&
                ms.step[p->first + p->pc].type != MS_STEP_WAIT) {
                p->started = 0;
                break;
            }
            int done = ms_step_run(p, handle, u);
            if (!done || p->unit < 0) break;
            ms.done_orders++;
            p->pc++;
            p->started = done == 2;
            if (p->pc >= p->count) { ms_program_free(p); break; }
        }
    }
}

/* ── the map script's host ────────────────────────────────────────── */

static int ms_text_is(const char *text, const char *word, const char **rest) {
    size_t n = strlen(word);
    if (tak_strnicmp(text, word, n) != 0) return 0;
    if (text[n] != '\0' && text[n] != ' ' && text[n] != '\t') return 0;
    const char *r = text + n;
    while (*r == ' ' || *r == '\t') r++;
    if (rest) *rest = r;
    return 1;
}

/* The original has ten seats, and a mission's neutral townsfolk sit in
 * the tenth (legacy:178615). */
static int ms_player_of_script(int32_t p) {
    return (p >= 0 && p < 10) ? (int)p + 1 : -1;
}

static int32_t ms_cmd_create(const char *name, int n_args, const int32_t *a) {
    /* (x, z) for the local player, (player, x, z) for a named one
     * (legacy:178374-178385). */
    int player, x, z;
    if (n_args == 2)      { player = ms.local_player; x = a[0]; z = a[1]; }
    else if (n_args == 3) { player = ms_player_of_script(a[0]); x = a[1]; z = a[2]; }
    else return 0;
    char unitname[32];
    size_t len = 0;
    while (name[len] && name[len] != ' ' && name[len] != '\t' &&
           len + 1 < sizeof(unitname)) { unitname[len] = name[len]; len++; }
    unitname[len] = '\0';
    int def = Units_FindDefByName(unitname);
    if (def < 0 || player < 1) return 0;
    int32_t wx = x * MS_CELL, wz = z * MS_CELL;
    Units_MissionPlacePoint(def, 1, &wx, &wz);
    int handle = Units_Spawn(def, player, Units_PlayerColorIndex(player), wx, wz);
    if (handle < 0) return 0;
    if (g_ms_spawn) g_ms_spawn(handle);
    return handle + 1;
}

static int32_t ms_cmd_set_trigger(int n_args, const int32_t *a) {
    /* (id, x, z, radius) is a circle and (id, x, z, far x, far z) a box
     * (legacy:178631-178652). An id in use is left as it is. */
    if (n_args != 4 && n_args != 5) return 0;
    if (a[0] < 0 || a[0] >= TAK_MS_TRIGGERS) return 0;
    MsTrigger *t = &ms.trigger[a[0]];
    if (t->used) return 0;
    memset(t, 0, sizeof(*t));
    t->used = 1;
    t->x = ms_clamp16(a[1]);
    t->z = ms_clamp16(a[2]);
    if (n_args == 4) { t->round = 1; t->radius = a[3]; }
    else { t->x2 = ms_clamp16(a[3]); t->z2 = ms_clamp16(a[4]); }
    return a[0];
}

static int32_t ms_cmd_remove_trigger(int n_args, const int32_t *a) {
    /* Every unit may hit the id again once it is set anew
     * (legacy:178483-178505). */
    if (n_args < 1 || a[0] < 0 || a[0] >= TAK_MS_TRIGGERS) return 0;
    if (!ms.trigger[a[0]].used) return 0;
    ms.trigger[a[0]].used = 0;
    for (int i = 0; i < MS_MAX_UNITS; i++) ms.unit_bits[i] &= ~(1u << a[0]);
    return 0;
}

static int32_t ms_cmd_set_attribute(const char *what, int n_args,
                                    const int32_t *a) {
    /* legacy:178530-178600. */
    if (n_args != 2 || !ms_unit_of_script(a[0])) return 0;
    int handle = (int)a[0] - 1;
    if (tak_stricmp(what, "HealthPercentage") == 0) {
        Units_SetHealthPercent(handle, (int)a[1]);
    } else if (tak_stricmp(what, "ArmorPercentage") == 0) {
        Units_SetArmorPercent(handle, (int)a[1]);
    } else if (tak_stricmp(what, "AttackPercentage") == 0) {
        Units_SetAttackPercent(handle, (int)a[1]);
    } else if (tak_stricmp(what, "ManaPercentage") == 0) {
        float cur = 0.0f, max = 0.0f;
        if (Units_GetMana(handle, &cur, &max)) {
            Units_DebugSetMana(handle, max * (float)a[1] * 0.01f);
        }
    }
    return 0;
}

static int32_t ms_mission_command(void *user, const char *text,
                                  int n_args, const int32_t *a) {
    const char *rest = NULL;
    (void)user;
    if (ms_text_is(text, "create", &rest)) return ms_cmd_create(rest, n_args, a);
    if (ms_text_is(text, "setmission", &rest)) {
        if (n_args == 1 && ms_unit_of_script(a[0])) {
            MissionOrders_Give((int)a[0] - 1, rest);
        }
        return 0;
    }
    if (ms_text_is(text, "settrigger", NULL)) return ms_cmd_set_trigger(n_args, a);
    if (ms_text_is(text, "removetrigger", NULL)) return ms_cmd_remove_trigger(n_args, a);
    if (ms_text_is(text, "getutype", &rest)) {
        /* Nought is "no such type" (legacy:178512). */
        return Units_FindDefByName(rest) + 1;
    }
    if (ms_text_is(text, "capture", NULL)) {
        /* (unit, player): the unit changes hands and the script gets
         * the new one's number (legacy:178601-178628). */
        if (n_args != 2 || !ms_unit_of_script(a[0])) return 0;
        int player = ms_player_of_script(a[1]);
        if (player < 1) return 0;
        return Units_Capture((int)a[0] - 1, player) + 1;
    }
    if (ms_text_is(text, "screenshake", NULL)) {
        /* (magnitude, milliseconds) (legacy:178524). */
        if (n_args == 2) {
            ms.shake_magnitude = (int)a[0];
            ms.shake_frames = (int)a[1] * MS_TICKS_PER_SEC / 1000;
        }
        return 0;
    }
    if (ms_text_is(text, "setattribute", &rest)) {
        return ms_cmd_set_attribute(rest, n_args, a);
    }
    if (ms_text_is(text, "kill", NULL)) {
        if (n_args >= 1 && ms_unit_of_script(a[0])) {
            Units_DebugKillHandle((int)a[0] - 1);
        }
        return 0;
    }
    if (ms_text_is(text, "attack", NULL)) {
        if (n_args == 2 && ms_unit_of_script(a[0]) && ms_unit_of_script(a[1])) {
            Units_OrderAttackHeld((int)a[0] - 1, (int)a[1] - 1);
        }
        return 0;
    }
    return 0;
}

/* A seat's count falls when a record is freed, so it holds the dying and
 * the unit UnitDestroyed speaks of (legacy:226968-226970, legacy:227378). */
static int32_t ms_player_units(int player) {
    int n = 0, count = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        if (units[i].alive != UNIT_ALIVE_DEAD && units[i].player_id == player)
            count++;
    }
    if (g_ms_going >= 0 && g_ms_going < n && ms.unit_owner[g_ms_going] == player &&
        (units[g_ms_going].alive == UNIT_ALIVE_DEAD ||
         units[g_ms_going].stable_id != g_ms_going_id)) count++;
    return count;
}

/* The map script's GET ports (legacy:178722-178822). */
static int32_t ms_get(void *user, int port, int n_args, const int32_t *args) {
    (void)user;
    int32_t a = n_args > 1 ? args[1] : 0;
    const Unit *u;
    switch (port) {
    case 1:  return (int32_t)(ms.tick / MS_TICKS_PER_SEC);
    case 5:  return ms_player_units(ms_player_of_script(a));
    case 7:  return ms.unit_limit;
    case 30:
        if (ms_is_going(a)) return (int32_t)ms.unit_def[g_ms_going] + 1;
        u = ms_unit_of_script(a);
        return u ? (int32_t)u->def_idx + 1 : 0;
    case 31:
        if (ms_is_going(a) && ms.unit_owner[g_ms_going])
            return (int32_t)ms.unit_owner[g_ms_going] - 1;
        u = ms_unit_of_script(a);
        return u ? (int32_t)u->player_id - 1 : 10;
    case 35: u = ms_unit_to_read(a); return u ? u->world_x / MS_CELL : 0;
    case 36: u = ms_unit_to_read(a); return u ? u->world_y / MS_CELL : 0;
    case 40: {
        int player = ms_player_of_script(a);
        return (g_ms_mana && player > 0) ? g_ms_mana(player) : 0;
    }
    default: return 0;
    }
}

/* Port 2 calls the mission: 1 won, anything else lost (legacy:178706). */
static void ms_set(void *user, int port, int32_t value) {
    (void)user;
    if (port == 2 && ms.verdict == 0) ms.verdict = value ? 1 : -1;
}

static int32_t ms_play_sound(void *user, const char *name, int32_t arg) {
    (void)user;
    if (g_ms_sound && name) g_ms_sound(name, (int)arg);
    return 0;
}

static int ms_in_trigger(const MsTrigger *t, const Unit *u) {
    int32_t x = u->world_x / MS_CELL, z = u->world_y / MS_CELL;
    if (t->round) return ms_distance(x - t->x, z - t->z) <= t->radius;
    return x >= t->x && x <= t->x2 && z >= t->z && z <= t->z2;
}

static void ms_call(const char *name, const int32_t *args, int n_args) {
    if (!ms.engine_up) return;
    Cob_StartThreadByName(&ms.engine, name, args, n_args);
}

/* An event runs as it is called, with no time passing, so its slot is
 * free again for the next one (legacy:178247, legacy:306094-306122). */
static void ms_call_now(const char *name, const int32_t *args, int n_args) {
    if (!ms.engine_up) return;
    if (Cob_StartThreadByName(&ms.engine, name, args, n_args) >= 0) {
        Cob_RunReadyThreads(&ms.engine);
    }
}

/* Units that have gone, units that have come, and who stands where
 * (legacy:178218-178250, legacy:177932). */
static void ms_events(void) {
    int n = 0;
    (void)Units_GetActive(&n);
    if (n > MS_MAX_UNITS) n = MS_MAX_UNITS;
    for (int i = 0; i < MS_MAX_UNITS; i++) {
        const Unit *u = i < n ? ms_unit(i) : NULL;
        if (ms.held_id[i] && (!u || u->stable_id != ms.held_id[i])) ms.held_id[i] = 0;
        if (ms.unit_id[i] && (!u || u->stable_id != ms.unit_id[i])) {
            int32_t args[1] = { i + 1 };
            g_ms_going_id = ms.unit_id[i];
            ms.unit_id[i] = 0;
            ms.unit_bits[i] = 0;
            g_ms_going = i;
            ms_call_now("UnitDestroyed", args, 1);
            g_ms_going = -1;
            ms.unit_def[i] = -1;
            ms.unit_owner[i] = 0;
        }
        if (!u || Units_IsUnderConstruction(i)) continue;
        ms.unit_def[i] = (int16_t)u->def_idx;
        ms.unit_owner[i] = (uint8_t)u->player_id;
        /* A wall is made with a flag that keeps it out of this look: no
         * UnitCreated and no trigger (legacy:226964-226966,
         * legacy:178227-178228). Its UnitDestroyed still comes (legacy:227287). */
        const UnitDef *d = Units_GetDef(u->def_idx);
        int wall = d && d->is_feature;
        if (!ms.unit_id[i]) {
            int32_t args[2] = { i + 1, (int32_t)u->player_id - 1 };
            ms.unit_id[i] = u->stable_id;
            ms.unit_bits[i] = wall ? 0u : MS_CREATED_BIT;
            if (!wall) ms_call_now("UnitCreated", args, 2);
        }
        if (wall) continue;
        for (int t = 0; t < TAK_MS_TRIGGERS; t++) {
            if (!ms.trigger[t].used || (ms.unit_bits[i] & (1u << t))) continue;
            if (!ms_in_trigger(&ms.trigger[t], u)) continue;
            int32_t args[3] = { t, i + 1, (int32_t)u->player_id - 1 };
            ms.unit_bits[i] |= 1u << t;
            ms_call_now("TriggerHit", args, 3);
        }
    }
}

/* ── lifetime ─────────────────────────────────────────────────────── */

static void ms_reset(void) {
    memset(&ms, 0, sizeof(ms));
    for (int i = 0; i < MS_PROGRAMS; i++) ms.program[i].unit = -1;
    for (int i = 0; i < MS_MAX_UNITS; i++) ms.unit_def[i] = -1;
}

static int ms_engine_start(CobScript *script, int owned, int start_index) {
    ms.script = script;
    ms.script_owned = owned;
    if (Cob_EngineInit(&ms.engine, script, 0, NULL) != 0) return -1;
    ms.engine_up = 1;
    Cob_EngineSetHost(&ms.engine, NULL, NULL, ms_get);
    Cob_EngineSetHostSetter(&ms.engine, ms_set);
    Cob_EngineSetHostPlaySound(&ms.engine, ms_play_sound);
    Cob_EngineSetHostRand(&ms.engine, World_ScriptRand);
    Cob_EngineSetHostMissionCommand(&ms.engine, ms_mission_command);
    int32_t args[1] = { start_index };
    ms_call("Start", args, 1);
    return 0;
}

int MissionScript_Begin(const char *stem, int local_player, int start_index) {
    MissionScript_End();
    ms.active = 1;
    ms.local_player = local_player;
    if (!stem || !stem[0]) return 0;
    char path[256];
    snprintf(path, sizeof(path), "missions/missions/%s.cob", stem);
    CobScript *script = NULL;
    if (Cob_Load(&script, path) != 0 || !script) return 0;
    if (ms_engine_start(script, 1, start_index) != 0) {
        Cob_Free(script);
        ms.script = NULL;
        return -1;
    }
    fprintf(stderr, "Mission: map script %s, %u scripts\n", path,
            (unsigned)script->num_scripts);
    return 0;
}

int MissionScript_BeginWith(CobScript *script, int local_player,
                            int start_index) {
    MissionScript_End();
    ms.active = 1;
    ms.local_player = local_player;
    return script ? ms_engine_start(script, 0, start_index) : 0;
}

void MissionScript_End(void) {
    if (ms.engine_up) Cob_EngineFree(&ms.engine);
    if (ms.script && ms.script_owned) Cob_Free(ms.script);
    ms_reset();
}

int MissionScript_Active(void) { return ms.active; }
int MissionScript_HasScript(void) { return ms.engine_up; }
int MissionScript_Verdict(void) { return ms.verdict; }
void MissionScript_SetUnitLimit(int limit) { ms.unit_limit = limit; }

void MissionScript_SetSoundHook(MissionScript_SoundFn fn) { g_ms_sound = fn; }
void MissionScript_SetSpawnHook(MissionScript_SpawnFn fn) { g_ms_spawn = fn; }
void MissionScript_SetManaHook(MissionScript_ManaFn fn) { g_ms_mana = fn; }

int MissionScript_TakeShake(int *magnitude, int *frames) {
    if (ms.shake_frames <= 0 || ms.shake_magnitude <= 0) return 0;
    if (magnitude) *magnitude = ms.shake_magnitude;
    if (frames) *frames = ms.shake_frames;
    ms.shake_magnitude = 0;
    ms.shake_frames = 0;
    return 1;
}

void MissionScript_Tick(void) {
    if (!ms.active) return;
    ms.tick++;
    if (ms.engine_up) {
        ms_events();
        Cob_RunAllThreads(&ms.engine);
    }
    ms_orders_tick();
}

int MissionScript_DebugTrigger(int id, int *x, int *z, int *x2, int *z2,
                               int *radius) {
    if (id < 0 || id >= TAK_MS_TRIGGERS || !ms.trigger[id].used) return 0;
    const MsTrigger *t = &ms.trigger[id];
    if (x) *x = t->x;
    if (z) *z = t->z;
    if (x2) *x2 = t->x2;
    if (z2) *z2 = t->z2;
    if (radius) *radius = t->round ? t->radius : 0;
    return 1;
}

int MissionScript_DebugStatic(int index, int32_t *out) {
    if (!ms.engine_up || !ms.script || index < 0 ||
        (uint32_t)index >= ms.script->num_static_vars) return 0;
    if (out) *out = ms.engine.static_vars[index];
    return 1;
}

/* ── the save and the hash ────────────────────────────────────────── */

#define MS_SAVE_MAGIC_V1 0x3143534du   /* "MSC1", no type or owner per unit */
#define MS_SAVE_MAGIC_V2 0x3243534du   /* "MSC2", no holds */
#define MS_SAVE_MAGIC    0x3343534du   /* "MSC3" */

typedef struct MsOut { uint8_t *p; unsigned len; } MsOut;

static void out_u8(MsOut *o, uint8_t v)   { if (o->p) o->p[o->len] = v; o->len += 1; }
static void out_u16(MsOut *o, uint16_t v) { if (o->p) tak_put_u16(o->p + o->len, v); o->len += 2; }
static void out_u32(MsOut *o, uint32_t v) { if (o->p) tak_put_u32(o->p + o->len, v); o->len += 4; }
static void out_i16(MsOut *o, int16_t v)  { out_u16(o, (uint16_t)v); }
static void out_i32(MsOut *o, int32_t v)  { out_u32(o, (uint32_t)v); }

static int ms_tracked_units(void) {
    int n = 0;
    for (int i = 0; i < MS_MAX_UNITS; i++) if (ms.unit_id[i]) n = i + 1;
    return n;
}

static void ms_write(MsOut *o) {
    out_u32(o, MS_SAVE_MAGIC);
    out_i32(o, ms.verdict);
    out_u32(o, ms.tick);
    out_i32(o, ms.done_orders);
    out_i32(o, ms.shake_magnitude);
    out_i32(o, ms.shake_frames);
    for (int i = 0; i < TAK_MS_TRIGGERS; i++) {
        const MsTrigger *t = &ms.trigger[i];
        out_u8(o, t->used);
        out_u8(o, t->round);
        out_i16(o, t->x);  out_i16(o, t->z);
        out_i16(o, t->x2); out_i16(o, t->z2);
        out_i32(o, t->radius);
    }
    out_u16(o, (uint16_t)ms.ident_count);
    for (int i = 0; i < ms.ident_count; i++) {
        for (int k = 0; k < MS_IDENT_LEN; k++) out_u8(o, (uint8_t)ms.ident[i][k]);
        out_i16(o, ms.ident_unit[i]);
        out_u32(o, ms.ident_id[i]);
    }
    int tracked = ms_tracked_units();
    out_u16(o, (uint16_t)tracked);
    for (int i = 0; i < tracked; i++) {
        out_u32(o, ms.unit_id[i]);
        out_u32(o, ms.unit_bits[i]);
        out_i16(o, ms.unit_def[i]);
        out_u8(o, ms.unit_owner[i]);
    }
    uint16_t live = 0;
    for (int i = 0; i < MS_PROGRAMS; i++) if (ms.program[i].unit >= 0) live++;
    out_u16(o, live);
    for (int i = 0; i < MS_PROGRAMS; i++) {
        const MsProgram *p = &ms.program[i];
        if (p->unit < 0) continue;
        out_i16(o, p->unit);
        out_u8(o, p->started);
        out_u8(o, p->holds);
        out_u32(o, p->stable_id);
        out_u16(o, p->count);
        out_u16(o, p->pc);
        out_i16(o, p->watch);
        out_i32(o, p->wait_left);
        out_i32(o, p->mark);
        for (int k = 0; k < p->count; k++) {
            const MsStep *s = &ms.step[p->first + k];
            out_u8(o, s->type);
            out_i16(o, s->ref);
            out_i16(o, s->a); out_i16(o, s->b); out_i16(o, s->c);
        }
    }
    uint16_t held = 0;
    for (int i = 0; i < MS_MAX_UNITS; i++) if (ms.held_id[i]) held++;
    out_u16(o, held);
    for (int i = 0; i < MS_MAX_UNITS; i++) {
        if (!ms.held_id[i]) continue;
        out_u16(o, (uint16_t)i);
        out_u32(o, ms.held_id[i]);
    }
    out_u8(o, (uint8_t)(ms.engine_up ? 1 : 0));
    if (!ms.engine_up) return;
    uint32_t statics = ms.script ? ms.script->num_static_vars : 0u;
    if (!ms.engine.static_vars) statics = 0;
    out_u32(o, statics);
    for (uint32_t k = 0; k < statics; k++) out_i32(o, ms.engine.static_vars[k]);
    for (int t = 0; t < COB_THREADS_PER_UNIT; t++) {
        const CobThread *th = &ms.engine.threads[t];
        out_u32(o, th->pc);
        out_i32(o, th->sleep_remaining);
        out_u32(o, th->signal_mask);
        out_i32(o, th->return_value);
        out_i16(o, th->wait_piece);
        out_u8(o, (uint8_t)th->wait_child);
        out_u8(o, th->wait_axis);
        out_u8(o, th->wait_kind);
        out_u8(o, th->sp);
        out_u8(o, th->alive);
        out_u8(o, th->has_return_value);
        for (int k = 0; k < COB_THREAD_STACK_DEPTH; k++) out_i32(o, th->stack[k]);
    }
}

unsigned MissionScript_SaveSize(void) {
    MsOut o = { NULL, 0 };
    if (!ms.active) return 0;
    ms_write(&o);
    return o.len;
}

void MissionScript_SaveState(unsigned char *out) {
    MsOut o = { out, 0 };
    if (!ms.active || !out) return;
    ms_write(&o);
}

typedef struct MsIn { const uint8_t *p; unsigned len, at; int bad; } MsIn;

static const uint8_t *in_take(MsIn *in, unsigned n) {
    static const uint8_t zero[8] = { 0 };
    if (in->bad || in->at + n > in->len) { in->bad = 1; return zero; }
    const uint8_t *r = in->p + in->at;
    in->at += n;
    return r;
}
static uint8_t  in_u8(MsIn *in)  { return in_take(in, 1)[0]; }
static uint16_t in_u16(MsIn *in) { return tak_get_u16(in_take(in, 2)); }
static uint32_t in_u32(MsIn *in) { return tak_get_u32(in_take(in, 4)); }
static int16_t  in_i16(MsIn *in) { return (int16_t)in_u16(in); }
static int32_t  in_i32(MsIn *in) { return (int32_t)in_u32(in); }

/* Puts a running mission back. MissionScript_Begin has been called for
 * the same mission first, so the script is loaded and its engine is up,
 * and everything it had begun is replaced by what was saved. */
int MissionScript_LoadState(const unsigned char *data, unsigned len) {
    MsIn in = { data, len, 0, 0 };
    if (!ms.active || !data) return -1;
    uint32_t magic = in_u32(&in);
    if (magic != MS_SAVE_MAGIC && magic != MS_SAVE_MAGIC_V2 &&
        magic != MS_SAVE_MAGIC_V1) return -1;
    ms.verdict = in_i32(&in);
    ms.tick = in_u32(&in);
    ms.done_orders = in_i32(&in);
    ms.shake_magnitude = in_i32(&in);
    ms.shake_frames = in_i32(&in);
    for (int i = 0; i < TAK_MS_TRIGGERS; i++) {
        MsTrigger *t = &ms.trigger[i];
        t->used = in_u8(&in);
        t->round = in_u8(&in);
        t->x = in_i16(&in);  t->z = in_i16(&in);
        t->x2 = in_i16(&in); t->z2 = in_i16(&in);
        t->radius = in_i32(&in);
    }
    int idents = in_u16(&in);
    if (idents > MS_IDENTS) return -1;
    ms.ident_count = idents;
    for (int i = 0; i < idents; i++) {
        for (int k = 0; k < MS_IDENT_LEN; k++) ms.ident[i][k] = (char)in_u8(&in);
        ms.ident[i][MS_IDENT_LEN - 1] = 0;
        ms.ident_unit[i] = in_i16(&in);
        ms.ident_id[i] = in_u32(&in);
    }
    int tracked = in_u16(&in);
    if (tracked > MS_MAX_UNITS) return -1;
    memset(ms.unit_id, 0, sizeof(ms.unit_id));
    memset(ms.unit_bits, 0, sizeof(ms.unit_bits));
    memset(ms.unit_owner, 0, sizeof(ms.unit_owner));
    for (int i = 0; i < MS_MAX_UNITS; i++) ms.unit_def[i] = -1;
    for (int i = 0; i < tracked; i++) {
        ms.unit_id[i] = in_u32(&in);
        ms.unit_bits[i] = in_u32(&in);
        if (magic != MS_SAVE_MAGIC_V1) {
            ms.unit_def[i] = in_i16(&in);
            ms.unit_owner[i] = in_u8(&in);
        }
    }
    for (int i = 0; i < MS_PROGRAMS; i++) ms.program[i].unit = -1;
    memset(ms.program_of, 0, sizeof(ms.program_of));
    ms.steps_used = 0;
    int live = in_u16(&in);
    if (live > MS_PROGRAMS) return -1;
    for (int i = 0; i < live && !in.bad; i++) {
        MsProgram *p = &ms.program[i];
        memset(p, 0, sizeof(*p));
        p->unit = in_i16(&in);
        p->started = in_u8(&in);
        p->holds = magic == MS_SAVE_MAGIC ? in_u8(&in) : 1;
        p->stable_id = in_u32(&in);
        p->count = in_u16(&in);
        p->pc = in_u16(&in);
        p->watch = in_i16(&in);
        p->wait_left = in_i32(&in);
        p->mark = in_i32(&in);
        if (p->unit < 0 || p->unit >= MS_MAX_UNITS || p->pc >= p->count ||
            ms.steps_used + p->count > MS_STEPS ||
            (p->started == 2 && (p->watch < 0 || p->watch > p->count))) {
            p->unit = -1;
            return -1;
        }
        p->first = (uint16_t)ms.steps_used;
        for (int k = 0; k < p->count; k++) {
            MsStep *s = &ms.step[ms.steps_used++];
            memset(s, 0, sizeof(*s));
            s->type = in_u8(&in);
            s->ref = in_i16(&in);
            s->a = in_i16(&in); s->b = in_i16(&in); s->c = in_i16(&in);
        }
        ms.program_of[p->unit] = (int16_t)(i + 1);
    }
    memset(ms.held_id, 0, sizeof(ms.held_id));
    if (magic == MS_SAVE_MAGIC) {
        int held = in_u16(&in);
        if (held > MS_MAX_UNITS) return -1;
        for (int i = 0; i < held && !in.bad; i++) {
            int h = in_u16(&in);
            uint32_t id = in_u32(&in);
            if (h >= MS_MAX_UNITS) return -1;
            ms.held_id[h] = id;
        }
    } else {
        /* An older save kept no holds, and no computer played a mission
         * then: a patrol or an attack on a place there is a list's. */
        int n = 0;
        (void)Units_GetActive(&n);
        for (int i = 0; i < n && i < MS_MAX_UNITS; i++) {
            const Unit *u = ms_unit(i);
            if (u && u->player_id >= 2 && (u->cmd_kind == UNIT_CMD_PATROL ||
                                           u->cmd_kind == UNIT_CMD_ATTACK_GROUND))
                ms.held_id[i] = u->stable_id;
        }
    }
    int had_engine = in_u8(&in);
    if (in.bad) return -1;
    if (!had_engine) return 0;
    uint32_t statics = in_u32(&in);
    uint32_t mine = (ms.engine_up && ms.script && ms.engine.static_vars)
                        ? ms.script->num_static_vars : 0u;
    /* The mission's script is not the one the save was made with. */
    if (!ms.engine_up || statics != mine) return -1;
    for (uint32_t k = 0; k < statics; k++) ms.engine.static_vars[k] = in_i32(&in);
    int alive = 0;
    for (int t = 0; t < COB_THREADS_PER_UNIT; t++) {
        CobThread *th = &ms.engine.threads[t];
        th->pc = in_u32(&in);
        th->sleep_remaining = in_i32(&in);
        th->signal_mask = in_u32(&in);
        th->return_value = in_i32(&in);
        th->wait_piece = in_i16(&in);
        th->wait_child = (int8_t)in_u8(&in);
        th->wait_axis = in_u8(&in);
        th->wait_kind = in_u8(&in);
        th->sp = in_u8(&in);
        th->alive = in_u8(&in);
        th->has_return_value = in_u8(&in);
        for (int k = 0; k < COB_THREAD_STACK_DEPTH; k++) th->stack[k] = in_i32(&in);
        if (th->sp > COB_THREAD_STACK_DEPTH) return -1;
        if (th->alive && th->pc >= ms.script->num_code_words) return -1;
        alive += th->alive ? 1 : 0;
    }
    if (in.bad) return -1;
    ms.engine.active_thread_count = (uint16_t)alive;
    return 0;
}

/* The save's bytes are the state, so they are what is hashed. */
uint32_t TAK_SimHash_Mission(uint32_t h) {
    static uint8_t buf[1 << 19];
    MsOut o = { NULL, 0 };
    if (!ms.active) return h;
    ms_write(&o);
    if (o.len > sizeof(buf)) return TAK_HashU32(h, o.len);
    o.p = buf;
    o.len = 0;
    ms_write(&o);
    unsigned whole = o.len & ~3u;
    for (unsigned i = 0; i < whole; i += 4) h = TAK_HashU32(h, tak_get_u32(buf + i));
    for (unsigned i = whole; i < o.len; i++) h = TAK_HashU32(h, buf[i]);
    return h;
}
