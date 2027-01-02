#ifndef TAK_NET_PROTOCOL_H
#define TAK_NET_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#include "tak_map_fingerprint.h"

/*
 * The wire between a client and the relay. Design in docs/MULTIPLAYER.md.
 *
 * Framing: one logical message per transport frame, little endian, and
 * every frame starts
 *
 *     u8  type
 *     u16 payload length
 *     payload
 *
 * so a client that does not know a type can skip it by its length. The
 * server refuses anything over TAK_NET_FRAME_MAX.
 *
 * Text fields are fixed width and NUL padded rather than length prefixed,
 * so decoding never allocates and a short or unterminated field from a
 * hostile sender still comes back as a valid C string.
 *
 * Command payloads are opaque to this layer. The relay stamps the seat and
 * copies bytes. It never parses a command, because it holds no simulation,
 * and that also keeps the relay independent of the command wire version.
 */

/* 2: a room's seats and START_GAME carry each seat's claimed start.
 * 3: the room list carries each room's host ping, and nothing else
 * changes, so 2 and 3 share a room. 4: HELLO names the mod set the
 * client plays and the room list carries the host's, with its data
 * fingerprint. 5: the room state names its watchers, a catch up from
 * the turn log comes as fast as it is acknowledged, and a game under
 * way lists a data mismatch as one. 6: a seated JOIN_ROOM may take a
 * computer seat in a match under way when the room has
 * TAK_ROOMF_DROP_IN, and the turn stream carries TAK_SYS_SEAT_TAKEOVER.
 * 7: a GO in the middle of a match restarts the client from the log,
 * and it rebuilds its world, so two worlds that part are resynced
 * rather than halted. 8: HELLO and the room list carry the models in
 * the game folder's objects3d, so a lobby can say that folder is what
 * differs. 9: a world that parts is rebuilt from another client's
 * snapshot (SNAP_REQUEST, SNAP_DATA, SNAP_RESULT) and the turns after it,
 * not from turn 0. 10: a client joining a match under way, to rejoin,
 * drop in or watch, takes a snapshot and the turns after it when
 * START_GAME carries TAK_STARTF_SNAPSHOT, so the relay keeps only a
 * window of the log. 11: a player without the room's map asks the
 * host for it through the relay (MAP_REQUEST, MAP_DATA), the room
 * says whether the host's map may be sent, and each seat says how
 * much of it has come. 2 to 11 share a room. The relay speaks every
 * version and writes each client the one it said hello with. */
#define TAK_NET_PROTOCOL_VERSION      11
#define TAK_NET_PROTOCOL_MIN          1

/* The simulation a client plays, sent as engine_build_id. A room holds
 * players of one value, so a change in what a command means, or in how
 * the simulation plays one out, keeps older clients out in the lobby.
 * 2: a build order carries a facing. 3: factories keep their heading
 * and turned buildings read their unturned orientation. 4: formation
 * moves, with a pace, a heading and a queue. 5: shots meet what they
 * fly into, and a unit lets go of a target its shots cannot reach.
 * 6: a shot never strikes its own shooter, and a flyer holds its fire
 * while it climbs. 7: a building is placed by its own cells, all four
 * corners of each, and keeps off the map's edge row. 8: the unit pool
 * holds 8192, and the state hash counts only the AI groups in use.
 * 9: Shift queues any order, a build button adds five or runs without
 * end, a factory's training survives any order and its products all
 * take its rally and standing orders.
 * 10: melee closes until it can strike, archers draw their targets at
 * random and release at the script's signal, melee looks as far as its
 * weapon reaches, and Crusades units load their own balance.
 * 11: a seat may claim its start position, and the starts are dealt by
 * the original's rule, claims kept and the other open seats in seat
 * order, trading among themselves for random starts. 12: a builder,
 * repairer or guard walks to its work by the planned route and faces
 * it only once there. 13: a building's slope is the spread of its ground
 * cells over the whole footprint, its water cells take none, and a
 * maxslope of 0 allows it only flat ground. 14: veterans hit harder and
 * take less, a unit is born with its file's standing order and holds
 * position without chasing, melee is a weapon's type, a unit in a fight
 * it took on for itself looks again once a wait, and the computer sends
 * its army out offensive. 15: a dequeue sent to a builder that walks
 * takes its buildings of that def off, the one in hand too, and leaves
 * any frame standing. 16: typed + commands run, the power codes and
 * the mana sharing settings as commands every machine applies.
 * 17: the relay's seat entries in a turn change who plays a seat: a
 * player leaving hands the army to the computer or loses it, and a
 * reclaim or a drop in hands a computer seat to a person. 18: the
 * Zhon plants and ruins load, so the maps that place them hold them.
 * 19: a tick starts route searches only until they have opened 24576
 * cells, and the rest search on the ticks after. 20: a ship keeps its
 * hull off other ships' hulls, and a shipyard launches a ship onto clear
 * water and begins the next once the pad is clear (M-012). 21: a unit
 * blocks a building site only on the cells it holds, the ones nearest
 * its centre, so a builder beside a sacred site leaves it free. 22: a
 * script runs until it sleeps, waits or ends within its tick, where it
 * stopped after 200 instructions, so a burning building keeps its pace.
 * 23: a blast reaches half its areaofeffect, measured to each unit's
 * model, with the original's curved falloff, and a shot under 17 that
 * strikes a unit hits it alone. 24: blasts wound scenery and destroy
 * it to its next stage after its death sequence, fire starters set
 * flamable scenery burning to its burnt stage with one spread of
 * sparks, and the wind blows in the map's range, turning the units
 * that hear it. 25: a room or a skirmish may play the remastered
 * battlefield rules (D-036). 26: a finished unit struck down bursts its
 * death weapon as its death ends, on units and scenery alike. 27: under
 * the remastered rules a fire burns on until its spark and spreads. 28:
 * under them the computer sweeps rubble its units are stuck at and steps
 * out of fire. 29: Ctrl on a walking builder's button summons a unit
 * without end, each one stepping off the spot for the next. 30: a
 * builder helps only its own player's frames, and one limited to its
 * build list helps only what it could build itself. 31: flyers in the
 * air step out of each other's cells, end a move on a ring round its
 * point, and land only on clear ground, where they hold their cells.
 * 32: a summons is placed over units and waits for them to leave its
 * spot, and it snaps to its move class's footprint.
 * 33: a mind control shot leads its target by four fifths of its
 * flight, strikes only a unit holding its cell and inside that unit's
 * selection quad, flies its speed along its line, lives its range and
 * ends with its caster. 34: under the remastered rules a burning
 * feature throws four sparks that reach six cells and lean with the
 * wind, at most four catching a frame, and the computer's footing leans
 * toward where a unit is bound.
 * 35: the landing test takes the original's depth window, amphibious
 * and unexplored ground, a stopped flyer flies on before it looks for
 * ground, and a flyer over water flies, hovers, shoots and is shot at
 * over the sea, not over the sea floor. 36: a flyer in the air stands
 * on no build site. 37: under the remastered rules a spark with nothing
 * in its reach never waits for the frame's cap, and the computer's
 * footing leans toward the unit a unit attacks. 38: a Wandering
 * weapon's shot plays its start art, wanders for its duration turning
 * every variationtime and bursts on each frame of it, then plays its
 * end art and is gone. 39: a flyer with hoverattack holds its own
 * bearing round its target at its hoverattackdistance, fires as it
 * flies and steps out and gives up by the hover attack's own rule.
 * 40: a hover attacker wakes on a landed shot only when it did not hurt
 * the other side more than twice its own, and counts its point reached
 * where the walk stops. 41: a shot that strikes its target bursts on the
 * target's body. 42: a fight a unit takes on for itself ends at its
 * maneuverleashlength from where it began and it walks back there, a
 * patrol fights in any stance and goes on from where it broke off, a
 * builder on patrol mends and helps build, and a blade takes no flyer
 * in the air. 43: a guard attacks what hits the unit it guards, mends
 * it, joins its build or repair, and keeps five cells off it, and
 * Ctrl+D self destructs. 44: units with a cloak cost cloak, and a
 * builder sent to a site its side cannot see checks it on arrival.
 * 45: a unit turns onto its target only by turninplacerate or as a
 * hover attacker and fires within its aim tolerance, and freeze and
 * stone shots turn a unit to a statue on a roll. 46: a unit's script
 * reads IN_WATER as 1 while it moves below the sea. 47: a paralyzer
 * holds what it hits instead of wounding it, a weapon fires once its
 * script says it is aimed, and statues take their side's paint.
 * 48: every canfly unit flies and lands, a flyer takes off before it
 * fires, a factory's product walks to a spot of its own, a broom drag
 * clears its box, and a rider boards a flying transport. 49: the
 * computer settles every free pad under cover, holds or presses on
 * after a win, and weighs a troop its profile leaves out like its peers.
 * 50: an aim its script never answers fires after 120 ticks with the
 * unit stopped in reach. 51: a skirmish the player lost plays on after
 * the Defeat banner while two sides still fight, and its statistics
 * wait for the end. 52: a world that parts is rebuilt from another
 * player's snapshot, which every player in the room has to be able to
 * give and take, so an older build is told to reload or update. 53: a
 * match reads its models from the archives alone, never the game
 * folder's objects3d. 54: a hover attacker holds the point it picked and
 * backs off only at a creep, and a flying builder steps out of crowded
 * air and builds on. 55: a shot drawn at an attack-ground point leaves at
 * the script's release, and is called off when the order's point moves
 * out of reach. 56: a mod's sight jammer puts the fog back over the
 * ground round it for its enemies. 57: the Sea Fort and the Floating
 * Tower float, and a sea yard clears its pad and launches ship after ship.
 * 58: any switched unit takes the on and off order, not a gate alone.
 * 59: healing, armour and attack auras work round the units that carry
 * them. 60: a computer cut off by water builds a transport and carries
 * its army over. 61: a building goes up only once its builder stands at
 * the site, and a site nobody has begun holds no cell. 62: a factory
 * opens its yard before it trains and shuts it after, so a unit on its
 * pad can be hit. 63: units aboard a transport stay in the battle, pay
 * into the pool and die with it. 64: a ranged unit walks to where its
 * shots land, a blade takes what walks past, and water and roads set a
 * unit's speed. 65: the computer spaces its base by the original's grid,
 * and a seat on an island keeps crossing. 66: a computer cut off by water
 * fights at sea, sends more boats for a large army, lets a builder ride,
 * and sends no walker at a target it cannot reach by ground. 67: a mod's
 * sight jammer lays a haze on its ground, and one with no script comes on
 * when built. 68: a tick's orders read the ships the last tick left, as
 * a world loaded from its snapshot does. 69: on a move order a unit's
 * weapons take what they pass and fire as it walks. 70: a computer's
 * monarch keeps home when its fall ends the game, and its units switch
 * to the attack that serves the fight. 71: a mission's seats take their
 * own colours, its animals are left alone, its roster bars other units,
 * and its kill keys count down from their number. 72: a unit without
 * weaponswitching fires every weapon at a target of its own, and routes
 * go over a hill they can climb and round bad ground. 73: a unit's queue
 * holds 32 orders, and the Rictus rides the sea surface. 74: a computer's
 * castles train cheap troops when its mana runs short, its units give up
 * a fight at their leash, and Zhon's beast producers are paced. 75: a
 * flyer without hoverattack attacks in runs, a dropped shot falls onto its
 * aim, a flyer on patrol keeps its speed, and a shot waits for its aim. 76:
 * a unit wedged at a ridge or in a pocket is routed out, a tower fires once
 * its turret is on the target, a landing flyer keeps its pose, and a unit's
 * step tests its whole body. 77: a Sea Fort on tight water launches its
 * queue, ships caught bow to bow get past each other, a unit turns onto its
 * work at its own rate, and a Repair Skiff mends a ship hull to hull. 78: a
 * unit script's sleep lasts the original's frames and ends on the tick it
 * runs out. 79: a unit whose script runs its own walk gets no second walk
 * from the engine. 80: a mission's order lists run patrols, attacks on a
 * place, standing orders and placed angles as the original's do. 81: a Shift
 * drag lays a line of buildings, and a summons without end refuses Shift
 * orders. 82: Ctrl+Shift puts an order in front of the queue. 83: a unit
 * stays cloaked by a neutral seat's units. 84: a build frame's Create sees
 * it is a frame, so the frame holds the pose Create gives it. 85: height
 * buys sight, up to twice sightdistance. 86: the computer plays a
 * mission's strategic second seat once order lists let its units go. 87:
 * a scripted map in a match plays its start units and rules. 88: every
 * builder of a group told to build takes the order. 89: a computer cut
 * off by water crosses past waders, with its fleet and safer flights.
 * 90: a type's totalallowed and a mission's maxunits cap the units made.
 * 91: a switch to a different weapon starts that weapon's reload. 92: a
 * flame's harm is a front at weaponvelocity that meets what is in its way
 * and dies out when its emittime is spent. 93: a Guided shot turns after
 * its target at its weapon's turnrate. 94: every shot with a flight leads
 * a moving target, unless its weapon sets dontleadtargets. 95: the
 * +UNITNAME and +AI power codes. 96: a computer cut off by water raises
 * its first transport and saves for it, and builds where it can. 97: a
 * Guided shot turns its whole line at its weapon's turnrate and keeps its
 * speed along it. 98: a veteran pays its weapon's manapershot over its
 * veteran multiplier. 99: a sweep takes a frame for each energy the
 * feature holds, and the feature whites out on its cells before it goes.
 * 100: every self destruct whites out and runs neither Killed nor Dying,
 * and a mission's d order is a self destruct. 101: a flyer in the air
 * flies a course of its own and hooks round onto its point, a guard takes
 * an enemy near it, flyers ordered together take slots, and a flyer
 * climbs and lands 0.5 px a tick. 102: a blade between two ships reaches
 * once their hulls come within half a cell, and a walker closing with a
 * blade does not settle behind a stopped friend. 103: on a mission map a
 * profile weight multiplies the 100 a type starts at, an order list runs
 * to 8191 characters, and a wall hits no map script trigger. 104: every
 * computer weighs by that rule, builds with a builder it captures, and
 * may upgrade a home lodestone. 105: walkers and build sites keep out of
 * the map's border, flyers are held only by the map's edge, and a flyer
 * climbs at a quarter of its speed. 106: a room's enhancements ride in
 * the high half of its options word, so a build that would ignore them is
 * kept out. 107: sight runs in the original's picture rows and shows a
 * unit by the corners of its box, and true 3D sight can be turned on.
 * 108: the map.whole_area enhancement opens the map's border. 109: a
 * mission is won when the second seat's count reaches nought, and lost
 * when the player has no finished unit left to select, walls not counted.
 * 110: a storm deals its blast at its aim point on the original's beat,
 * 20 of its frames after each drop, and a ground shot bursts at the
 * height of its aim point.
 * 111: a blast hurts every unit but the one that fired, and an ally that
 * stops a shot takes it, unless battlefield.friends_spared is on.
 * 112: a rider makes for the point half way to its transport, neither
 * plans a way that leads off from the other, and a pair left out of reach
 * that way plans without the bound.
 * 113: a kill passes its weapon's death type to Killed and Dying, and a
 * body that falls in the sea keeps its cells, sinks and never rots.
 * 114: a hit runs the victim's HitByWeapon.
 * 115: a Standby_wander unit with no order walks about on its own.
 * 116: a unit turns by a random roll within half its buildangle as it
 * is made, however it is made.
 * 117: a mission list's move after a move goes queued, a list's patrol
 * points are queued on the unit at once, a patrol leg with a clear way
 * steers straight and keeps its speed, and a built on patrol point is
 * reached at the original's widened reach, the unit's footprint width
 * times 32 px at a time.
 * 118: a mission list's attack on a unit type takes no order from its
 * player, a player's order ends any other list attack, a list's guard is
 * read and held while its charge lives, and a fight a list's unit takes
 * up goes back to the list's target.
 * 119: a paralyzer lets go of a target it took for itself once that is
 * held.
 * 120: a ship's search keeps off the hulls of ships at rest and of slower
 * ships near it, and a ship held 4 s on the hull of one at rest goes
 * through it by the cells.
 * 121: a mission list's `ma X Z` is an attack move to the square.
 * 122: an earthquake's landing harms nothing and it goes off every
 * shakeduration after.
 * 123: a scripted map's useonlyunits roster holds in a match that plays
 * its script. */
#define TAK_ENGINE_BUILD_ID           123

#define TAK_NET_FRAME_HEADER          3u
#define TAK_NET_FRAME_MAX             65536u
#define TAK_NET_PAYLOAD_MAX           (TAK_NET_FRAME_MAX - TAK_NET_FRAME_HEADER)

#define TAK_NET_SEATS                 8
#define TAK_NET_WATCHERS_MAX          8
#define TAK_NET_SEAT_NONE             0xffu
/* The seat the relay itself speaks on inside a turn bundle. */
#define TAK_NET_SEAT_SERVER           0xffu

#define TAK_NET_NAME_MAX              16   /* the original's 15 plus a NUL */
#define TAK_NET_ROOM_NAME_MAX         32
#define TAK_NET_MAP_NAME_MAX          64   /* matches BattleConfig.map_name */
#define TAK_NET_PASSWORD_MAX          32
#define TAK_NET_KEY_MAX               32   /* server access key */
#define TAK_NET_CODE_LEN              6    /* invite code characters */
#define TAK_NET_CODE_MAX              (TAK_NET_CODE_LEN + 1)
#define TAK_NET_TOKEN_BYTES           16   /* 128 bit device token */
#define TAK_NET_CHAT_MAX              257  /* the original's 256 plus a NUL */
#define TAK_NET_MOTD_MAX              256
#define TAK_NET_SERVER_NAME_MAX       32
#define TAK_NET_TEXT_MAX              64   /* reject detail, edit text */
#define TAK_NET_GROUP_HASHES          5    /* units, weapons, features, scripts, ai */
#define TAK_NET_MOD_NAME_MAX          32   /* a mod set's name, "Vanilla" for none */
#define TAK_NET_MOD_VERSION_MAX       16
/* The map fingerprint is the engine's own, never a second hash. */
#define TAK_NET_FINGERPRINT_BYTES     TAK_MAP_FINGERPRINT_BYTES
#define TAK_NET_ROOMS_PER_LIST        32
/* A map's start positions the lobby may claim, as many as the engine
 * reads from a map. */
#define TAK_NET_STARTS_MAX            8

/* One CMD message holds up to 64 commands inside a 4 KB budget. A move
 * order for 256 units is about a kilobyte, so the budget covers far more
 * than a person can issue in one 50 ms turn, and eight seats of it still
 * fit inside one frame as a turn bundle. */
#define TAK_NET_CMDS_PER_MSG          64
#define TAK_NET_CMD_BYTES_MAX         4096u
#define TAK_NET_TURN_BYTES_MAX        (TAK_NET_SEATS * TAK_NET_CMD_BYTES_MAX)

/* Turn cadence. 3 ticks is 50 ms at 60 Hz, 20 turns a second. */
#define TAK_NET_TURN_TICKS            3
#define TAK_NET_TURN_MS               50
/* Clients hash on ticks divisible by this. */
#define TAK_NET_HASH_TICKS            60

/* ── Message types ──────────────────────────────────────────────────────
 * Grouped in sixteens so a later addition never disturbs an existing
 * number. 0 is never a valid type. */
typedef enum TAK_NetMsg {
    TAK_MSG_NONE            = 0,

    TAK_MSG_HELLO           = 1,
    TAK_MSG_WELCOME         = 2,
    TAK_MSG_REJECT          = 3,
    TAK_MSG_PING            = 4,
    TAK_MSG_PONG            = 5,

    TAK_MSG_LIST_ROOMS      = 16,
    TAK_MSG_ROOM_LIST       = 17,
    TAK_MSG_CREATE_ROOM     = 18,
    TAK_MSG_JOIN_ROOM       = 19,
    TAK_MSG_LEAVE_ROOM      = 20,
    TAK_MSG_ROOM_EDIT       = 21,
    TAK_MSG_ROOM_STATE      = 22,
    TAK_MSG_CHAT            = 23,
    TAK_MSG_START           = 24,
    /* Protocol 11: a player missing the room's map asks the host for it
     * a piece at a time. The relay passes each request to the host and
     * each piece only to the player who asked for it. */
    TAK_MSG_MAP_REQUEST     = 25,
    TAK_MSG_MAP_DATA        = 26,

    TAK_MSG_START_GAME      = 32,
    TAK_MSG_LOAD_PROGRESS   = 33,
    TAK_MSG_LOAD_STATE      = 34,
    TAK_MSG_LOADED          = 35,
    TAK_MSG_GO              = 36,

    TAK_MSG_CMD             = 48,
    TAK_MSG_TURN            = 49,
    TAK_MSG_ACK             = 50,
    TAK_MSG_PACE            = 51,
    TAK_MSG_PLAYER_STATUS   = 52,
    /* Protocol 9: the relay asks a sound client for its world, the
     * client sends it a piece at a time, the relay passes it on to the
     * one that parted, and that one says whether it could take it. */
    TAK_MSG_SNAP_REQUEST    = 53,
    TAK_MSG_SNAP_DATA       = 54,
    TAK_MSG_SNAP_RESULT     = 55,

    /* The leaderboard. A client reports the end screen's tallies when
     * the verdict fires. */
    TAK_MSG_MATCH_RESULT    = 64
} TAK_NetMsg;

/* ── Reject reasons ─────────────────────────────────────────────────────
 * 3 through 10 are the original's, in the order its own string table
 * gives them. Reason 8 is corroborated: the host rejects a build id
 * mismatch with 8, and 8 is the message asking for a newer version
 * (legacy:194618-194647). 1 and 2 are the original's and are not
 * identified here, so they stay reserved rather than being guessed at.
 * Ours start at 16. */
typedef enum TAK_NetReject {
    TAK_REJECT_NONE              = 0,
    TAK_REJECT_RESERVED_1        = 1,
    TAK_REJECT_RESERVED_2        = 2,
    TAK_REJECT_GAME_CLOSED       = 3,   /* locked or already in progress */
    TAK_REJECT_WRONG_PASSWORD    = 4,
    TAK_REJECT_GAME_FULL         = 5,
    TAK_REJECT_LOST_CONNECTION   = 6,
    TAK_REJECT_MISSING_UNIT      = 7,
    TAK_REJECT_NEEDS_NEWER       = 8,
    TAK_REJECT_NO_WATCHING       = 9,
    TAK_REJECT_CREATOR_LEFT      = 10,

    TAK_REJECT_DATA_MISMATCH     = 16,   /* detail: the group, or below */
    TAK_REJECT_ENGINE_VERSION    = 17,
    TAK_REJECT_SERVER_PASSWORD   = 18,
    TAK_REJECT_BANNED            = 19,
    TAK_REJECT_RATE_LIMITED      = 20,
    TAK_REJECT_PROTOCOL_VERSION  = 21,
    TAK_REJECT_NO_SUCH_ROOM      = 22,
    TAK_REJECT_NAME_REQUIRED     = 23,
    TAK_REJECT_DETERMINISM_CLASS = 24,
    TAK_REJECT_NOT_ALLOWED       = 25,  /* the editor lacks the right */
    /* One per start gate, so the room can show the original's own message
     * for whichever one refused. */
    TAK_REJECT_NOT_READY         = 26,  /* a human has not pressed Go */
    TAK_REJECT_NEEDS_HUMAN       = 27,  /* no other human in the room */
    TAK_REJECT_ONE_TEAM          = 28,  /* everyone is on the same team */
    TAK_REJECT_MAP_MISSING       = 29,  /* no map, or a human lacks it */
    TAK_REJECT_REMOVED_BY_HOST   = 30
} TAK_NetReject;

/* The detail of a GAME_CLOSED sent to a client in a match: the relay let
 * it go, its world beyond what the log or a snapshot could bring back. */
#define TAK_REJECT_DETAIL_LET_GO 1u

/* Which hash group differed, carried in a reject's detail byte. */
typedef enum TAK_NetHashGroup {
    TAK_HASH_UNITS = 0,
    TAK_HASH_WEAPONS,
    TAK_HASH_FEATURES,
    TAK_HASH_SCRIPTS,
    TAK_HASH_AI
} TAK_NetHashGroup;

/* A room's determinism class. Only clients of the same class share a
 * room, and every build that carries the engine's own trigonometry is
 * in one class, so Windows, macOS, Linux and the browser play together
 * (docs/notes/2026-09-04-multiplayer-hapinet.md). */
typedef enum TAK_NetClass {
    TAK_CLASS_UNKNOWN  = 0,
    TAK_CLASS_BROWSER  = 1,   /* retired, a browser build that used libm */
    TAK_CLASS_OWN_TRIG = 2,   /* every platform, the simulation's own maths */
    TAK_CLASS_TEST     = 3,   /* the in process harness */
    /* Retired with the migration off libm. They are kept so no later
     * class reuses a number an older build still sends, which would
     * put two machines that really do disagree into one room. */
    TAK_CLASS_WINDOWS  = 4,
    TAK_CLASS_MACOS    = 5,
    TAK_CLASS_LINUX    = 6
} TAK_NetClass;

/* The float environment this build simulates in. */
uint8_t TAK_Net_DeterminismClass(void);

typedef enum TAK_NetClientKind {
    TAK_CLIENT_PLAYER  = 0,
    TAK_CLIENT_WATCHER = 1,
    TAK_CLIENT_HEADLESS = 2
} TAK_NetClientKind;

typedef enum TAK_NetRoomStatus {
    TAK_ROOM_OPEN = 0,
    TAK_ROOM_LOCKED,
    TAK_ROOM_LOADING,
    TAK_ROOM_IN_PROGRESS,
    TAK_ROOM_ENDED
} TAK_NetRoomStatus;

typedef enum TAK_NetSlotKind {
    TAK_NSLOT_EMPTY = 0,
    TAK_NSLOT_HUMAN,
    TAK_NSLOT_COMPUTER,
    TAK_NSLOT_BLOCKED
} TAK_NetSlotKind;

typedef enum TAK_NetPlayerStatus {
    TAK_PSTATUS_CONNECTED = 0,
    TAK_PSTATUS_LAGGING,
    TAK_PSTATUS_LOST,
    TAK_PSTATUS_CATCHING_UP,
    TAK_PSTATUS_DROPPED
} TAK_NetPlayerStatus;

typedef enum TAK_NetPaceReason {
    TAK_PACE_NORMAL = 0,
    TAK_PACE_SPEED_CHANGE,
    TAK_PACE_PAUSED,
    TAK_PACE_WAITING_FOR_PLAYER,   /* the governor, with a seat named */
    TAK_PACE_DESYNC_HALT
} TAK_NetPaceReason;

/* Room flag bits, shared by CREATE_ROOM, the summary and the snapshot. */
#define TAK_ROOMF_PASSWORD        0x0001u
#define TAK_ROOMF_LISTED          0x0002u
#define TAK_ROOMF_ALLOW_WATCHING  0x0004u
#define TAK_ROOMF_IRON_PLAGUE     0x0008u
#define TAK_ROOMF_HOST_PACES_ONLY 0x0010u
#define TAK_ROOMF_AI_TAKES_OVER   0x0020u   /* on a drop, else the army goes */
/* Protocol 6: a player may join the match under way and take over a
 * computer seat. With it the host may start with no other human. */
#define TAK_ROOMF_DROP_IN         0x0040u

/* Rule option bits, carried by CREATE_ROOM, the snapshot and
 * START_GAME. One bit for each rule the skirmish screen has a checkbox
 * for, because the world a match builds is built from a BattleConfig
 * and every seat has to build the same one. */
#define TAK_ROOMOPT_LINE_OF_SIGHT     0x0001u
#define TAK_ROOMOPT_MAP_REVEALED      0x0002u
#define TAK_ROOMOPT_MONARCH_EXPEND    0x0004u
#define TAK_ROOMOPT_RANDOM_STARTS     0x0008u
#define TAK_ROOMOPT_POWER_CODES       0x0010u
#define TAK_ROOMOPT_SLOW_GAME         0x0020u
#define TAK_ROOMOPT_CRUSADES_BALANCE  0x0040u
/* The remastered battlefield rules (D-036). The relay passes the bit on
 * like any other, and the engine build a room needs keeps a build
 * without them out. */
#define TAK_ROOMOPT_REMASTERED        0x0080u
/* Use Map Script: a scripted map plays its .crt (legacy:139234). On
 * when a room opens, as the original sets it for such a map. */
#define TAK_ROOMOPT_MAP_SCRIPT        0x0100u
/* The enhancements a room plays, its sim scope bits by id (tak_rules.h),
 * in the high half. The relay passes them on like any other bit, and the
 * engine build a room needs keeps a build that reads them otherwise out. */
#define TAK_ROOMOPT_ENH_SHIFT         16
#define TAK_ROOMOPT_ENH_MASK          0xffff0000u

/* HELLO flag bits. */
#define TAK_HELLOF_IRON_PLAGUE    0x01u
#define TAK_HELLOF_WANTS_REJOIN   0x02u

/* ── Fields a ROOM_EDIT may change ──────────────────────────────────── */
typedef enum TAK_NetEditField {
    TAK_EDIT_NONE = 0,
    /* Your own row. Each of these clears your ready. The host may send
     * side, colour or team for a computer seat, which clears everyone's. */
    TAK_EDIT_SIDE,
    TAK_EDIT_COLOUR,        /* a request, the server picks the next free */
    TAK_EDIT_TEAM,
    TAK_EDIT_NAME,
    TAK_EDIT_WATCH,         /* leave your seat and watch, when allowed */
    TAK_EDIT_READY,         /* toggles, it does not latch */
    /* Your fingerprint for the room's map, all zero when you lack it. Sent
     * by the client on its own after a map change, so it leaves ready
     * alone. This is the original's matching map gate. */
    TAK_EDIT_HAVE_MAP,
    /* value is the start to take, 0 based, refused while another seat
     * holds it, or -1 to give yours back. Clears your ready. */
    TAK_EDIT_START,
    /* Protocol 11. value is how much of the room's map has come to you,
     * 1 to 100, a TAK_MAPSTATE_* code, or 0. Leaves ready alone. */
    TAK_EDIT_MAP_STATE,
    /* The host's. Map, options and the cap clear everyone's ready. */
    TAK_EDIT_MAP = 32,
    TAK_EDIT_OPTIONS,
    TAK_EDIT_UNIT_CAP,
    TAK_EDIT_TIMEOUT,
    TAK_EDIT_ALLOW_WATCHING,
    TAK_EDIT_ADD_COMPUTER,
    TAK_EDIT_REMOVE_COMPUTER,
    TAK_EDIT_BLOCK_SLOT,
    TAK_EDIT_UNBLOCK_SLOT,
    TAK_EDIT_KICK,
    /* seat's start becomes value, swapping with the seat that holds it,
     * or -1 frees it. A map change frees every start. */
    TAK_EDIT_MOVE_START,
    /* Protocol 11. value is a TAK_NetMapShare for the map whose
     * fingerprint rides with it, and is dropped for any other map. */
    TAK_EDIT_MAP_SHARE
} TAK_NetEditField;

/* What the host's client says of the room's map, protocol 11. Only a map
 * a player made is sent, and for a map the original's releases ship the
 * room names what a player without it needs. */
typedef enum TAK_NetMapShare {
    TAK_MAPSHARE_UNKNOWN = 0,   /* not said yet, or a host before 11 */
    TAK_MAPSHARE_OFFERED,       /* sent to anyone who asks */
    TAK_MAPSHARE_GAME,          /* ships with the game */
    TAK_MAPSHARE_EXPANSION,     /* ships with The Iron Plague */
    TAK_MAPSHARE_MAP_PACK,      /* one of Cavedog's own map packs */
    TAK_MAPSHARE_TOO_BIG,       /* over TAK_NET_MAP_MAX as sent */
    TAK_MAPSHARE_UNREADABLE,    /* the host's own copy would not read */
    TAK_MAPSHARE_SHIPPED_NAME,  /* named as a map the original ships */
    TAK_MAPSHARE_COUNT
} TAK_NetMapShare;

/* A seat's word on the room's map, protocol 11: 0 for nothing to say,
 * 1 to 100 for how much has come, or one of these. */
#define TAK_MAPSTATE_FAILED   255u  /* what came would not check or keep */
#define TAK_MAPSTATE_CONFLICT 254u  /* holds another map of that name */

/* ── System commands the relay injects into the turn stream ───────────
 * They ride on TAK_NET_SEAT_SERVER so every simulation applies them on
 * the same tick as the player commands around them. */
typedef enum TAK_NetSysCmd {
    TAK_SYS_NONE = 0,
    TAK_SYS_PLAYER_LEFT,     /* u8 seat, u8 disposition */
    TAK_SYS_SEAT_RECLAIM,    /* u8 seat, u32 client id */
    TAK_SYS_MATCH_END,       /* u8 reason */
    TAK_SYS_SEAT_TAKEOVER    /* u8 seat, u32 client id, protocol 6 */
} TAK_NetSysCmd;

typedef enum TAK_NetLeftAs {
    TAK_LEFT_COMPUTER_TAKES_OVER = 0,
    TAK_LEFT_ARMY_REMOVED,
    TAK_LEFT_RESIGNED
} TAK_NetLeftAs;

/* ── Messages ───────────────────────────────────────────────────────── */

typedef struct TAK_MsgHello {
    uint16_t protocol_version;
    uint32_t engine_build_id;
    uint8_t  determinism_class;
    uint8_t  client_kind;
    uint8_t  flags;
    uint64_t schema_hash;
    uint64_t content_hash;
    uint64_t group_hash[TAK_NET_GROUP_HASHES];
    uint8_t  device_token[TAK_NET_TOKEN_BYTES];
    char     name[TAK_NET_NAME_MAX];
    char     access_key[TAK_NET_KEY_MAX];
    /* The mod set the client mounted, a label beside the hashes that
     * decide who plays whom. Sent when protocol_version is 4 or more. */
    char     mod_name[TAK_NET_MOD_NAME_MAX];
    char     mod_version[TAK_NET_MOD_VERSION_MAX];
    /* The models in the game folder's objects3d and their hash, 0 for
     * none. Protocol 8 on. Engine build 53 on sends 0, since a match
     * reads no such model. */
    uint16_t loose_models;
    uint64_t loose_hash;
} TAK_MsgHello;

typedef struct TAK_MsgWelcome {
    uint32_t session_id;
    uint32_t flags;
    uint16_t protocol_min;
    uint16_t protocol_max;
    uint32_t newest_build;
    char     server_name[TAK_NET_SERVER_NAME_MAX];
    char     motd[TAK_NET_MOTD_MAX];
} TAK_MsgWelcome;

typedef struct TAK_MsgReject {
    uint8_t reason;
    uint8_t detail;
    char    text[TAK_NET_TEXT_MAX];
} TAK_MsgReject;

typedef struct TAK_MsgPing {
    uint32_t seq;
    uint64_t sent_ms;    /* the sender's own clock, echoed unchanged */
} TAK_MsgPing;

typedef TAK_MsgPing TAK_MsgPong;

typedef struct TAK_MsgListRooms {
    uint32_t filter_flags;
} TAK_MsgListRooms;

typedef struct TAK_RoomSummary {
    uint32_t room_id;
    char     code[TAK_NET_CODE_MAX];
    char     name[TAK_NET_ROOM_NAME_MAX];
    char     host_name[TAK_NET_NAME_MAX];
    char     map_name[TAK_NET_MAP_NAME_MAX];
    uint8_t  map_fingerprint[TAK_NET_FINGERPRINT_BYTES];
    uint8_t  players;
    uint8_t  max_players;
    uint8_t  watchers;
    uint8_t  status;
    uint32_t flags;
    /* The rules and the unit cap, so a lobby can describe the game
     * before anyone joins it. */
    uint32_t options;
    uint16_t unit_cap;
    uint32_t engine_build_id;
    uint8_t  determinism_class;
    /* Zero when this client may join. Otherwise the reason, so the list
     * can grey the row and say why instead of hiding it. */
    uint8_t  compat;
    /* The host's round trip to the relay, 0 before one is measured.
     * Protocol 3 on. */
    uint16_t host_ping_ms;
    /* The host's mod set and data fingerprint, so a lobby can name what
     * a greyed row needs. Empty and 0 for a host before protocol 4.
     * Protocol 4 on. */
    char     mod_name[TAK_NET_MOD_NAME_MAX];
    char     mod_version[TAK_NET_MOD_VERSION_MAX];
    uint64_t content_hash;
    /* The host's game folder models, as its hello said. Protocol 8 on. */
    uint16_t loose_models;
    uint64_t loose_hash;
} TAK_RoomSummary;

typedef struct TAK_MsgRoomList {
    uint8_t         flags;      /* bit 0: a full listing, not an update */
    uint8_t         count;
    TAK_RoomSummary room[TAK_NET_ROOMS_PER_LIST];
} TAK_MsgRoomList;
#define TAK_ROOMLISTF_FULL 0x01u

typedef struct TAK_MsgCreateRoom {
    char     name[TAK_NET_ROOM_NAME_MAX];
    char     password[TAK_NET_PASSWORD_MAX];
    char     map_name[TAK_NET_MAP_NAME_MAX];
    uint8_t  map_fingerprint[TAK_NET_FINGERPRINT_BYTES];
    uint32_t flags;
    uint32_t options;
    uint8_t  max_players;
    uint16_t unit_cap;
    uint16_t timeout_secs;
} TAK_MsgCreateRoom;

typedef struct TAK_MsgJoinRoom {
    uint32_t room_id;                  /* 0 means join by code */
    char     code[TAK_NET_CODE_MAX];
    char     password[TAK_NET_PASSWORD_MAX];
    uint8_t  as_watcher;
} TAK_MsgJoinRoom;

typedef struct TAK_MsgRoomEdit {
    uint8_t  field;
    uint8_t  seat;                     /* TAK_NET_SEAT_NONE when not a slot */
    uint32_t value;
    char     text[TAK_NET_TEXT_MAX];
    /* TAK_EDIT_MAP and TAK_EDIT_HAVE_MAP: the map's own fingerprint travels
     * with its name, because two installs can hold different maps under
     * one name. */
    uint8_t  fingerprint[TAK_NET_FINGERPRINT_BYTES];
} TAK_MsgRoomEdit;

typedef struct TAK_NetSlot {
    uint8_t  kind;
    uint8_t  side;
    uint8_t  colour;
    uint8_t  team;
    uint8_t  ready;
    uint8_t  connected;
    uint8_t  load_percent;
    uint8_t  flags;          /* bit 0 loaded */
    uint16_t ping_ms;
    uint32_t client_id;      /* 0 for an empty or computer seat */
    char     name[TAK_NET_NAME_MAX];
    /* The claimed start: 0 any, n the map's nth. Protocol 2 on. */
    uint8_t  start_pos;
    /* TAK_EDIT_MAP_STATE's value. Protocol 11 on. */
    uint8_t  map_state;
} TAK_NetSlot;
#define TAK_SLOTF_LOADED  0x01u
#define TAK_SLOTF_HAS_MAP 0x02u   /* reported the room's map fingerprint */

typedef struct TAK_MsgRoomState {
    uint32_t    room_id;
    uint32_t    revision;
    char        code[TAK_NET_CODE_MAX];
    char        name[TAK_NET_ROOM_NAME_MAX];
    char        map_name[TAK_NET_MAP_NAME_MAX];
    uint8_t     map_fingerprint[TAK_NET_FINGERPRINT_BYTES];
    uint32_t    host_client_id;
    uint32_t    flags;
    uint32_t    options;
    uint8_t     status;
    uint8_t     watchers;
    uint16_t    unit_cap;
    uint16_t    timeout_secs;
    uint8_t     seat_count;
    TAK_NetSlot slot[TAK_NET_SEATS];
    /* Who is watching, `watchers` of them, after the starts. Protocol 5
     * on, and empty from an older sender. */
    char        watcher_name[TAK_NET_WATCHERS_MAX][TAK_NET_NAME_MAX];
    /* TAK_NetMapShare, after each seat's map_state. Protocol 11 on. */
    uint8_t     map_share;
} TAK_MsgRoomState;

typedef enum TAK_NetChatScope {
    TAK_CHAT_ROOM = 0,
    TAK_CHAT_ALL,
    TAK_CHAT_TEAM,
    TAK_CHAT_DIRECT,
    TAK_CHAT_WATCHERS,
    TAK_CHAT_SYSTEM
} TAK_NetChatScope;

typedef struct TAK_MsgChat {
    uint8_t  scope;
    uint8_t  from_seat;      /* TAK_NET_SEAT_NONE from a watcher or the server */
    uint8_t  to_seat;
    uint32_t turn;           /* server stamped, 0 on the way up */
    char     name[TAK_NET_NAME_MAX];
    char     text[TAK_NET_CHAT_MAX];
} TAK_MsgChat;

/* START_GAME flags. A match under way whose world comes as a snapshot
 * before GO, so the client builds nothing until GO says from where. */
#define TAK_STARTF_SNAPSHOT 0x01u

typedef struct TAK_MsgStartGame {
    uint32_t match_id;
    uint32_t seed;
    uint8_t  your_seat;
    uint8_t  turn_ticks;
    uint8_t  flags;
    uint64_t schema_hash;
    uint64_t content_hash;
    char     map_name[TAK_NET_MAP_NAME_MAX];
    uint8_t  map_fingerprint[TAK_NET_FINGERPRINT_BYTES];
    uint32_t options;
    uint16_t unit_cap;
    uint16_t timeout_secs;
    struct {
        uint8_t kind;
        uint8_t side;
        uint8_t colour;
        uint8_t team;
        char    name[TAK_NET_NAME_MAX];
        uint8_t start_pos;   /* as TAK_NetSlot, protocol 2 on */
    } slot[TAK_NET_SEATS];
} TAK_MsgStartGame;

typedef struct TAK_MsgLoadProgress {
    uint8_t percent;
} TAK_MsgLoadProgress;

typedef struct TAK_MsgLoadState {
    uint8_t count;
    struct { uint8_t seat; uint8_t percent; uint8_t loaded; }
        entry[TAK_NET_SEATS];
} TAK_MsgLoadState;

typedef struct TAK_MsgLoaded {
    uint64_t world_hash;
} TAK_MsgLoaded;

typedef struct TAK_MsgGo {
    uint32_t first_turn;
} TAK_MsgGo;

/* A map goes as one compressed bundle of its files, in pieces of
 * TAK_NET_MAP_CHUNK, each asked for by its offset. */
#define TAK_NET_MAP_CHUNK   16384u
#define TAK_NET_MAP_MAX     (4u << 20)

/* client_id is the player asking. A client sends 0 and the relay
 * writes the asker's own before it passes the request to the host.
 * offset is a whole number of pieces. */
typedef struct TAK_MsgMapRequest {
    uint32_t client_id;
    uint8_t  fingerprint[TAK_NET_FINGERPRINT_BYTES];
    uint32_t offset;
} TAK_MsgMapRequest;

/* The host's answer to one request, for client_id: the whole piece at
 * offset, or a total of 0 for a map it cannot send. Decode points `data`
 * into the caller's frame and copies nothing. */
typedef struct TAK_MsgMapData {
    uint32_t       client_id;
    uint8_t        fingerprint[TAK_NET_FINGERPRINT_BYTES];
    uint32_t       total;
    uint32_t       offset;
    uint16_t       len;
    const uint8_t *data;
} TAK_MsgMapData;

/* A snapshot is a save of the whole world in memory, taken between two
 * ticks at a tick the hash is reported on, and the turns after it. */
#define TAK_NET_SNAP_CHUNK  16384u
#define TAK_NET_SNAP_MAX    (32u << 20)

/* To a donor, wait 0: give your world. To the world that parted, wait
 * 1: stop, your world is being replaced. */
typedef struct TAK_MsgSnapRequest {
    uint32_t snap_id;
    uint8_t  wait;
} TAK_MsgSnapRequest;

/* One piece. `tick` is the queue tick the world was saved at, a whole
 * number of turns. A total of 0 is a donor saying it cannot. Decode
 * points `data` into the caller's frame and copies nothing. */
typedef struct TAK_MsgSnapData {
    uint32_t       snap_id;
    uint32_t       tick;
    uint32_t       total;
    uint32_t       offset;
    uint16_t       len;
    const uint8_t *data;
} TAK_MsgSnapData;

typedef struct TAK_MsgSnapResult {
    uint32_t snap_id;
    uint8_t  ok;
} TAK_MsgSnapResult;

/* A command as it crosses this layer: bytes we do not interpret. Decode
 * points into the caller's frame buffer and copies nothing, so the blobs
 * are valid only while that buffer is. */
typedef struct TAK_CmdBlob {
    const uint8_t *data;
    uint16_t       len;
} TAK_CmdBlob;

typedef struct TAK_MsgCmd {
    uint32_t    client_seq;
    uint8_t     count;
    TAK_CmdBlob cmd[TAK_NET_CMDS_PER_MSG];
} TAK_MsgCmd;

typedef struct TAK_TurnEntry {
    uint8_t     seat;        /* 0..7, or TAK_NET_SEAT_SERVER */
    uint8_t     count;
    TAK_CmdBlob cmd[TAK_NET_CMDS_PER_MSG];
} TAK_TurnEntry;

/* Seats appear in strictly increasing order, with the server's entry last.
 * Two relays given the same inputs therefore produce the same bytes, which
 * is what makes a turn log comparable. */
typedef struct TAK_MsgTurn {
    uint32_t      turn;
    uint16_t      empty_run;   /* this turn and the next run-1 are empty */
    uint8_t       entry_count;
    TAK_TurnEntry entry[TAK_NET_SEATS + 1];
} TAK_MsgTurn;

#define TAK_NET_NO_HASH 0xffffffffu

typedef struct TAK_MsgAck {
    uint32_t last_turn;
    uint32_t hash_tick;      /* TAK_NET_NO_HASH when this ack has no hash */
    uint64_t state_hash;
} TAK_MsgAck;

typedef struct TAK_MsgPace {
    uint8_t  speed_level;
    uint8_t  paused;
    uint8_t  reason;
    uint8_t  seat;           /* whom we are waiting for, or none */
    uint16_t turn_period_ms;
} TAK_MsgPace;

typedef struct TAK_MsgPlayerStatus {
    uint8_t  seat;
    uint8_t  status;
    uint16_t countdown_secs;
} TAK_MsgPlayerStatus;

/* ── The leaderboard ────────────────────────────────────────────────── */

/* The tally set a result carries. Bumped when a field is added, so a
 * record on disk says which set it holds. */
#define TAK_NET_STATS_VERSION     1

/* The verdict fired. Every seat's tallies, straight off the player
 * record the end screen prints, which in lockstep are the same on every
 * machine. `standing` is a seat that still had units and had not
 * resigned when the battle ended. */
typedef struct TAK_MsgMatchResult {
    uint32_t match_id;
    uint32_t end_tick;
    uint8_t  stats_version;
    uint8_t  count;
    struct {
        uint8_t seat;
        uint8_t standing;
        uint8_t eliminated;
        int32_t units_built;
        int32_t kills;
        int32_t losses;
        int32_t score;
        int32_t last_alive_tick;
    } entry[TAK_NET_SEATS];
} TAK_MsgMatchResult;

/* ── Framing ────────────────────────────────────────────────────────── */

typedef struct TAK_NetFrame {
    uint8_t        type;
    const uint8_t *payload;
    uint16_t       payload_len;
} TAK_NetFrame;

/* Split one received frame. Returns 0 on success. Refuses a short frame,
 * a length that disagrees with the buffer, and type 0. */
int TAK_Net_Split(const void *data, size_t len, TAK_NetFrame *out);

/* Number of whole bytes a frame of this payload size needs. */
size_t TAK_Net_FrameSize(size_t payload_len);

/* How long the frame at the front of `data` is, for a buffer that
 * holds several of them back to back. Returns 0 when there is not a
 * whole one yet.
 *
 * TAK_Net_Split refuses a buffer whose length disagrees with the
 * frame in it, which is what makes it strict about a single message
 * and useless on a queue. Anything walking a queue reads the length
 * with this first and then splits that exact span. */
size_t TAK_Net_PeekLen(const void *data, size_t len);

/* ── Encode and decode ──────────────────────────────────────────────────
 * Encode writes a whole frame and returns its length, or 0 when it does
 * not fit. Decode reads a payload, as handed back by TAK_Net_Split, and
 * returns 0 on success. A decode that leaves trailing bytes fails, so a
 * sender and this parser cannot silently disagree about a message. */

size_t TAK_Msg_HelloEncode(const TAK_MsgHello *m, void *out, size_t cap);
int    TAK_Msg_HelloDecode(TAK_MsgHello *m, const void *p, size_t len);

size_t TAK_Msg_WelcomeEncode(const TAK_MsgWelcome *m, void *out, size_t cap);
int    TAK_Msg_WelcomeDecode(TAK_MsgWelcome *m, const void *p, size_t len);

size_t TAK_Msg_RejectEncode(const TAK_MsgReject *m, void *out, size_t cap);
int    TAK_Msg_RejectDecode(TAK_MsgReject *m, const void *p, size_t len);

size_t TAK_Msg_PingEncode(uint8_t type, const TAK_MsgPing *m,
                          void *out, size_t cap);
int    TAK_Msg_PingDecode(TAK_MsgPing *m, const void *p, size_t len);

size_t TAK_Msg_ListRoomsEncode(const TAK_MsgListRooms *m, void *out, size_t cap);
int    TAK_Msg_ListRoomsDecode(TAK_MsgListRooms *m, const void *p, size_t len);

/* HELLO carries the mod set when its own protocol_version is 4 or more,
 * and the decoder holds a sender to that, so an older greeting reads
 * byte for byte as it always did. */

/* The room list in a given protocol version: before 3 it leaves the
 * host pings out, before 4 the mod sets. The decoder takes any of them
 * and leaves what was left out at 0. */
size_t TAK_Msg_RoomListEncode(const TAK_MsgRoomList *m, void *out, size_t cap);
size_t TAK_Msg_RoomListEncodeV(const TAK_MsgRoomList *m, uint16_t version,
                               void *out, size_t cap);
int    TAK_Msg_RoomListDecode(TAK_MsgRoomList *m, const void *p, size_t len);

size_t TAK_Msg_CreateRoomEncode(const TAK_MsgCreateRoom *m, void *out, size_t cap);
int    TAK_Msg_CreateRoomDecode(TAK_MsgCreateRoom *m, const void *p, size_t len);

size_t TAK_Msg_JoinRoomEncode(const TAK_MsgJoinRoom *m, void *out, size_t cap);
int    TAK_Msg_JoinRoomDecode(TAK_MsgJoinRoom *m, const void *p, size_t len);

size_t TAK_Msg_EmptyEncode(uint8_t type, void *out, size_t cap);

size_t TAK_Msg_RoomEditEncode(const TAK_MsgRoomEdit *m, void *out, size_t cap);
int    TAK_Msg_RoomEditDecode(TAK_MsgRoomEdit *m, const void *p, size_t len);

/* The room state and START_GAME in a given protocol version: 1 leaves
 * the starts out, a room state before 5 leaves the watchers' names out,
 * and one before 11 the map's share and each seat's map state. The plain
 * encoders write the newest. The decoders take any and leave what an
 * older sender left out at 0. */
size_t TAK_Msg_RoomStateEncode(const TAK_MsgRoomState *m, void *out, size_t cap);
size_t TAK_Msg_RoomStateEncodeV(const TAK_MsgRoomState *m, uint16_t version,
                                void *out, size_t cap);
int    TAK_Msg_RoomStateDecode(TAK_MsgRoomState *m, const void *p, size_t len);

size_t TAK_Msg_ChatEncode(const TAK_MsgChat *m, void *out, size_t cap);
int    TAK_Msg_ChatDecode(TAK_MsgChat *m, const void *p, size_t len);

size_t TAK_Msg_StartGameEncode(const TAK_MsgStartGame *m, void *out, size_t cap);
size_t TAK_Msg_StartGameEncodeV(const TAK_MsgStartGame *m, uint16_t version,
                                void *out, size_t cap);
int    TAK_Msg_StartGameDecode(TAK_MsgStartGame *m, const void *p, size_t len);

size_t TAK_Msg_LoadProgressEncode(const TAK_MsgLoadProgress *m,
                                  void *out, size_t cap);
int    TAK_Msg_LoadProgressDecode(TAK_MsgLoadProgress *m,
                                  const void *p, size_t len);

size_t TAK_Msg_LoadStateEncode(const TAK_MsgLoadState *m, void *out, size_t cap);
int    TAK_Msg_LoadStateDecode(TAK_MsgLoadState *m, const void *p, size_t len);

size_t TAK_Msg_LoadedEncode(const TAK_MsgLoaded *m, void *out, size_t cap);
int    TAK_Msg_LoadedDecode(TAK_MsgLoaded *m, const void *p, size_t len);

size_t TAK_Msg_GoEncode(const TAK_MsgGo *m, void *out, size_t cap);
int    TAK_Msg_GoDecode(TAK_MsgGo *m, const void *p, size_t len);
size_t TAK_Msg_MapRequestEncode(const TAK_MsgMapRequest *m, void *out, size_t cap);
int    TAK_Msg_MapRequestDecode(TAK_MsgMapRequest *m, const void *p, size_t len);
size_t TAK_Msg_MapDataEncode(const TAK_MsgMapData *m, void *out, size_t cap);
int    TAK_Msg_MapDataDecode(TAK_MsgMapData *m, const void *p, size_t len);
size_t TAK_Msg_SnapRequestEncode(const TAK_MsgSnapRequest *m, void *out, size_t cap);
int    TAK_Msg_SnapRequestDecode(TAK_MsgSnapRequest *m, const void *p, size_t len);
size_t TAK_Msg_SnapDataEncode(const TAK_MsgSnapData *m, void *out, size_t cap);
int    TAK_Msg_SnapDataDecode(TAK_MsgSnapData *m, const void *p, size_t len);
size_t TAK_Msg_SnapResultEncode(const TAK_MsgSnapResult *m, void *out, size_t cap);
int    TAK_Msg_SnapResultDecode(TAK_MsgSnapResult *m, const void *p, size_t len);

size_t TAK_Msg_CmdEncode(const TAK_MsgCmd *m, void *out, size_t cap);
int    TAK_Msg_CmdDecode(TAK_MsgCmd *m, const void *p, size_t len);

size_t TAK_Msg_TurnEncode(const TAK_MsgTurn *m, void *out, size_t cap);
int    TAK_Msg_TurnDecode(TAK_MsgTurn *m, const void *p, size_t len);

size_t TAK_Msg_AckEncode(const TAK_MsgAck *m, void *out, size_t cap);
int    TAK_Msg_AckDecode(TAK_MsgAck *m, const void *p, size_t len);

size_t TAK_Msg_PaceEncode(const TAK_MsgPace *m, void *out, size_t cap);
int    TAK_Msg_PaceDecode(TAK_MsgPace *m, const void *p, size_t len);

size_t TAK_Msg_PlayerStatusEncode(const TAK_MsgPlayerStatus *m,
                                  void *out, size_t cap);
int    TAK_Msg_PlayerStatusDecode(TAK_MsgPlayerStatus *m,
                                  const void *p, size_t len);

size_t TAK_Msg_MatchResultEncode(const TAK_MsgMatchResult *m,
                                 void *out, size_t cap);
int    TAK_Msg_MatchResultDecode(TAK_MsgMatchResult *m,
                                 const void *p, size_t len);

/* ── System commands ────────────────────────────────────────────────── */

/* Write one system command blob. Returns its length, or 0 when it does
 * not fit. These are the bodies the relay puts on TAK_NET_SEAT_SERVER. */
size_t TAK_Sys_PlayerLeft(uint8_t seat, uint8_t left_as, void *out, size_t cap);
size_t TAK_Sys_SeatReclaim(uint8_t seat, uint32_t client_id,
                           void *out, size_t cap);
size_t TAK_Sys_MatchEnd(uint8_t reason, void *out, size_t cap);
size_t TAK_Sys_SeatTakeover(uint8_t seat, uint32_t client_id,
                            void *out, size_t cap);

/* One system command read back. `arg` is the disposition of a player
 * leaving or the reason a match ended, and `client_id` the player who
 * takes a seat. Returns 0, or -1 for a body that does not parse. */
typedef struct TAK_SysCmd {
    uint8_t  type;
    uint8_t  seat;
    uint8_t  arg;
    uint32_t client_id;
} TAK_SysCmd;
int TAK_Sys_Decode(TAK_SysCmd *out, const void *p, size_t len);

/* A data mismatch's detail when the game folder models differ: this
 * bit and the host's count of them, at most 127. Only builds before 53
 * are ever told it. */
#define TAK_REJECT_DETAIL_MODELS 0x80u

/* Reject text the client shows. Never NULL. */
const char *TAK_Net_RejectText(uint8_t reason);

/* Why two players whose game folder models differ cannot play, naming
 * the folder and the count. For the joiner, joiner is NULL and mine and
 * theirs are its count and the host's. For the host, joiner names who
 * was turned away, mine is the host's count and theirs the joiner's. */
void TAK_Net_ModelFolderAdvice(char *out, size_t cap, const char *joiner,
                               int mine, int theirs);

/* Compare two secrets held in fixed width fields, a room password or a
 * server key, taking the same time however much of them matches. */
int TAK_Net_SecretEqual(const char *a, const char *b, size_t field);

/* One pass over an arbitrary frame: split it, decode it into the right
 * struct, and throw it away. The fuzz target and the relay's own input
 * validation both go through this, so anything the fuzzer reaches is
 * reachable in production. Returns 0 when the frame decoded cleanly. */
int TAK_Net_Validate(const void *data, size_t len);

#endif /* TAK_NET_PROTOCOL_H */
