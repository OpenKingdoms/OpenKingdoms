#ifndef TAK_NET_MATCH_H
#define TAK_NET_MATCH_H

#include <stdint.h>

#include "tak_commands.h"
#include "tak_net_client.h"

/*
 * The simulation running on the server's turns instead of its own
 * clock.
 *
 * Three things change in a match and nothing else does.
 *
 * A local order goes to the server rather than into the local queue.
 * Every order already funnels through one function in command_emit, so
 * that is one branch and not a sweep.
 *
 * A turn that arrives is unpacked into the queue with the tick the
 * turn owns. The queue was built for this: TAK_CmdQueue_SubmitAt takes
 * a command that already carries its tick, and TAK_CommandBuffer_Stamp
 * writes the seat and tick onto a whole bundle.
 *
 * And the simulation never runs past the turns it holds, which is the
 * whole of lockstep in one sentence. A single player game holds every
 * turn the instant it wants one, so the same code runs both.
 */

/* A match has started. `turn_ticks` is how many simulation ticks one
 * turn covers, which the server names in START_GAME. */
void TAK_Match_Begin(TAK_NetClient *client, uint8_t seat, uint8_t turn_ticks);
/* The same from `first_turn`, for a world loaded from a snapshot taken
 * at that turn's tick: the queue keeps the tick and drops its orders,
 * which the turns from here carry again. */
/* The relay asked for this world. The game answers with a save of it
 * taken between two ticks on a hashed one, or NULL when it cannot, and
 * the bytes become the session's. */
int  TAK_Match_SnapshotAsked(void);
void TAK_Match_SnapshotGive(uint8_t *bytes, uint32_t len, uint32_t tick);

void TAK_Match_BeginAt(TAK_NetClient *client, uint8_t seat, uint8_t turn_ticks,
                       uint32_t first_turn);

void TAK_Match_End(void);

/* 1 while a match is running, which is what tells command_emit to send
 * rather than queue. */
int  TAK_Match_IsLive(void);

/* Our seat, or TAK_NET_SEAT_NONE outside a match. */
uint8_t TAK_Match_Seat(void);

/* Send one local command to the server. It is not queued locally: it
 * comes back in a turn like everyone else's, which is what keeps eight
 * machines applying the same tick in the same order. It waits to be
 * sent while earlier ones fill the relay's share of a turn. Returns 0,
 * or -1 when even the wait has no room. */
int  TAK_Match_SubmitLocal(const TAK_GameCommand *cmd);
/* Local commands not sent yet. */
int  TAK_Match_Unsent(void);

/* Take the turns the client is holding and put their commands in the
 * queue, as far as 128 turns ahead of the simulation. The relay's own
 * entries become TAK_CMD_SEAT_CONTROL on their turn's tick. Call it
 * before the tick loop, and again while catching up. Returns how many
 * turns were taken. */
int  TAK_Match_Pump(void);

/* May the simulation run the tick it is about to run? Outside a match
 * this is always 1. */
int  TAK_Match_CanAdvance(void);

/* The simulation has finished a tick. Acknowledges the turn it
 * completes, and carries the state hash on the ticks the protocol asks
 * for one. */
void TAK_Match_TickDone(uint32_t tick, uint32_t state_hash);

/* Whether TAK_Match_TickDone will send the hash for this tick, so the
 * caller works it out only then. Never outside a match. */
int  TAK_Match_WantsHash(uint32_t tick);

/* The line a battle shows while its turns wait on someone. Stalled:
 * "Waiting for Zach", with the seconds the server still gives a player
 * it has lost. Slowed, while the server's governor holds the turns back
 * for players who lag: "Slowing down to wait for Zach", the original's
 * words (docs/MULTIPLAYER.md). Stopped, when no more turns will come:
 * the server halted the match on a desync, or the connection is gone.
 * Flowing, 0, and nothing written. */
enum { TAK_MATCH_FLOWING = 0, TAK_MATCH_STALLED = 1, TAK_MATCH_SLOWED = 2,
       TAK_MATCH_STOPPED = 3 };
int  TAK_Match_Waiting(char *out, size_t cap);

/* 1 when the server halted the match because two worlds disagreed on
 * a state hash and it could not tell which was right. */
int  TAK_Match_Desynced(void);

/* 1 while this machine watches a match: it holds no seat, gives no
 * order and only looks. */
int  TAK_Match_IsWatching(void);

/* The local seat lost its army and the battle runs on. It keeps its
 * seat, so its world is still checked against the others and its
 * verdict still counts, but it gives no further order. */
void TAK_Match_SetBeaten(void);

/* A line for whoever began or stopped watching since the last call,
 * "Zach is watching." or "Zach stopped watching.", one per call, from
 * the names the room state carries. `self` is this machine's own name,
 * which a watcher is not told about. 1 with a line, else 0. */
int  TAK_Match_WatcherNotice(const char *self, char *out, size_t cap);

/* How far the held turns let the simulation run, for a test and for
 * the overlay that says who is being waited for. */
uint32_t TAK_Match_TickLimit(void);

/* Ticks the server has handed over that the simulation has not run,
 * taken into the queue or still held. What says a battle is catching
 * up. */
uint32_t TAK_Match_TicksBehind(void);

/* The verdict fired: send every seat's tallies to the server for the
 * leaderboard, stamped with the match id and the stats version. Once a
 * match, and never outside one: a second call or a skirmish gets -1. */
int  TAK_Match_ReportResult(TAK_MsgMatchResult *m);

/* 1 once this match's result has gone out. */
int  TAK_Match_Reported(void);

/* Battle chat rides the match's link beside the turns, never in them,
 * so no line reaches the simulation. SendChat takes the TAK_MSG_CHAT
 * frame the chat console encodes, in the console's sender shape: 0 when
 * it went or there is no match to hear it, -1 when the link had no room.
 * TakeChat gives the next line from someone else, 1 with *out filled,
 * and drops the copy of our own line the relay hands back. */
int  TAK_Match_SendChat(const void *frame, size_t len, void *user);
int  TAK_Match_TakeChat(TAK_MsgChat *out);

#endif /* TAK_NET_MATCH_H */
