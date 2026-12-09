/*
 * match.c -- the simulation running on the server's turns.
 *
 * See tak_net_match.h for the three things that change in a match.
 */

#include "tak_net_match.h"

#include "tak_command_queue.h"
#include "tak_memory.h"

#include <stdio.h>
#include <string.h>

/* The protocol asks for a state hash every 60 ticks, which is what the
 * server compares between clients to catch a desync. */
#define MATCH_HASH_EVERY 60

/* The relay takes TAK_NET_CMD_BYTES_MAX bytes and TAK_NET_CMDS_PER_MSG
 * commands from a seat a turn and refuses the rest without a word. A
 * seat sends at most this much for each turn it is handed, so three
 * sends bunched into one of the relay's turns still fit. What does not
 * fit waits here for the next. */
#define MATCH_SEND_BYTES  1300
#define MATCH_SEND_CMDS   20
#define MATCH_BACKLOG     (128u * 1024u)
/* A catch up holds thousands of turns and the queue 512 commands, so a
 * turn goes in no further than this ahead of the simulation, nor past
 * the queue's room, and the rest wait in the client. Live play holds
 * one to three turns and never meets either. */
#define MATCH_PUMP_AHEAD  128u

static struct {
    TAK_NetClient *client;
    uint8_t        live;
    uint8_t        seat;
    uint8_t        turn_ticks;
    /* Turns taken from the client, so the tick limit is this times the
     * ticks a turn covers. */
    uint32_t       turns_taken;
    uint32_t       last_turn;
    /* The verdict went to the server. Once a match, whoever asks. */
    uint8_t        reported;
    /* The local seat was beaten and only looks on. */
    uint8_t        beaten;
    /* The local seat's commands not yet sent, oldest first, and what
     * went out since the turn count last moved. */
    uint8_t        out[MATCH_BACKLOG];
    size_t         out_len;
    int            out_count;
    uint32_t       send_turn;
    size_t         send_bytes;
    int            send_cmds;
    /* The watchers already told about, by name. */
    char           watched_by[TAK_NET_WATCHERS_MAX][TAK_NET_NAME_MAX];
    int            watched_count;
    /* Our last lines sent, so a watcher knows its own coming back. */
    char           said[4][TAK_NET_CHAT_MAX];
    int            said_next;
} g_match;

void TAK_Match_Begin(TAK_NetClient *client, uint8_t seat, uint8_t turn_ticks) {
    memset(&g_match, 0, sizeof g_match);
    g_match.client = client;
    g_match.seat = seat;
    /* A turn of zero ticks would never let the simulation move, so a
     * server that says nothing gets the design's own three. */
    g_match.turn_ticks = turn_ticks ? turn_ticks : 3;
    g_match.live = 1;
    g_match.last_turn = 0;
    /* Every command now arrives already stamped with the tick its turn
     * owns, so the queue adds no delay of its own. */
    TAK_CmdQueue_Reset(0);
}

void TAK_Match_BeginAt(TAK_NetClient *client, uint8_t seat, uint8_t turn_ticks,
                       uint32_t first_turn) {
    if (first_turn == 0) { TAK_Match_Begin(client, seat, turn_ticks); return; }
    memset(&g_match, 0, sizeof g_match);
    g_match.client = client;
    g_match.seat = seat;
    g_match.turn_ticks = turn_ticks ? turn_ticks : 3;
    g_match.live = 1;
    g_match.turns_taken = first_turn;
    g_match.last_turn = first_turn - 1;
    /* The world came from a snapshot at this turn's tick. What its queue
     * held came from turns the log hands over again, so it goes. */
    TAK_CmdQueue_Restore(first_turn * (uint32_t)g_match.turn_ticks, 0, TAK_CmdQueue_Arrival());
}

int TAK_Match_SnapshotAsked(void) {
    return g_match.live && g_match.client && g_match.client->snap_asked != 0;
}

void TAK_Match_SnapshotGive(uint8_t *bytes, uint32_t len, uint32_t tick) {
    if (!g_match.live || !g_match.client) { tak_free(bytes); return; }
    (void)TAK_NetClient_SnapshotGive(g_match.client, bytes, len, tick);
}

void TAK_Match_End(void) {
    memset(&g_match, 0, sizeof g_match);
    g_match.seat = TAK_NET_SEAT_NONE;
}

int TAK_Match_IsLive(void) { return g_match.live != 0; }

uint8_t TAK_Match_Seat(void) {
    return g_match.live ? g_match.seat : TAK_NET_SEAT_NONE;
}

uint32_t TAK_Match_TickLimit(void) {
    return g_match.turns_taken * (uint32_t)g_match.turn_ticks;
}

int TAK_Match_CanAdvance(void) {
    if (!g_match.live) return 1;
    return TAK_CmdQueue_Tick() < TAK_Match_TickLimit();
}

/* The protocol counts seats from zero and the simulation counts
 * players from one, so a turn entry is translated on the way in. They
 * are not the same number and nothing else in either layer knows that.
 * The queue refuses a seat of zero outright, which is how this was
 * found: every order from the first seat vanished in silence. */
static uint8_t match_seat_to_player(uint8_t seat) {
    return (uint8_t)(seat + 1);
}

int TAK_Match_SubmitLocal(const TAK_GameCommand *cmd) {
    if (!g_match.live || !g_match.client || !cmd) return -1;
    /* A watcher holds no seat and gives no order. The relay would refuse
     * one, and this keeps it off the wire. Nor does a beaten seat. */
    if (g_match.seat == TAK_NET_SEAT_NONE || g_match.beaten) return -1;
    uint8_t buf[TAK_COMMAND_MAX_BYTES];
    size_t len = 0;
    if (TAK_CommandSerialize(cmd, buf, sizeof buf, &len) != 0) return -1;
    if (len == 0 || g_match.out_len + len > sizeof g_match.out) return -1;

    /* Held until the pump sends it, at most one message a frame, paced
     * to what the relay takes. */
    memcpy(g_match.out + g_match.out_len, buf, len);
    g_match.out_len += len;
    g_match.out_count++;
    return 0;
}

/* What is held goes out as one CMD, as much of it as this turn's share
 * allows, oldest first. The client does not say which seat it is: the
 * server stamps that, and that is the rule that stops one player
 * forging another's orders. */
static void flush_local(void) {
    if (g_match.out_count == 0 || !g_match.client) return;
    if (g_match.turns_taken != g_match.send_turn) {
        g_match.send_turn = g_match.turns_taken;
        g_match.send_bytes = 0;
        g_match.send_cmds = 0;
    }
    static TAK_GameCommand tmp;
    TAK_CmdBlob blob[TAK_NET_CMDS_PER_MSG];
    int n = 0;
    size_t off = 0;
    while (off < g_match.out_len && n < TAK_NET_CMDS_PER_MSG) {
        size_t used = 0;
        if (TAK_CommandDeserialize(&tmp, g_match.out + off,
                                   g_match.out_len - off, &used) != 0) {
            /* Nothing this build wrote reads back wrong: drop the rest
             * rather than send it half. */
            g_match.out_len = off;
            break;
        }
        /* One command bigger than a share still goes, on its own. */
        int first = g_match.send_bytes == 0 && n == 0;
        if (!first && (g_match.send_bytes + used > MATCH_SEND_BYTES ||
                       g_match.send_cmds + 1 > MATCH_SEND_CMDS)) break;
        blob[n].data = g_match.out + off;
        blob[n].len = (uint16_t)used;
        off += used;
        n++;
        g_match.send_bytes += used;
        g_match.send_cmds++;
    }
    if (n > 0) (void)TAK_NetClient_SendCommands(g_match.client, blob, n);
    memmove(g_match.out, g_match.out + off, g_match.out_len - off);
    g_match.out_len -= off;
    g_match.out_count -= n;
    if (g_match.out_len == 0) g_match.out_count = 0;
}

int TAK_Match_Unsent(void) { return g_match.out_count; }

/* The relay's own entry in a turn, as the command every simulation
 * applies on that turn's tick. Who plays a seat changes here and only
 * here, so every machine hands it over on the same tick. */
static void submit_system(const uint8_t *blob, uint16_t len, uint32_t tick) {
    TAK_SysCmd sys;
    if (TAK_Sys_Decode(&sys, blob, len) != 0 || sys.seat >= TAK_NET_SEATS) return;
    TAK_GameCommand cmd;
    memset(&cmd, 0, sizeof cmd);
    cmd.type = TAK_CMD_SEAT_CONTROL;
    cmd.seat = match_seat_to_player(sys.seat);
    cmd.tick = tick;
    switch (sys.type) {
    case TAK_SYS_PLAYER_LEFT:
        cmd.arg = sys.arg == TAK_LEFT_COMPUTER_TAKES_OVER ? TAK_SEAT_TO_COMPUTER
                : sys.arg == TAK_LEFT_ARMY_REMOVED        ? TAK_SEAT_ARMY_REMOVED
                                                          : TAK_SEAT_RESIGNED;
        break;
    case TAK_SYS_SEAT_RECLAIM:
    case TAK_SYS_SEAT_TAKEOVER:
        cmd.arg = TAK_SEAT_TO_HUMAN;
        break;
    default:
        return;
    }
    (void)TAK_CmdQueue_SubmitAt(&cmd);
}

int TAK_Match_Pump(void) {
    if (!g_match.live || !g_match.client) return 0;
    flush_local();

    int taken = 0;
    TAK_NetTurn turn;
    for (;;) {
        uint32_t running = TAK_CmdQueue_Tick() / g_match.turn_ticks;
        if (g_match.turns_taken >= running + MATCH_PUMP_AHEAD) break;
        int next = TAK_NetClient_NextTurnCommands(g_match.client);
        if (next < 0) break;
        int waiting = TAK_CmdQueue_Pending();
        if (waiting > 0 && waiting + next > TAK_CMD_QUEUE_MAX) break;
        if (!TAK_NetClient_TakeTurn(g_match.client, &turn)) break;
        uint32_t tick = turn.turn * (uint32_t)g_match.turn_ticks;
        for (int e = 0; e < turn.entry_count; e++) {
            if (turn.entry[e].seat == TAK_NET_SEAT_SERVER) {
                for (int k = 0; k < turn.entry[e].count; k++)
                    submit_system(turn.entry[e].data[k], turn.entry[e].len[k], tick);
                continue;
            }
            for (int k = 0; k < turn.entry[e].count; k++) {
                TAK_GameCommand cmd;
                size_t used = 0;
                if (TAK_CommandDeserialize(&cmd, turn.entry[e].data[k],
                                           turn.entry[e].len[k], &used) != 0) {
                    /* A command this build cannot read is a command it
                     * must not guess at: every other client is about to
                     * apply it and this one would diverge. */
                    continue;
                }
                /* Only the relay hands a seat over. A player's own copy
                 * is a forgery, dropped the same way everywhere, and so is
                 * a +AI, which a match refuses where it is typed. */
                if (cmd.type == TAK_CMD_SEAT_CONTROL) continue;
                if (cmd.type == TAK_CMD_POWER_CODE &&
                    (cmd.arg & 0xffu) == TAK_CODE_AI) continue;
                cmd.seat = match_seat_to_player(turn.entry[e].seat);
                cmd.tick = tick;
                (void)TAK_CmdQueue_SubmitAt(&cmd);
            }
        }
        g_match.turns_taken = turn.turn + 1;
        g_match.last_turn = turn.turn;
        taken++;
    }
    return taken;
}

uint32_t TAK_Match_TicksBehind(void) {
    if (!g_match.live || !g_match.client) return 0;
    uint32_t have = (g_match.turns_taken + TAK_NetClient_TurnsHeld(g_match.client)) *
                    (uint32_t)g_match.turn_ticks;
    uint32_t now = TAK_CmdQueue_Tick();
    return have > now ? have - now : 0;
}

static const char *seat_name(const TAK_NetClient *c, uint8_t seat) {
    return c->start.slot[seat].name[0] ? c->start.slot[seat].name : "a player";
}

int TAK_Match_Waiting(char *out, size_t cap) {
    if (!out || cap == 0) return TAK_MATCH_FLOWING;
    out[0] = '\0';
    if (!g_match.live || !g_match.client) return TAK_MATCH_FLOWING;
    const TAK_NetClient *c = g_match.client;
    /* No more turns will come, so the battle says why it stands still. */
    if (c->state == TAK_NC_GONE) {
        snprintf(out, cap, "The connection to the game server was lost.");
        return TAK_MATCH_STOPPED;
    }
    /* Let go by the server, a world it could no longer bring back. */
    if (c->state == TAK_NC_REFUSED) {
        snprintf(out, cap, "%s", c->reject.text[0] ? c->reject.text
                                                     : "The game server let this game go.");
        return TAK_MATCH_STOPPED;
    }
    if (c->pace.reason == TAK_PACE_DESYNC_HALT) {
        snprintf(out, cap, "The game stopped: the players' battles no longer agree.");
        return TAK_MATCH_STOPPED;
    }
    uint8_t seat = TAK_NET_SEAT_NONE;
    int secs = -1;
    if (c->status.status == TAK_PSTATUS_LOST && c->status.seat < TAK_NET_SEATS) {
        seat = c->status.seat;
        secs = (int)c->status.countdown_secs;
    } else if (c->pace.reason == TAK_PACE_WAITING_FOR_PLAYER && c->pace.paused &&
               c->pace.seat < TAK_NET_SEATS) {
        seat = c->pace.seat;
    }
    if (seat != TAK_NET_SEAT_NONE && seat != g_match.seat) {
        if (secs >= 0) snprintf(out, cap, "Waiting for %s, %d s", seat_name(c, seat), secs);
        else snprintf(out, cap, "Waiting for %s", seat_name(c, seat));
        return TAK_MATCH_STALLED;
    }
    /* The turns still come, slower, while the governor holds the room
     * back for the seats it says lag: the pace's seat first, then any
     * other the server has marked lagging. */
    uint8_t lag[TAK_NET_SEATS];
    int n = 0;
    if (c->pace.reason == TAK_PACE_WAITING_FOR_PLAYER && !c->pace.paused &&
        c->pace.seat < TAK_NET_SEATS && c->pace.seat != g_match.seat)
        lag[n++] = c->pace.seat;
    for (uint8_t s = 0; s < TAK_NET_SEATS; s++) {
        if (s == g_match.seat || (n && lag[0] == s)) continue;
        if (c->seat_status[s] == TAK_PSTATUS_LAGGING) lag[n++] = s;
    }
    if (n == 0) return TAK_MATCH_FLOWING;
    size_t used = (size_t)snprintf(out, cap, "Slowing down to wait for %s",
                                   seat_name(c, lag[0]));
    for (int i = 1; i < n && used < cap; i++)
        used += (size_t)snprintf(out + used, cap - used, "%s%s",
                                 i + 1 == n ? " and " : ", ", seat_name(c, lag[i]));
    return TAK_MATCH_SLOWED;
}

int TAK_Match_Desynced(void) {
    return g_match.live && g_match.client &&
           g_match.client->pace.reason == TAK_PACE_DESYNC_HALT;
}

int TAK_Match_WantsHash(uint32_t tick) {
    return g_match.live && g_match.client && g_match.turn_ticks &&
           (tick % MATCH_HASH_EVERY) == 0;
}

void TAK_Match_TickDone(uint32_t tick, uint32_t state_hash) {
    if (!g_match.live || !g_match.client) return;
    uint32_t hash_tick = TAK_NET_NO_HASH;
    uint64_t hash = 0;
    if (TAK_Match_WantsHash(tick)) {
        hash_tick = tick;
        /* The protocol's field is 64 bits and the simulation hash is 32
         * today, so it is widened here rather than the protocol
         * narrowed. A wider hash later needs no change on the wire. */
        hash = (uint64_t)state_hash;
    }
    (void)TAK_NetClient_Ack(g_match.client, g_match.last_turn, hash_tick, hash);
}

int TAK_Match_ReportResult(TAK_MsgMatchResult *m) {
    if (!g_match.live || !g_match.client || !m || g_match.reported) return -1;
    /* The server checks the match id against the one it named in
     * START_GAME, and the stats version says which tally set this is. */
    m->match_id = g_match.client->start.match_id;
    m->stats_version = TAK_NET_STATS_VERSION;
    if (TAK_NetClient_ReportMatchResult(g_match.client, m) != 0) return -1;
    g_match.reported = 1;
    return 0;
}

int TAK_Match_Reported(void) { return g_match.live && g_match.reported; }

int TAK_Match_IsWatching(void) {
    return g_match.live && g_match.seat == TAK_NET_SEAT_NONE;
}

void TAK_Match_SetBeaten(void) {
    if (!g_match.live || g_match.beaten) return;
    g_match.beaten = 1;
    /* A beaten seat watches: its world no longer votes when the players'
     * worlds are compared, and one that parts is rebuilt alone. */
    if (g_match.client && g_match.seat != TAK_NET_SEAT_NONE)
        (void)TAK_NetClient_Resign(g_match.client);
}

int TAK_Match_SendChat(const void *frame, size_t len, void *user) {
    (void)user;
    if (!g_match.live || !g_match.client) return 0;
    TAK_NetFrame f;
    TAK_MsgChat m;
    if (!frame || TAK_Net_Split((const uint8_t *)frame, len, &f) != 0 ||
        f.type != TAK_MSG_CHAT || TAK_Msg_ChatDecode(&m, f.payload, f.payload_len) != 0)
        return -1;
    if (TAK_NetClient_BattleChat(g_match.client, &m) != 0) return -1;
    memcpy(g_match.said[g_match.said_next], m.text, TAK_NET_CHAT_MAX);
    g_match.said_next = (g_match.said_next + 1) % 4;
    return 0;
}

/* Our own line back from the relay. A seated machine is sent a line with
 * no seat only as its own, when the relay counts it a watcher. A real
 * watcher's is known by our name and a line we sent. */
static int match_own_line(const TAK_NetClient *c, const TAK_MsgChat *m) {
    if (m->from_seat != TAK_NET_SEAT_NONE) return m->from_seat == c->seat;
    if (!m->name[0]) return 0;
    if (c->seat != TAK_NET_SEAT_NONE) return 1;
    if (strncmp(m->name, c->name, TAK_NET_NAME_MAX) != 0) return 0;
    for (int i = 0; i < 4; i++) {
        if (!g_match.said[i][0] || strncmp(g_match.said[i], m->text, TAK_NET_CHAT_MAX) != 0)
            continue;
        g_match.said[i][0] = '\0';
        return 1;
    }
    return 0;
}

int TAK_Match_TakeChat(TAK_MsgChat *out) {
    if (!g_match.live || !g_match.client || !out) return 0;
    while (TAK_NetClient_TakeChat(g_match.client, out))
        if (!match_own_line(g_match.client, out)) return 1;
    return 0;
}

/* How many of `list` are called `name`. */
static int name_count(char list[][TAK_NET_NAME_MAX], int n, const char *name) {
    int k = 0;
    for (int i = 0; i < n; i++) if (strcmp(list[i], name) == 0) k++;
    return k;
}

int TAK_Match_WatcherNotice(const char *self, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!g_match.live || !g_match.client) return 0;
    const TAK_MsgRoomState *room = &g_match.client->room;
    int n = room->watchers <= TAK_NET_WATCHERS_MAX ? room->watchers : 0;
    char now[TAK_NET_WATCHERS_MAX][TAK_NET_NAME_MAX];
    int count = 0, skipped_self = 0;
    for (int i = 0; i < n; i++) {
        /* A watcher is not told about itself. */
        if (!skipped_self && self && g_match.seat == TAK_NET_SEAT_NONE &&
            strcmp(room->watcher_name[i], self) == 0) { skipped_self = 1; continue; }
        if (!room->watcher_name[i][0]) continue;
        memcpy(now[count++], room->watcher_name[i], TAK_NET_NAME_MAX);
    }
    for (int i = 0; i < count; i++) {
        if (name_count(now, count, now[i]) <=
            name_count(g_match.watched_by, g_match.watched_count, now[i])) continue;
        memcpy(g_match.watched_by[g_match.watched_count++], now[i], TAK_NET_NAME_MAX);
        snprintf(out, cap, "%s is watching.", now[i]);
        return 1;
    }
    for (int i = 0; i < g_match.watched_count; i++) {
        const char *who = g_match.watched_by[i];
        if (name_count(g_match.watched_by, g_match.watched_count, who) <=
            name_count(now, count, who)) continue;
        snprintf(out, cap, "%s stopped watching.", who);
        g_match.watched_count--;
        memmove(g_match.watched_by[i], g_match.watched_by[i + 1],
                (size_t)(g_match.watched_count - i) * TAK_NET_NAME_MAX);
        return 1;
    }
    return 0;
}
