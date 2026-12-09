/*
 * net_session.c -- the one multiplayer session the game is in.
 *
 * See tak_net_session.h for why this sits between the screens and the
 * link rather than either owning the other.
 */

#include "tak_data_fingerprint.h"
#include "tak_net_session.h"
#include "tak_modset.h"
#include "tak_net_link.h"
#include "tak_net_player.h"
#include "tak_paths.h"
#include "tak_settings.h"
#include "tak_savegame.h"

#include <SDL.h>
#include <stdint.h>
#include <time.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#  include <unistd.h>
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

/* Which float environment this build simulates in. Every native build
 * used to claim one class, and the handshake then let two of them into
 * one room (docs/notes/2026-09-04-multiplayer-hapinet.md). */
#define SESSION_DETERMINISM_CLASS TAK_Net_DeterminismClass()

uint8_t NetSession_DeterminismClass(void) { return SESSION_DETERMINISM_CLASS; }

static struct {
    NetSessionState state;
    TAK_NetClient   client;
    const char     *why;
    uint8_t         has_link;
    /* A snapshot that came down whole and reads as a save, waiting for
     * the GO that names its turn, and the id last read. */
    TAK_SaveGame   *snap;
    uint32_t        snap_tick;
    /* When the one pending last moved, and how far it had come. */
    uint64_t        snap_since_ms;
    uint32_t        snap_progress;
    uint64_t        snap_piece_ms;  /* the last piece sent up */
} g_session;

/* Queue a snapshot going up while the link keeps up, and read one that
 * came down, telling the relay whether it can be taken. */
int NetSession_SnapshotPending(void);
#define SNAP_BACKLOG_MAX (32u * 1024u)
#define SNAP_PENDING_MS  60000u
/* A piece every 50 ms at most, about 320 KB a second: the uplink that
 * carries it carries this player's acks and orders too. */
#define SNAP_PIECE_MS    50u
static void session_snapshots(uint64_t now_ms) {
    TAK_NetClient *c = &g_session.client;
    if (c->snap_out && (!g_session.has_link || TAK_NetLink_Backlog() < SNAP_BACKLOG_MAX) &&
        (!g_session.has_link || now_ms - g_session.snap_piece_ms >= SNAP_PIECE_MS)) {
        if (TAK_NetClient_SnapshotPump(c, TAK_NET_SNAP_CHUNK)) g_session.snap_piece_ms = now_ms;
    }
    /* One that stops arriving, or whose GO never comes, gives way to the
     * whole log rather than hold the battle behind a plate. */
    uint32_t progress = c->snap_in_got + (g_session.snap ? 1u : 0u);
    if (!NetSession_SnapshotPending()) g_session.snap_since_ms = 0;
    else if (!g_session.snap_since_ms || progress != g_session.snap_progress) {
        g_session.snap_since_ms = now_ms ? now_ms : 1;
        g_session.snap_progress = progress;
    } else if (now_ms - g_session.snap_since_ms > SNAP_PENDING_MS) {
        fprintf(stderr, "Match: the snapshot never came whole, asking for the log\n");
        if (g_session.snap) Save_ReadClose(g_session.snap);
        g_session.snap = NULL;
        g_session.snap_since_ms = 0;
        c->snap_waiting = 0;
        TAK_NetClient_SnapshotDrop(c);
        (void)TAK_NetClient_SnapshotResult(c, 0);
        return;
    }
    if (!c->snap_in_whole) return;
    char err[192];
    TAK_SaveGame *sg = Save_ReadMemory(c->snap_in, c->snap_in_len, err, sizeof err);
    if (!sg) fprintf(stderr, "Match: the snapshot cannot be read: %s\n", err);
    if (g_session.snap) Save_ReadClose(g_session.snap);
    g_session.snap = sg;
    g_session.snap_tick = c->snap_in_tick;
    TAK_NetClient_SnapshotDrop(c);
    (void)TAK_NetClient_SnapshotResult(c, sg != NULL);
}

int NetSession_SnapshotPending(void) {
    /* Nothing more comes to a client let go or cut off. */
    if (g_session.client.state == TAK_NC_REFUSED || g_session.client.state == TAK_NC_GONE)
        return 0;
    return g_session.snap != NULL || g_session.client.snap_in_len > 0 ||
           g_session.client.snap_waiting;
}

TAK_SaveGame *NetSession_TakeSnapshot(uint32_t *tick) {
    TAK_SaveGame *sg = g_session.snap;
    if (tick) *tick = sg ? g_session.snap_tick : 0;
    g_session.snap = NULL;
    return sg;
}

#ifdef __EMSCRIPTEN__
/* The page's own origin as a WebSocket address. A page served over
 * https gets wss, which is what a browser insists on from a secure
 * page. Nothing about a particular deployment is written down here:
 * the page knows where it came from and this asks it. */
/* Where the page says the game server is.
 *
 * A relay is a process holding sockets open and this page is a
 * directory of files, so the two need not be the same host and on a
 * static file host they cannot be. The page reads the address out of a
 * relay.txt beside it and leaves it on Module.okRelayUrl. None of that
 * address is in this repository.
 *
 * With no such file the page's own origin is the guess, which is right
 * when the page really is served by the relay. When nothing answers
 * there the screen says so rather than looking broken. */
EM_JS(void, session_page_origin, (char *out, int cap), {
    try {
        var url = (typeof Module !== 'undefined' && Module.okRelayUrl)
                ? Module.okRelayUrl
                : ((location.protocol === 'https:' ? 'wss://' : 'ws://')
                   + location.host + '/relay');
        stringToUTF8(url, out, cap);
    } catch (e) {
        if (cap > 0) HEAPU8[out] = 0;
    }
});
#endif

/* What --relay named, if anything. Not stored with the player
 * settings: it is an argument for this run, and the settings file
 * carries integers only. */
static char g_preferred[160];

void NetSession_SetPreferredAddress(const char *address) {
    g_preferred[0] = '\0';
    if (!address || !address[0]) return;
    size_t n = strlen(address);
    if (n >= sizeof g_preferred) n = sizeof g_preferred - 1;
    memcpy(g_preferred, address, n);
    g_preferred[n] = '\0';
}

void NetSession_DefaultAddress(char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (g_preferred[0]) {
        size_t n = strlen(g_preferred);
        if (n >= cap) n = cap - 1;
        memcpy(out, g_preferred, n);
        out[n] = '\0';
        return;
    }
#ifdef __EMSCRIPTEN__
    session_page_origin(out, (int)cap);
#endif
}

/* Where the token is kept. A folder carried between machines
 * (portable.ini, --data-dir) keeps one a machine, so two machines
 * playing from one copy are two players to the server, as two installs
 * would be. */
static const char *token_key(void) {
    static char key[48];
    PathsDataFrom from = Paths_DataFrom();
    if (from != PATHS_DATA_PORTABLE && from != PATHS_DATA_ARG) return "DeviceToken";
    char host[256] = "";
#ifdef _WIN32
    const char *name = getenv("COMPUTERNAME");
    if (name) snprintf(host, sizeof host, "%s", name);
#elif !defined(__EMSCRIPTEN__)
    if (gethostname(host, sizeof host - 1) != 0) host[0] = '\0';
#endif
    if (!host[0]) return "DeviceToken";
    uint64_t h = 1469598103934665603ull;
    for (const char *c = host; *c; c++) { h ^= (uint8_t)*c; h *= 1099511628211ull; }
    snprintf(key, sizeof key, "DeviceToken.%016llx", (unsigned long long)h);
    return key;
}

/* This machine's token, sixteen random bytes made once and kept with the
 * settings as hex, so a player who reloads or restarts is the same
 * player to the server and two players with one name are not. */
static void device_token(uint8_t out[TAK_NET_TOKEN_BYTES]) {
    const char *hex = Settings_GetStr(token_key(), "");
    int ok = hex && strlen(hex) == TAK_NET_TOKEN_BYTES * 2;
    for (int i = 0; ok && i < TAK_NET_TOKEN_BYTES; i++) {
        unsigned v = 0;
        if (sscanf(hex + i * 2, "%2x", &v) != 1) ok = 0;
        out[i] = (uint8_t)v;
    }
    if (ok) return;
    /* Not the simulation's generator: this only has to differ between
     * machines and between runs. */
    uint64_t seed = (uint64_t)SDL_GetPerformanceCounter() ^ ((uint64_t)SDL_GetTicks64() << 32) ^
                    (uint64_t)(uintptr_t)out ^ (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ull;
    char text[TAK_NET_TOKEN_BYTES * 2 + 1];
    for (int i = 0; i < TAK_NET_TOKEN_BYTES; i++) {
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        out[i] = (uint8_t)(seed >> 24);
        snprintf(text + i * 2, 3, "%02x", out[i]);
    }
    Settings_SetStr(token_key(), text);
    Settings_Save();
}

uint64_t NetSession_PlayerId(void) {
    uint8_t token[TAK_NET_TOKEN_BYTES];
    device_token(token);
    return TAK_Player_FromToken(token);
}

#ifdef __EMSCRIPTEN__
/* The page opens the leaderboard the way it opens its other pages,
 * from a link it draws, so the battle's tab is never navigated away. */
EM_JS(void, session_offer_leaderboard, (const char *player), {
    if (typeof Module !== 'undefined' && Module.okOfferLeaderboard)
        Module.okOfferLeaderboard(UTF8ToString(player));
});
#endif

static int g_leaderboard_offers;

void NetSession_OfferLeaderboard(void) {
    char hex[17];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)NetSession_PlayerId());
    g_leaderboard_offers++;
#ifdef __EMSCRIPTEN__
    session_offer_leaderboard(hex);
#else
    (void)hex;
#endif
}

int NetSession_LeaderboardOffers(void) { return g_leaderboard_offers; }

static void fill_hello(TAK_MsgHello *h, const char *player_name) {
    memset(h, 0, sizeof *h);
    h->protocol_version = TAK_NET_PROTOCOL_VERSION;
    h->engine_build_id = TAK_ENGINE_BUILD_ID;
    h->determinism_class = SESSION_DETERMINISM_CLASS;
    h->client_kind = 0;
    /* The device token is what a rejoin is recognised by, and every
     * hello asks for one: a server with no match of ours to hand back
     * just says welcome. */
    size_t n = player_name ? strlen(player_name) : 0;
    device_token(h->device_token);
    h->flags |= TAK_HELLOF_WANTS_REJOIN;
    if (player_name && player_name[0]) {
        size_t cap = sizeof h->name - 1;
        size_t len = n < cap ? n : cap;
        memcpy(h->name, player_name, len);
        h->name[len] = '\0';
    }
    /* What the simulation reads, so the relay can keep apart two
     * players who would play different games (docs/MULTIPLAYER.md). */
    const TAK_DataFingerprint *fp = TAK_DataFingerprint_Get();
    if (fp) {
        h->schema_hash = fp->schema;
        h->content_hash = fp->content;
        for (int g = 0; g < TAK_NET_GROUP_HASHES && g < TAK_DATA_GROUP_COUNT; g++)
            h->group_hash[g] = fp->group[g];
        /* The game folder's models stay at 0. A match never reads them,
         * so they are no reason to keep two players apart. */
    }
    /* The mod set's name beside those hashes, which a room shows on its
     * row and files its results under. The hashes still decide. */
    snprintf(h->mod_name, sizeof h->mod_name, "%s", TAK_ModSet_ActiveModName());
    snprintf(h->mod_version, sizeof h->mod_version, "%s", TAK_ModSet_ActiveVersion());
    uint64_t says = TAK_ModSet_ActiveFingerprint();
    static uint64_t warned;
    if (fp && says && says != fp->content && warned != fp->content) {
        warned = fp->content;
        fprintf(stderr, "Mods: %s says its data fingerprint is %016llx, and this "
                "install makes %016llx, so a file of it differs\n",
                TAK_ModSet_ActiveName(), (unsigned long long)says,
                (unsigned long long)fp->content);
    }
}

int NetSession_Connect(const char *address, const char *player_name) {
    NetSession_Disconnect();
    memset(&g_session, 0, sizeof g_session);

    if (!address || !address[0]) {
        g_session.state = NET_SESSION_FAILED;
        g_session.why = "No server address.";
        return -1;
    }
    if (TAK_NetLink_Open(address) != 0) {
        g_session.state = NET_SESSION_FAILED;
        g_session.why = TAK_NetLink_Why();
        return -1;
    }
    g_session.has_link = 1;

    TAK_MsgHello h;
    fill_hello(&h, player_name);
    TAK_NetClient_Init(&g_session.client, &h);
    g_session.state = NET_SESSION_CONNECTING;
    return 0;
}

void NetSession_BeginWithoutLink(const char *player_name) {
    NetSession_Disconnect();
    memset(&g_session, 0, sizeof g_session);
    TAK_MsgHello h;
    fill_hello(&h, player_name);
    TAK_NetClient_Init(&g_session.client, &h);
    g_session.has_link = 0;
    g_session.state = NET_SESSION_CONNECTING;
}

void NetSession_Disconnect(void) {
    if (g_session.has_link) TAK_NetLink_Close();
    if (g_session.snap) Save_ReadClose(g_session.snap);
    TAK_NetClient_Free(&g_session.client);
    memset(&g_session, 0, sizeof g_session);
    g_session.state = NET_SESSION_OFF;
}

void NetSession_LeaveMatch(void) {
    if (g_session.state == NET_SESSION_OFF) return;
    /* Sent before the link goes, so the relay hears a watcher leave on
     * purpose rather than a connection drop. */
    if (TAK_NetClient_LeaveRoom(&g_session.client) == 0)
        NetSession_Tick(SDL_GetTicks64());
    NetSession_Disconnect();
}

NetSessionState NetSession_State(void) { return g_session.state; }

const char *NetSession_Why(void) {
    return g_session.why ? g_session.why : "";
}

TAK_NetClient *NetSession_Client(void) {
    return g_session.state == NET_SESSION_OFF ? NULL : &g_session.client;
}

void NetSession_Tick(uint64_t now_ms) {
    if (g_session.state == NET_SESSION_OFF ||
        g_session.state == NET_SESSION_FAILED) {
        return;
    }
    session_snapshots(now_ms);
    if (g_session.has_link) {
        TAK_NetClient_Heartbeat(&g_session.client, now_ms);
        TAK_NetLink_Pump(&g_session.client, now_ms);
        /* A socket can stay open on a link that died without a word. */
        if (TAK_NetClient_Silent(&g_session.client, now_ms)) {
            TAK_NetLink_Close();
            TAK_NetClient_OnClose(&g_session.client);
            g_session.state = NET_SESSION_FAILED;
            g_session.why = "The game server went quiet.";
            return;
        }
        if (TAK_NetLink_State() == TAK_LINK_FAILED &&
            g_session.state != NET_SESSION_FAILED) {
            g_session.state = NET_SESSION_FAILED;
            g_session.why = TAK_NetLink_Why();
            return;
        }
    }

    switch (g_session.client.state) {
    case TAK_NC_LOBBY:
    case TAK_NC_ROOM:
    case TAK_NC_LOADING:
    case TAK_NC_PLAYING:
        g_session.state = NET_SESSION_READY;
        break;
    case TAK_NC_REFUSED:
        g_session.state = NET_SESSION_FAILED;
        /* The server's own words, which are the ones a player can act
         * on. The link is fine, so its reason would say nothing. */
        g_session.why = g_session.client.reject.text[0]
                      ? g_session.client.reject.text
                      : "The server would not let you in.";
        break;
    case TAK_NC_GONE:
        g_session.state = NET_SESSION_FAILED;
        if (!g_session.why) g_session.why = "The connection closed.";
        break;
    default:
        break;
    }
}
