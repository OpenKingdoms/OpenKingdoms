/*
 * client.c -- the client half of a session, with no transport in it.
 *
 * See tak_net_client.h for why. The short version is that the browser
 * already has a WebSocket in the page and a native build has ws_conn
 * under it, and neither of them should change this file.
 */

#include "tak_net_client.h"
#include "tak_memory.h"
#include "tak_rules.h"

#include <string.h>

static void raise_event(TAK_NetClient *c, TAK_NetClientEventKind k) {
    if (c->event_count >= TAK_NC_EVENTS_MAX) {
        /* A screen that does not poll loses the oldest rather than the
         * newest, because the newest is the one it has not seen. */
        memmove(&c->event[0], &c->event[1],
                sizeof(c->event[0]) * (TAK_NC_EVENTS_MAX - 1));
        c->event_count = TAK_NC_EVENTS_MAX - 1;
    }
    c->event[c->event_count].kind = k;
    c->event_count++;
}

/* A match in play takes snapshots, and so does one being joined under
 * way, whose world comes as a snapshot before its GO. */
static int takes_snapshots(const TAK_NetClient *c) {
    return c->state == TAK_NC_PLAYING ||
           (c->state == TAK_NC_LOADING && (c->start.flags & TAK_STARTF_SNAPSHOT));
}

/* Queue one whole frame. 0 on success. */
static int queue(TAK_NetClient *c, const uint8_t *frame, size_t len) {
    if (len == 0) { c->out_overflow = 1; return -1; }
    if (c->out_len + len > sizeof c->out) {
        /* The host is not sending, or the screen is asking faster than
         * the wire can carry. Either way, say so rather than drop a
         * message quietly: a lost JOIN_ROOM looks like a hung lobby. */
        c->out_overflow = 1;
        return -1;
    }
    memcpy(c->out + c->out_len, frame, len);
    c->out_len += len;
    return 0;
}

/* Encode straight into the out buffer, so nothing is copied twice. */
#define QUEUE_ENCODED(c, call)                                          \
    do {                                                                \
        uint8_t _f[TAK_NET_FRAME_MAX];                                  \
        size_t _n = (call);                                             \
        if (_n == 0) { (c)->out_overflow = 1; return -1; }               \
        return queue((c), _f, _n);                                      \
    } while (0)

void TAK_NetClient_Init(TAK_NetClient *c, const TAK_MsgHello *hello) {
    memset(c, 0, sizeof(*c));
    c->seat = TAK_NET_SEAT_NONE;
    c->room.room_id = 0;
    c->status.seat = TAK_NET_SEAT_NONE;
    c->pace.seat = TAK_NET_SEAT_NONE;
    /* Trimmed as the relay trims it, so our own lines are known. */
    size_t a = 0, b = strnlen(hello->name, sizeof hello->name);
    while (a < b && (hello->name[a] == ' ' || hello->name[a] == '\t')) a++;
    while (b > a && (hello->name[b - 1] == ' ' || hello->name[b - 1] == '\t')) b--;
    if (b - a >= sizeof c->name) b = a + sizeof c->name - 1;
    memcpy(c->name, hello->name + a, b - a);
    uint8_t frame[TAK_NET_FRAME_MAX];
    size_t n = TAK_Msg_HelloEncode(hello, frame, sizeof frame);
    if (n == 0) { c->state = TAK_NC_GONE; c->out_overflow = 1; return; }
    (void)queue(c, frame, n);
    c->state = TAK_NC_GREETING;
}

void TAK_NetClient_Free(TAK_NetClient *c) {
    tak_free(c->snap_out);
    c->snap_out = NULL;
    c->snap_out_len = c->snap_out_sent = 0;
    TAK_NetClient_SnapshotDrop(c);
    TAK_NetClient_MapDrop(c);
    c->map_ask_count = 0;
}

void TAK_NetClient_SnapshotDrop(TAK_NetClient *c) {
    tak_free(c->snap_in);
    c->snap_in = NULL;
    c->snap_in_len = c->snap_in_got = 0;
    c->snap_in_whole = 0;
}

void TAK_NetClient_OnClose(TAK_NetClient *c) {
    if (c->state == TAK_NC_GONE) return;
    c->state = TAK_NC_GONE;
    raise_event(c, TAK_NC_EV_GONE);
}

const uint8_t *TAK_NetClient_Pending(const TAK_NetClient *c, size_t *len) {
    *len = c->out_len;
    return c->out;
}

void TAK_NetClient_Sent(TAK_NetClient *c, size_t len) {
    if (len >= c->out_len) { c->out_len = 0; return; }
    memmove(c->out, c->out + len, c->out_len - len);
    c->out_len -= len;
}

size_t TAK_NetClient_TakeMessage(TAK_NetClient *c, void *out, size_t cap) {
    if (c->out_len == 0) return 0;
    /* The queue holds several frames back to back, so the length is
     * read from the header rather than by splitting: TAK_Net_Split
     * refuses a buffer that is longer than the frame in it, which is
     * right for one message and wrong for a queue. */
    size_t whole = TAK_Net_PeekLen(c->out, c->out_len);
    if (whole == 0) {
        /* Only our own encoders write here, so a frame that does not
         * parse is a bug above rather than a peer. */
        c->out_len = 0;
        c->out_overflow = 1;
        return 0;
    }
    if (whole > cap) return 0;
    memcpy(out, c->out, whole);
    TAK_NetClient_Sent(c, whole);
    return whole;
}

int TAK_NetClient_PollEvent(TAK_NetClient *c, TAK_NetClientEvent *out) {
    if (c->event_count == 0) return 0;
    *out = c->event[0];
    memmove(&c->event[0], &c->event[1],
            sizeof(c->event[0]) * (size_t)(c->event_count - 1));
    c->event_count--;
    return 1;
}

static void turns_reset(TAK_NetClient *c);
static int  hold_turn_run(TAK_NetClient *c, const TAK_MsgTurn *m);

/* Which seat in this room state is ours, or SEAT_NONE. */
static uint8_t seat_of(const TAK_MsgRoomState *rs, uint32_t session_id) {
    if (session_id == 0) return TAK_NET_SEAT_NONE;
    for (int i = 0; i < TAK_NET_SEATS; i++) {
        if (rs->slot[i].client_id == session_id) return (uint8_t)i;
    }
    return TAK_NET_SEAT_NONE;
}

int TAK_NetClient_OnMessage(TAK_NetClient *c, const void *msg, size_t len,
                            uint64_t now_ms) {
    if (c->state == TAK_NC_GONE) return -1;
    TAK_NetFrame f;
    if (TAK_Net_Split(msg, len, &f) != 0) return -1;
    c->heard_ms = now_ms;

    switch (f.type) {
    case TAK_MSG_WELCOME: {
        TAK_MsgWelcome w;
        if (TAK_Msg_WelcomeDecode(&w, f.payload, f.payload_len) != 0) return -1;
        c->welcome = w;
        c->session_id = w.session_id;
        c->state = TAK_NC_LOBBY;
        raise_event(c, TAK_NC_EV_WELCOMED);
        return 0;
    }

    case TAK_MSG_REJECT: {
        TAK_MsgReject r;
        if (TAK_Msg_RejectDecode(&r, f.payload, f.payload_len) != 0) return -1;
        c->reject = r;
        /* A refusal before the welcome ends the session. One after it
         * is an answer to something we asked, a room that filled up or
         * a password that did not match, and the lobby stays up. */
        if (c->state == TAK_NC_GREETING) c->state = TAK_NC_REFUSED;
        /* Let go from a match, which no more turns will reach. One still
         * waiting for its snapshot has built nothing and is in the lobby. */
        if ((c->state == TAK_NC_PLAYING || c->state == TAK_NC_LOADING) &&
            r.reason == TAK_REJECT_GAME_CLOSED && r.detail == TAK_REJECT_DETAIL_LET_GO)
            c->state = c->state == TAK_NC_LOADING && (c->start.flags & TAK_STARTF_SNAPSHOT)
                     ? TAK_NC_LOBBY : TAK_NC_REFUSED;
        raise_event(c, TAK_NC_EV_REFUSED);
        return 0;
    }

    case TAK_MSG_PING: {
        TAK_MsgPing p;
        if (TAK_Msg_PingDecode(&p, f.payload, f.payload_len) != 0) return -1;
        /* The timestamp goes back unchanged. It is the server's clock
         * and only the server can read it, which is what makes the
         * round trip a measurement rather than two guesses. */
        uint8_t frame[TAK_NET_FRAME_MAX];
        size_t n = TAK_Msg_PingEncode(TAK_MSG_PONG, &p, frame, sizeof frame);
        return queue(c, frame, n);
    }

    case TAK_MSG_PONG: {
        TAK_MsgPong p;
        if (TAK_Msg_PingDecode(&p, f.payload, f.payload_len) != 0) return -1;
        /* At least 1, so 0 still means not measured yet. */
        if (now_ms >= p.sent_ms) {
            uint64_t rtt = now_ms - p.sent_ms;
            c->ping_ms = rtt > 0xffffu ? 0xffffu : rtt ? (uint32_t)rtt : 1u;
        }
        return 0;
    }

    case TAK_MSG_ROOM_LIST: {
        TAK_MsgRoomList rl;
        if (TAK_Msg_RoomListDecode(&rl, f.payload, f.payload_len) != 0) return -1;
        c->rooms = rl;
        raise_event(c, TAK_NC_EV_ROOM_LIST);
        return 0;
    }

    case TAK_MSG_ROOM_STATE: {
        TAK_MsgRoomState rs;
        if (TAK_Msg_RoomStateDecode(&rs, f.payload, f.payload_len) != 0) return -1;
        /* A snapshot older than the one in hand is a reordering the
         * transport should not produce, but the revision is there so
         * the screen is never walked backwards if it does. */
        if (c->room.room_id == rs.room_id && rs.revision < c->room.revision) {
            return 0;
        }
        c->room = rs;
        /* Once a match is under way the seat comes from START_GAME and
         * the snapshot must not move it. The server keeps sending room
         * states through the load, for the rows and the ping column. */
        if (c->state != TAK_NC_LOADING && c->state != TAK_NC_PLAYING) {
            c->seat = seat_of(&rs, c->session_id);
            c->state = TAK_NC_ROOM;
        }
        raise_event(c, TAK_NC_EV_ROOM_STATE);
        return 0;
    }

    case TAK_MSG_CHAT: {
        TAK_MsgChat m;
        if (TAK_Msg_ChatDecode(&m, f.payload, f.payload_len) != 0) return -1;
        c->chat = m;
        /* A full inbox loses its oldest line, the one longest on show. */
        if (c->chat_in_count >= TAK_NC_CHAT_IN) {
            memmove(&c->chat_in[0], &c->chat_in[1], sizeof(c->chat_in[0]) * (TAK_NC_CHAT_IN - 1));
            c->chat_in_count = TAK_NC_CHAT_IN - 1;
        }
        c->chat_in[c->chat_in_count++] = m;
        raise_event(c, TAK_NC_EV_CHAT);
        return 0;
    }

    case TAK_MSG_START_GAME: {
        TAK_MsgStartGame m;
        if (TAK_Msg_StartGameDecode(&m, f.payload, f.payload_len) != 0) return -1;
        c->start = m;
        c->chat_in_count = 0;
        /* The server names the seat here too, and this one is the one
         * the simulation uses, so it wins over anything the room
         * snapshot said. */
        c->seat = m.your_seat;
        memset(c->seat_status, TAK_PSTATUS_CONNECTED, sizeof c->seat_status);
        turns_reset(c);
        c->resigned = 0;
        /* Nothing of a snapshot outlives the match it was for. */
        c->snap_asked = 0;
        c->snap_waiting = 0;
        TAK_NetClient_Free(c);
        c->next_turn = 0;
        c->last_turn_held = 0;
        c->cmd_seq = 0;
        c->state = TAK_NC_LOADING;
        raise_event(c, TAK_NC_EV_START_GAME);
        return 0;
    }

    case TAK_MSG_LOAD_STATE: {
        TAK_MsgLoadState m;
        if (TAK_Msg_LoadStateDecode(&m, f.payload, f.payload_len) != 0) return -1;
        c->load_state = m;
        raise_event(c, TAK_NC_EV_LOAD_STATE);
        return 0;
    }

    case TAK_MSG_GO: {
        TAK_MsgGo m;
        if (TAK_Msg_GoDecode(&m, f.payload, f.payload_len) != 0) return -1;
        /* Already playing: a resync. What is held belongs to the world
         * being thrown away, and the log comes again from first_turn. */
        c->snap_waiting = 0;
        /* A match joined from a snapshot holds nothing from before its GO:
         * the log comes from the snapshot's turn, in order. */
        if (c->state == TAK_NC_LOADING && (c->start.flags & TAK_STARTF_SNAPSHOT))
            turns_reset(c);
        if (c->state == TAK_NC_PLAYING) {
            turns_reset(c);
            c->resync = 1;
            /* A snapshot for any other turn, whole or part way, is of an
             * attempt the relay gave up on. */
            uint32_t ticks = c->start.turn_ticks ? c->start.turn_ticks : 3;
            if (c->snap_in && c->snap_in_tick != m.first_turn * ticks)
                TAK_NetClient_SnapshotDrop(c);
        }
        c->next_turn = m.first_turn;
        c->state = TAK_NC_PLAYING;
        raise_event(c, TAK_NC_EV_GO);
        return 0;
    }

    case TAK_MSG_SNAP_REQUEST: {
        TAK_MsgSnapRequest m;
        if (TAK_Msg_SnapRequestDecode(&m, f.payload, f.payload_len) != 0) return -1;
        if (!takes_snapshots(c) || !m.snap_id) return 0;
        /* This world parted: it stops while another is sent for it. */
        if (m.wait) {
            c->snap_waiting = 1;
            c->snap_in_id = m.snap_id;
            return 0;
        }
        /* The world takes it at its next hashed tick. A newer request
         * replaces one not yet answered. */
        c->snap_asked = m.snap_id;
        return 0;
    }

    case TAK_MSG_SNAP_DATA: {
        TAK_MsgSnapData m;
        if (TAK_Msg_SnapDataDecode(&m, f.payload, f.payload_len) != 0) return -1;
        if (!takes_snapshots(c) || m.total == 0) return 0;
        /* A new snapshot starts over, and pieces arrive in order. */
        if (m.snap_id != c->snap_in_id || m.offset == 0) {
            TAK_NetClient_SnapshotDrop(c);
            if (m.offset != 0) return 0;
            c->snap_in_id = m.snap_id;
            c->snap_in = (uint8_t *)tak_malloc(m.total);
            /* No room for it: say so, and the relay sends the log. */
            if (!c->snap_in) { (void)TAK_NetClient_SnapshotResult(c, 0); return 0; }
            c->snap_in_tick = m.tick;
            c->snap_in_len = m.total;
        }
        if (!c->snap_in || m.offset != c->snap_in_got || m.total != c->snap_in_len ||
            m.tick != c->snap_in_tick) {
            TAK_NetClient_SnapshotDrop(c);
            return 0;
        }
        if (m.len) memcpy(c->snap_in + m.offset, m.data, m.len);
        c->snap_in_got += m.len;
        if (c->snap_in_got == c->snap_in_len) c->snap_in_whole = 1;
        return 0;
    }

    case TAK_MSG_MAP_REQUEST: {
        TAK_MsgMapRequest m;
        if (TAK_Msg_MapRequestDecode(&m, f.payload, f.payload_len) != 0) return -1;
        if (c->state != TAK_NC_ROOM || c->room.host_client_id != c->session_id) return 0;
        for (int i = 0; i < c->map_ask_count; i++)
            if (c->map_asks[i].client_id == m.client_id && c->map_asks[i].offset == m.offset)
                return 0;
        /* A full list drops the request, and the relay lets the player
         * ask again. */
        if (c->map_ask_count < TAK_NC_MAP_ASKS) c->map_asks[c->map_ask_count++] = m;
        return 0;
    }

    case TAK_MSG_MAP_DATA: {
        TAK_MsgMapData m;
        if (TAK_Msg_MapDataDecode(&m, f.payload, f.payload_len) != 0) return -1;
        if (c->state != TAK_NC_ROOM || !c->map_in_on || c->map_in_bad ||
            memcmp(m.fingerprint, c->map_in_fp, sizeof m.fingerprint) != 0) return 0;
        c->map_in_heard_ms = now_ms ? now_ms : 1;
        if (m.total == 0) { c->map_in_refused = 1; return 0; }
        if (!c->map_in) {
            c->map_in = (uint8_t *)tak_malloc(m.total);
            if (!c->map_in) { c->map_in_bad = 1; return 0; }
            c->map_in_total = m.total;
        }
        if (m.total != c->map_in_total) { c->map_in_bad = 1; return 0; }
        uint32_t piece = m.offset / TAK_NET_MAP_CHUNK;
        uint8_t bit = (uint8_t)(1u << (piece & 7u));
        if (c->map_in_have[piece >> 3] & bit) return 0;
        memcpy(c->map_in + m.offset, m.data, m.len);
        c->map_in_have[piece >> 3] |= bit;
        c->map_in_got += m.len;
        return 0;
    }

    case TAK_MSG_TURN: {
        TAK_MsgTurn m;
        if (TAK_Msg_TurnDecode(&m, f.payload, f.payload_len) != 0) return -1;
        /* A turn before GO is one the server sent as the match opened.
         * Holding it is right: GO says which turn to start at and the
         * ring is already in order. */
        if (c->state != TAK_NC_PLAYING && c->state != TAK_NC_LOADING) return 0;
        if (hold_turn_run(c, &m) != 0) return -1;
        raise_event(c, TAK_NC_EV_TURN);
        return 0;
    }

    case TAK_MSG_PACE: {
        TAK_MsgPace m;
        if (TAK_Msg_PaceDecode(&m, f.payload, f.payload_len) != 0) return -1;
        c->pace = m;
        raise_event(c, TAK_NC_EV_PACE);
        return 0;
    }

    case TAK_MSG_PLAYER_STATUS: {
        TAK_MsgPlayerStatus m;
        if (TAK_Msg_PlayerStatusDecode(&m, f.payload, f.payload_len) != 0) {
            return -1;
        }
        c->status = m;
        if (m.seat < TAK_NET_SEATS) c->seat_status[m.seat] = m.status;
        raise_event(c, TAK_NC_EV_PLAYER_STATUS);
        return 0;
    }

    default:
        /* A type this build does not know is skipped, not refused.
         * Every message carries its length for exactly this, so an
         * older client can sit in a room on a newer server. */
        return 0;
    }
}

void TAK_NetClient_Heartbeat(TAK_NetClient *c, uint64_t now_ms) {
    if (c->state == TAK_NC_IDLE || c->state == TAK_NC_GREETING ||
        c->state == TAK_NC_REFUSED || c->state == TAK_NC_GONE) return;
    if (c->next_ping_ms && now_ms < c->next_ping_ms) return;
    c->next_ping_ms = now_ms + TAK_NC_PING_MS;
    /* Our own clock, which the relay echoes unchanged in its PONG. */
    TAK_MsgPing p;
    p.seq = ++c->ping_seq;
    p.sent_ms = now_ms;
    uint8_t frame[64];
    (void)queue(c, frame, TAK_Msg_PingEncode(TAK_MSG_PING, &p, frame, sizeof frame));
}

int TAK_NetClient_Silent(const TAK_NetClient *c, uint64_t now_ms) {
    if (c->state != TAK_NC_PLAYING || !c->heard_ms || now_ms < c->heard_ms) return 0;
    return now_ms - c->heard_ms >= TAK_NC_SILENT_MS;
}

/* ── What a screen asks for ────────────────────────────────────────── */

/* Everything below refuses before the welcome, because the server
 * refuses it too and a screen finding out here is quicker. */
static int ready(const TAK_NetClient *c) {
    return c->state == TAK_NC_LOBBY || c->state == TAK_NC_ROOM;
}

int TAK_NetClient_ListRooms(TAK_NetClient *c) {
    if (!ready(c)) return -1;
    TAK_MsgListRooms m;
    memset(&m, 0, sizeof m);
    QUEUE_ENCODED(c, TAK_Msg_ListRoomsEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_CreateRoom(TAK_NetClient *c, const TAK_MsgCreateRoom *m) {
    if (!ready(c)) return -1;
    QUEUE_ENCODED(c, TAK_Msg_CreateRoomEncode(m, _f, sizeof _f));
}

int TAK_NetClient_JoinRoom(TAK_NetClient *c, const TAK_MsgJoinRoom *m) {
    if (!ready(c)) return -1;
    QUEUE_ENCODED(c, TAK_Msg_JoinRoomEncode(m, _f, sizeof _f));
}

int TAK_NetClient_LeaveRoom(TAK_NetClient *c) {
    if (c->state != TAK_NC_ROOM && c->state != TAK_NC_LOADING &&
        c->state != TAK_NC_PLAYING) return -1;
    uint8_t frame[TAK_NET_FRAME_MAX];
    size_t n = TAK_Msg_EmptyEncode(TAK_MSG_LEAVE_ROOM, frame, sizeof frame);
    if (n == 0) { c->out_overflow = 1; return -1; }
    if (queue(c, frame, n) != 0) return -1;
    /* The server answers with a room list rather than a room state, so
     * the screen is told here instead of waiting to be told twice. */
    memset(&c->room, 0, sizeof c->room);
    c->seat = TAK_NET_SEAT_NONE;
    c->state = TAK_NC_LOBBY;
    /* A match left behind holds turns nobody will take. */
    turns_reset(c);
    TAK_NetClient_MapDrop(c);
    c->map_ask_count = 0;
    raise_event(c, TAK_NC_EV_LEFT_ROOM);
    return 0;
}

/* ── The room's map ─────────────────────────────────────────────────── */

void TAK_NetClient_MapDrop(TAK_NetClient *c) {
    tak_free(c->map_in);
    c->map_in = NULL;
    c->map_in_total = c->map_in_got = 0;
    c->map_in_on = c->map_in_refused = c->map_in_bad = 0;
    c->map_in_heard_ms = 0;
    memset(c->map_in_have, 0, sizeof c->map_in_have);
    memset(c->map_in_fp, 0, sizeof c->map_in_fp);
}

void TAK_NetClient_MapBegin(TAK_NetClient *c, const uint8_t fp[TAK_NET_FINGERPRINT_BYTES],
                            uint64_t now_ms) {
    TAK_NetClient_MapDrop(c);
    memcpy(c->map_in_fp, fp, sizeof c->map_in_fp);
    c->map_in_on = 1;
    c->map_in_heard_ms = now_ms ? now_ms : 1;
}

int TAK_NetClient_MapAsk(TAK_NetClient *c, uint32_t offset) {
    if (c->state != TAK_NC_ROOM || !c->map_in_on) return -1;
    TAK_MsgMapRequest m;
    memset(&m, 0, sizeof m);
    memcpy(m.fingerprint, c->map_in_fp, sizeof m.fingerprint);
    m.offset = offset;
    QUEUE_ENCODED(c, TAK_Msg_MapRequestEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_MapHave(const TAK_NetClient *c, uint32_t offset) {
    uint32_t piece = offset / TAK_NET_MAP_CHUNK;
    if (!c->map_in || offset >= c->map_in_total) return 0;
    return (c->map_in_have[piece >> 3] >> (piece & 7u)) & 1u;
}

int TAK_NetClient_MapTakeAsk(TAK_NetClient *c, TAK_MsgMapRequest *out) {
    if (c->map_ask_count == 0) return 0;
    *out = c->map_asks[0];
    c->map_ask_count--;
    memmove(&c->map_asks[0], &c->map_asks[1], sizeof(c->map_asks[0]) * c->map_ask_count);
    return 1;
}

int TAK_NetClient_MapCanSend(const TAK_NetClient *c) {
    return c->state == TAK_NC_ROOM &&
           c->out_len + TAK_NET_FRAME_HEADER + 64u + TAK_NET_MAP_CHUNK <= sizeof c->out / 2;
}

int TAK_NetClient_MapSend(TAK_NetClient *c, const TAK_MsgMapData *m) {
    if (!TAK_NetClient_MapCanSend(c)) return -1;
    QUEUE_ENCODED(c, TAK_Msg_MapDataEncode(m, _f, sizeof _f));
}

/* The fields that change your own row rather than the room. The server
 * refuses one of these unless it names the seat the sender sits in, so
 * the client fills that in and a screen never has to know. The other
 * fields are the host changing the room, where the seat names whoever
 * is being kicked or blocked and is the caller to give. */
static int own_row_field(uint8_t field) {
    switch (field) {
    case TAK_EDIT_SIDE:
    case TAK_EDIT_COLOUR:
    case TAK_EDIT_TEAM:
    case TAK_EDIT_NAME:
    case TAK_EDIT_WATCH:
    case TAK_EDIT_READY:
    case TAK_EDIT_HAVE_MAP:
    case TAK_EDIT_START:
    case TAK_EDIT_MAP_STATE:
        return 1;
    default:
        return 0;
    }
}

int TAK_NetClient_EditRoom(TAK_NetClient *c, const TAK_MsgRoomEdit *m) {
    if (c->state != TAK_NC_ROOM) return -1;
    TAK_MsgRoomEdit e = *m;
    if (own_row_field(e.field)) {
        if (c->seat == TAK_NET_SEAT_NONE) return -1;
        e.seat = c->seat;
    }
    /* Nobody readies for rules this machine may not play: the host may
     * change them after a join, and a join by code never saw them. */
    if (e.field == TAK_EDIT_READY && c->seat < TAK_NET_SEATS &&
        !c->room.slot[c->seat].ready &&
        TAK_Rules_RoomRefusal(c->room.options, NULL, 0) != 0) return -1;
    QUEUE_ENCODED(c, TAK_Msg_RoomEditEncode(&e, _f, sizeof _f));
}

int TAK_NetClient_EditComputer(TAK_NetClient *c, uint8_t seat,
                               uint8_t field, uint32_t value) {
    if (c->state != TAK_NC_ROOM || seat >= TAK_NET_SEATS) return -1;
    if (field != TAK_EDIT_SIDE && field != TAK_EDIT_COLOUR &&
        field != TAK_EDIT_TEAM) return -1;
    TAK_MsgRoomEdit e;
    memset(&e, 0, sizeof e);
    e.field = field;
    e.seat = seat;
    e.value = value;
    QUEUE_ENCODED(c, TAK_Msg_RoomEditEncode(&e, _f, sizeof _f));
}

int TAK_NetClient_Resign(TAK_NetClient *c) {
    if (c->state != TAK_NC_PLAYING || c->seat == TAK_NET_SEAT_NONE) return -1;
    if (c->resigned) return 0;
    c->resigned = 1;
    TAK_MsgRoomEdit e;
    memset(&e, 0, sizeof e);
    e.field = TAK_EDIT_WATCH;
    e.seat = c->seat;
    e.value = 1;
    QUEUE_ENCODED(c, TAK_Msg_RoomEditEncode(&e, _f, sizeof _f));
}

int TAK_NetClient_Chat(TAK_NetClient *c, const TAK_MsgChat *m) {
    if (!ready(c)) return -1;
    QUEUE_ENCODED(c, TAK_Msg_ChatEncode(m, _f, sizeof _f));
}

int TAK_NetClient_BattleChat(TAK_NetClient *c, const TAK_MsgChat *m) {
    if (c->state != TAK_NC_LOADING && c->state != TAK_NC_PLAYING) return -1;
    uint8_t frame[TAK_NET_FRAME_MAX];
    size_t n = TAK_Msg_ChatEncode(m, frame, sizeof frame);
    /* Half the queue at most, as snapshot pieces take, so the acks and
     * orders that share it always have room. */
    if (n == 0 || c->out_len + n > sizeof c->out / 2) return -1;
    return queue(c, frame, n);
}

int TAK_NetClient_TakeChat(TAK_NetClient *c, TAK_MsgChat *out) {
    if (c->chat_in_count == 0) return 0;
    *out = c->chat_in[0];
    c->chat_in_count--;
    memmove(&c->chat_in[0], &c->chat_in[1], sizeof(c->chat_in[0]) * c->chat_in_count);
    return 1;
}

int TAK_NetClient_Start(TAK_NetClient *c) {
    if (c->state != TAK_NC_ROOM) return -1;
    uint8_t frame[TAK_NET_FRAME_MAX];
    size_t n = TAK_Msg_EmptyEncode(TAK_MSG_START, frame, sizeof frame);
    if (n == 0) { c->out_overflow = 1; return -1; }
    return queue(c, frame, n);
}

/* ── The match ─────────────────────────────────────────────────────── */

/* The turn ring. Commands are copied into one arena and the entries
 * point into it, so a turn is freed by taking it and the whole thing
 * is one allocation that never grows.
 *
 * Turns are taken strictly in order, so the arena empties from the
 * front. When it is empty it resets to the start, which is what keeps
 * a match that runs for an hour inside a fixed buffer. */

static void turns_reset(TAK_NetClient *c) {
    c->held_head = 0;
    c->held_count = 0;
    c->held_turns = 0;
    c->cmd_count = 0;
    c->arena_len = 0;
    c->turns_lost = 0;
}

/* Move what is still held to the front of the command arrays and the
 * arena. Turns are taken from the front, so a match that never empties
 * its ring, one catching up while new turns keep coming, still reuses
 * the space its taken turns held. */
static void turns_compact(TAK_NetClient *c) {
    if (c->held_count == 0) { c->cmd_count = 0; c->arena_len = 0; return; }
    uint32_t first = c->held[c->held_head].first_cmd;
    if (first == 0) return;
    uint32_t base = first < c->cmd_count ? c->cmd_off[first] : c->arena_len;
    uint32_t n = c->cmd_count - first;
    memmove(c->cmd_len, c->cmd_len + first, n * sizeof c->cmd_len[0]);
    memmove(c->cmd_off, c->cmd_off + first, n * sizeof c->cmd_off[0]);
    for (uint32_t i = 0; i < n; i++) c->cmd_off[i] -= base;
    memmove(c->arena, c->arena + base, c->arena_len - base);
    c->arena_len -= base;
    c->cmd_count = n;
    for (uint32_t i = 0; i < c->held_count; i++)
        c->held[(c->held_head + i) % TAK_NC_TURNS_MAX].first_cmd -= first;
}

static int hold_turn(TAK_NetClient *c, const TAK_MsgTurn *m, uint16_t run) {
    /* Room for the commands first, so a turn is either whole or not
     * held at all. A half held turn is a hole in the stream, and a
     * simulation cannot run over a hole. */
    uint32_t need_cmds = 0, need_bytes = 0;
    for (int e = 0; e < m->entry_count; e++) {
        need_cmds += m->entry[e].count;
        for (int k = 0; k < m->entry[e].count; k++) {
            need_bytes += m->entry[e].cmd[k].len;
        }
    }
    if (c->cmd_count + need_cmds > TAK_NC_CMDS_MAX ||
        c->arena_len + need_bytes > TAK_NC_TURN_ARENA) turns_compact(c);
    if (c->held_count >= TAK_NC_TURNS_MAX ||
        c->cmd_count + need_cmds > TAK_NC_CMDS_MAX ||
        c->arena_len + need_bytes > TAK_NC_TURN_ARENA) {
        /* Nothing has been taken for a while and the buffer is full.
         * Reclaiming the front would only help if turns were being
         * taken, so this is the honest end of the road. */
        c->turns_lost = 1;
        return -1;
    }

    uint32_t slot = (c->held_head + c->held_count) % TAK_NC_TURNS_MAX;
    c->held[slot].turn = m->turn;
    c->held[slot].run = m->entry_count ? 1 : run;
    c->held[slot].entry_count = m->entry_count;
    c->held[slot].first_cmd = c->cmd_count;
    for (int e = 0; e < m->entry_count; e++) {
        c->held[slot].seat[e] = m->entry[e].seat;
        c->held[slot].count[e] = m->entry[e].count;
        for (int k = 0; k < m->entry[e].count; k++) {
            uint16_t len = m->entry[e].cmd[k].len;
            c->cmd_len[c->cmd_count] = len;
            c->cmd_off[c->cmd_count] = c->arena_len;
            if (len > 0 && m->entry[e].cmd[k].data) {
                memcpy(c->arena + c->arena_len, m->entry[e].cmd[k].data, len);
            }
            c->arena_len += len;
            c->cmd_count++;
        }
    }
    c->held_count++;
    c->held_turns += c->held[slot].run;
    c->last_turn_held = m->turn + c->held[slot].run - 1u;
    return 0;
}

/* An empty run says this turn and the next run-1 carry nothing, which
 * is how a quiet match costs a few bytes a second instead of a frame
 * each. It is held as one entry and handed out a turn at a time, so
 * the simulation still sees every turn. */
static int hold_turn_run(TAK_NetClient *c, const TAK_MsgTurn *m) {
    uint16_t run = m->empty_run ? m->empty_run : 1;
    if (m->entry_count && run > 1) {
        /* A turn with commands never stands for a run: the run's other
         * turns are empty ones after it. */
        if (hold_turn(c, m, 1) != 0) return -1;
        TAK_MsgTurn empty;
        memset(&empty, 0, sizeof empty);
        empty.turn = m->turn + 1u;
        return hold_turn(c, &empty, (uint16_t)(run - 1u));
    }
    return hold_turn(c, m, run);
}

uint32_t TAK_NetClient_TurnsHeld(const TAK_NetClient *c) {
    return c->held_turns;
}

int TAK_NetClient_NextTurnCommands(const TAK_NetClient *c) {
    if (c->held_count == 0) return -1;
    int n = 0;
    uint32_t slot = c->held_head;
    for (int e = 0; e < c->held[slot].entry_count; e++) n += c->held[slot].count[e];
    return n;
}

int TAK_NetClient_TakeTurn(TAK_NetClient *c, TAK_NetTurn *out) {
    if (c->held_count == 0) return 0;
    uint32_t slot = c->held_head;
    out->turn = c->held[slot].turn;
    out->entry_count = c->held[slot].entry_count;
    if (c->held[slot].run > 1) {
        /* One turn of an empty run. The rest stay held. */
        c->held[slot].turn++;
        c->held[slot].run--;
        c->held_turns--;
        c->next_turn = out->turn + 1;
        return 1;
    }
    uint32_t ci = c->held[slot].first_cmd;
    for (int e = 0; e < out->entry_count; e++) {
        out->entry[e].seat = c->held[slot].seat[e];
        out->entry[e].count = c->held[slot].count[e];
        for (int k = 0; k < out->entry[e].count; k++) {
            out->entry[e].len[k] = c->cmd_len[ci];
            out->entry[e].data[k] = c->arena + c->cmd_off[ci];
            ci++;
        }
    }
    c->held_head = (c->held_head + 1) % TAK_NC_TURNS_MAX;
    c->held_count--;
    c->held_turns--;
    c->next_turn = out->turn + 1;
    /* Everything held has been taken, so the arena starts again. The
     * caller reads the bytes before its next call, which is the same
     * contract the connection pump makes. */
    if (c->held_count == 0) {
        c->cmd_count = 0;
        c->arena_len = 0;
    }
    return 1;
}

int TAK_NetClient_ReportLoadProgress(TAK_NetClient *c, uint8_t percent) {
    if (c->state != TAK_NC_LOADING) return -1;
    TAK_MsgLoadProgress m;
    m.percent = percent;
    QUEUE_ENCODED(c, TAK_Msg_LoadProgressEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_ReportLoaded(TAK_NetClient *c, uint64_t world_hash) {
    if (c->state != TAK_NC_LOADING) return -1;
    TAK_MsgLoaded m;
    m.world_hash = world_hash;
    QUEUE_ENCODED(c, TAK_Msg_LoadedEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_SendCommands(TAK_NetClient *c, const TAK_CmdBlob *cmd,
                               int count) {
    if (c->state != TAK_NC_PLAYING) return -1;
    if (count < 0 || count > TAK_NET_CMDS_PER_MSG) return -1;
    TAK_MsgCmd m;
    memset(&m, 0, sizeof m);
    /* The sequence number is ours and rises. It is not what orders the
     * commands, the turn is, but it lets the server see a gap. */
    m.client_seq = ++c->cmd_seq;
    m.count = (uint8_t)count;
    for (int i = 0; i < count; i++) m.cmd[i] = cmd[i];
    QUEUE_ENCODED(c, TAK_Msg_CmdEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_Ack(TAK_NetClient *c, uint32_t last_turn,
                      uint32_t hash_tick, uint64_t state_hash) {
    if (c->state != TAK_NC_PLAYING) return -1;
    TAK_MsgAck m;
    m.last_turn = last_turn;
    m.hash_tick = hash_tick;
    m.state_hash = state_hash;
    QUEUE_ENCODED(c, TAK_Msg_AckEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_SnapshotGive(TAK_NetClient *c, uint8_t *bytes, uint32_t len,
                               uint32_t tick) {
    uint32_t id = c->snap_asked;
    c->snap_asked = 0;
    if (!id || c->state != TAK_NC_PLAYING) { tak_free(bytes); return -1; }
    tak_free(c->snap_out);
    if (len > TAK_NET_SNAP_MAX) { tak_free(bytes); bytes = NULL; }
    c->snap_out = bytes;
    c->snap_out_id = id;
    c->snap_out_tick = tick;
    c->snap_out_len = bytes ? len : 0;
    c->snap_out_sent = 0;
    if (bytes) return 0;
    /* Cannot: a total of 0 says so, and the relay replays the log. */
    TAK_MsgSnapData m;
    memset(&m, 0, sizeof m);
    m.snap_id = id;
    QUEUE_ENCODED(c, TAK_Msg_SnapDataEncode(&m, _f, sizeof _f));
}

size_t TAK_NetClient_SnapshotPump(TAK_NetClient *c, size_t budget) {
    size_t queued = 0;
    while (c->snap_out && c->snap_out_sent < c->snap_out_len && queued < budget) {
        TAK_MsgSnapData m;
        m.snap_id = c->snap_out_id;
        m.tick = c->snap_out_tick;
        m.total = c->snap_out_len;
        m.offset = c->snap_out_sent;
        uint32_t left = c->snap_out_len - c->snap_out_sent;
        m.len = (uint16_t)(left < TAK_NET_SNAP_CHUNK ? left : TAK_NET_SNAP_CHUNK);
        m.data = c->snap_out + c->snap_out_sent;
        uint8_t frame[TAK_NET_FRAME_MAX];
        size_t n = TAK_Msg_SnapDataEncode(&m, frame, sizeof frame);
        /* Leave room for the acks and orders that share the queue. */
        if (!n || c->out_len + n > sizeof c->out / 2 || queue(c, frame, n) != 0) break;
        c->snap_out_sent += m.len;
        queued += n;
    }
    if (c->snap_out && c->snap_out_sent >= c->snap_out_len) {
        tak_free(c->snap_out);
        c->snap_out = NULL;
    }
    return queued;
}

int TAK_NetClient_SnapshotResult(TAK_NetClient *c, int ok) {
    if (!takes_snapshots(c) || !c->snap_in_id) return -1;
    TAK_MsgSnapResult m;
    m.snap_id = c->snap_in_id;
    m.ok = (uint8_t)(ok ? 1 : 0);
    QUEUE_ENCODED(c, TAK_Msg_SnapResultEncode(&m, _f, sizeof _f));
}

int TAK_NetClient_ReportMatchResult(TAK_NetClient *c,
                                    const TAK_MsgMatchResult *m) {
    if (c->state != TAK_NC_PLAYING) return -1;
    QUEUE_ENCODED(c, TAK_Msg_MatchResultEncode(m, _f, sizeof _f));
}
