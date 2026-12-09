#ifndef TAK_NET_SESSION_H
#define TAK_NET_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "tak_net_client.h"

/*
 * The one multiplayer session the game is in, and the thing the
 * screens talk to.
 *
 * Below this, nothing knows what a screen is: the client, the
 * connection pump and the relay core are all transport free and all
 * tested against each other with no network. Above it, no screen knows
 * what a socket is. This owns the link and the client together so
 * neither side has to.
 *
 * There is one of these because a player is in one session at a time,
 * the same reason there is one world.
 */

typedef enum {
    NET_SESSION_OFF = 0,
    NET_SESSION_CONNECTING,   /* the link is coming up, or HELLO is out */
    NET_SESSION_READY,        /* welcomed, in the lobby or in a room    */
    NET_SESSION_FAILED        /* it did not come up, or it went         */
} NetSessionState;

/* Where to connect when the player has not said. In a browser this is
 * the page's own origin, which is how the address stays out of the
 * source: the page already knows where it came from. On the desktop
 * there is no default and this writes an empty string, because a
 * desktop build has nothing to guess from and guessing at a host is
 * how a deployment detail ends up in a repository. */
void NetSession_DefaultAddress(char *out, size_t cap);

/* The float environment this build told the server it is in. */
uint8_t NetSession_DeterminismClass(void);

/* What --relay put on the command line, which wins over the default.
 * A link carrying one is how a player reaches a particular server
 * without typing its address. NULL when none was given. */
void NetSession_SetPreferredAddress(const char *address);

/* Open a session to `address` as `player_name`. Returns 0 when the
 * attempt started, which is not the same as connected. */
int NetSession_Connect(const char *address, const char *player_name);

/* The protocol the next hello names, for a host that follows an older
 * one: the relay then sends only what that version reads. 0 is this
 * build's own, TAK_NET_PROTOCOL_VERSION. */
void NetSession_SetProtocol(uint16_t version);

/* Move bytes and messages. Call it every frame, from whichever screen
 * is up, because a lobby that stops pumping stops hearing. */
void NetSession_Tick(uint64_t now_ms);

void NetSession_Disconnect(void);

/* Leave the room or match on purpose, then disconnect. */
void NetSession_LeaveMatch(void);

NetSessionState NetSession_State(void);

/* Why it failed, in words a player can read. Never NULL. */
const char *NetSession_Why(void);

/* The session client, for a screen to read the room list and the room
 * snapshot from, and to ask for things through. NULL when off. */
TAK_NetClient *NetSession_Client(void);

/* A snapshot that came down whole and reads as a save, taken over by
 * the caller, with the queue tick it was saved at. NULL when none. */
struct TAK_SaveGame;
struct TAK_SaveGame *NetSession_TakeSnapshot(uint32_t *tick);
/* A snapshot is coming down or waiting for its GO. */
int NetSession_SnapshotPending(void);

/* A session with no link under it, for a test. Everything above
 * behaves the same and messages are fed in with
 * TAK_NetClient_OnMessage, which is how the screens are tested with no
 * server in the room. */
void NetSession_BeginWithoutLink(const char *player_name);

/* This device's leaderboard player, from its token (tak_net_player.h). */
uint64_t NetSession_PlayerId(void);

/* A seated player sent the match's verdict to the server: in a browser
 * the page offers a link to their leaderboard page. The count is for a
 * test. */
void NetSession_OfferLeaderboard(void);
int  NetSession_LeaderboardOffers(void);

#endif /* TAK_NET_SESSION_H */
