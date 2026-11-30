/*
 * command_emit.c: what the local player did, as a command.
 *
 * The screens do not order units. They say what was clicked, this
 * turns it into a command naming units by stable id, and the queue
 * runs it on its tick. Single player uses the same road at zero
 * delay, so every session exercises the multiplayer path.
 */

#include "tak_command_emit.h"

#include "tak_command_queue.h"
#include "tak_net_match.h"
#include "tak_unit.h"

#include <string.h>

/* One command is a kilobyte of unit ids, which is no size for a
 * stack frame on the input path. */
static TAK_GameCommand g_emit;

static void emit_begin(uint8_t type, int32_t world_x, int32_t world_y,
                       int target_handle,
                       uint16_t build_type_id, uint16_t arg) {
    memset(&g_emit, 0, sizeof(g_emit));
    g_emit.type = type;
    g_emit.target_x = world_x;
    g_emit.target_y = world_y;
    g_emit.target_unit_id = target_handle >= 0
                          ? Units_GetStableId(target_handle) : 0u;
    g_emit.build_type_id = build_type_id;
    g_emit.arg = arg;
}

/* Set while a replay plays: the recorded orders are the only ones. */
static int g_emit_locked;

void TAK_Cmd_SetLocked(int locked) { g_emit_locked = locked ? 1 : 0; }
int  TAK_Cmd_Locked(void) { return g_emit_locked; }

/* The one place a local order leaves. In a match it goes to the server
 * and comes back in a turn like everyone else's, which is what keeps
 * eight machines applying the same tick in the same order. A single
 * player game runs the same queue at zero delay, so this is the only
 * branch either path needs. */
static int emit_send(void) {
    if (g_emit_locked) return -1;
    if (TAK_Match_IsLive()) return TAK_Match_SubmitLocal(&g_emit);
    return TAK_CmdQueue_Submit((uint8_t)Units_LocalPlayer(), &g_emit);
}

int TAK_Cmd_EmitSelection(uint8_t type,
                          int32_t world_x, int32_t world_y,
                          int target_handle,
                          uint16_t build_type_id, uint16_t arg) {
    return TAK_Cmd_EmitSelectionWhere(type, world_x, world_y, target_handle,
                                      build_type_id, arg, NULL);
}

int TAK_Cmd_EmitSelectionWhere(uint8_t type,
                               int32_t world_x, int32_t world_y,
                               int target_handle,
                               uint16_t build_type_id, uint16_t arg,
                               TAK_Cmd_KeepFn keep) {
    emit_begin(type, world_x, world_y, target_handle, build_type_id, arg);
    int count = 0;
    const int *sel = Units_GetSelection(&count);
    int local = Units_LocalPlayer();
    for (int i = 0; i < count; i++) {
        if (g_emit.unit_count >= TAK_COMMAND_MAX_UNITS) break;
        if (g_units_get_player(sel[i]) != local) continue;
        if (keep && !keep(sel[i], target_handle)) continue;
        uint32_t id = Units_GetStableId(sel[i]);
        if (!id) continue;
        g_emit.unit_ids[g_emit.unit_count++] = id;
    }
    if (g_emit.unit_count == 0) return -1;
    return emit_send();
}

int TAK_Cmd_EmitUnit(uint8_t type, int handle,
                     int32_t world_x, int32_t world_y,
                     int target_handle,
                     uint16_t build_type_id, uint16_t arg) {
    uint32_t id = handle >= 0 ? Units_GetStableId(handle) : 0u;
    if (!id) return -1;
    emit_begin(type, world_x, world_y, target_handle, build_type_id, arg);
    g_emit.unit_ids[0] = id;
    g_emit.unit_count = 1;
    return emit_send();
}

int TAK_Cmd_EmitLoadInRect(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                           int queued) {
    static int riders[TAK_COMMAND_MAX_UNITS];
    int carrier = Units_SelectedTransport();
    if (carrier < 0) return -1;
    /* Which units the box holds is a question about where they are
     * drawn, so this machine answers it and the command names them. */
    int n = Units_LoadCandidatesInRect(x0, y0, x1, y1, carrier, riders,
                                       TAK_COMMAND_MAX_UNITS - 1);
    if (n <= 0) return 0;
    emit_begin(TAK_CMD_LOAD_UNITS, 0, 0, -1, 0, queued ? 1u : 0u);
    g_emit.unit_ids[g_emit.unit_count++] = Units_GetStableId(carrier);
    for (int i = 0; i < n; i++) {
        g_emit.unit_ids[g_emit.unit_count++] = Units_GetStableId(riders[i]);
    }
    return emit_send() == 0 ? n : 0;
}

/* The sender's number for each move, carried on every command of it. */
static uint32_t g_formation_serial;

int TAK_Cmd_EmitFormation(const int *handles, const int32_t *xy, int n,
                          uint16_t flags, uint16_t heading) {
    if (!handles || !xy || n <= 0) return -1;
    flags &= (uint16_t)(TAK_FORMATION_QUEUE | TAK_FORMATION_GROUP_PACE |
                        TAK_FORMATION_FACE);
    g_formation_serial = (g_formation_serial + 1u) & 0xFFFFFFu;
    if (!g_formation_serial) g_formation_serial = 1;
    int local = Units_LocalPlayer();
    int sent = 0, failed = 0, i = 0;
    /* More units than a command holds go as several, one move still. */
    while (i < n) {
        emit_begin(TAK_CMD_MOVE_FORMATION, 0, 0, -1,
                   (flags & TAK_FORMATION_FACE) ? heading : 0, flags);
        g_emit.target_unit_id = g_formation_serial;
        for (; i < n && g_emit.unit_count < TAK_FORMATION_CHUNK; i++) {
            if (g_units_get_player(handles[i]) != local) continue;
            uint32_t id = Units_GetStableId(handles[i]);
            if (!id) continue;
            int k = g_emit.unit_count;
            /* The first unit's point is the one the rest are measured from. */
            if (k == 0) {
                g_emit.target_x = xy[2 * i];
                g_emit.target_y = xy[2 * i + 1];
            }
            int64_t dx = (int64_t)xy[2 * i] - g_emit.target_x;
            int64_t dy = (int64_t)xy[2 * i + 1] - g_emit.target_y;
            if (dx < -32768 || dx > 32767 || dy < -32768 || dy > 32767) continue;
            g_emit.unit_ids[k] = id;
            g_emit.unit_dx[k] = (int16_t)dx;
            g_emit.unit_dy[k] = (int16_t)dy;
            g_emit.unit_count++;
        }
        if (g_emit.unit_count == 0) continue;
        if (emit_send() == 0) sent++;
        else failed++;
    }
    /* All of it or say so: a move half sent is a failed one. */
    return sent > 0 && failed == 0 ? 0 : -1;
}

int TAK_Cmd_EmitSeat(uint8_t type,
                     int32_t target_x, uint16_t build_type_id, uint16_t arg) {
    emit_begin(type, target_x, 0, -1, build_type_id, arg);
    return emit_send();
}

int TAK_Cmd_EmitSeatAt(uint8_t type, int32_t world_x, int32_t world_y,
                       uint32_t named_seat, uint16_t build_type_id, uint16_t arg) {
    emit_begin(type, world_x, world_y, -1, build_type_id, arg);
    g_emit.target_unit_id = named_seat;
    return emit_send();
}
