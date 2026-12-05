#ifndef TAK_RULES_H
#define TAK_RULES_H

#include <stddef.h>
#include <stdint.h>

#include "tak_battle_config.h"

/*
 * Enhancements: the places a game may play differently from the original,
 * each by name. docs/ENHANCEMENTS.md says when one may be added and how.
 *
 * The engine plays the original's rules, quirks included, until an
 * enhancement is turned on. A mask holds bit `id` for each one that is
 * on, and the one registry in rules.c names them all. Sim scope ones
 * travel with the battle (the room's options, START_GAME, the save, the
 * replay, the state hash). Local scope ones are the player's own and never
 * leave the machine.
 */

/* The bit an enhancement takes in every mask, file and room. An id is
 * never reused, not even after its enhancement is retired. */
typedef enum TAK_EnhId {
    TAK_ENH_TRUE_3D_SIGHT = 0,
    /* One past the last id ever given. A new enhancement takes this and
     * moves it on. */
    TAK_ENH_ID_END = 1
} TAK_EnhId;

/* A room carries the sim bits in the high half of its options word, so
 * ids stop here until the wire gives them a field of their own. */
#define TAK_ENH_ID_LIMIT 16

typedef enum TAK_EnhScope {
    TAK_ENH_SIM = 0,     /* what a lockstep peer computes, so a match shares it */
    TAK_ENH_LOCAL = 1    /* view, sound or interface on one machine */
} TAK_EnhScope;

/* Presets are rows of data: an enhancement lists the presets it is in.
 * Custom is the name of any mask no preset gives. */
typedef enum TAK_PresetId {
    TAK_PRESET_CLASSIC = 0,    /* everything off, the original's rules */
    TAK_PRESET_ENHANCED,       /* everything on */
    TAK_PRESET_COUNT,
    TAK_PRESET_CUSTOM = TAK_PRESET_COUNT
} TAK_PresetId;

#define TAK_IN_PRESET(p) (1u << (unsigned)(p))

typedef struct TAK_EnhInfo {
    TAK_EnhId    id;
    const char  *key;          /* config and embed name, "sight.true_3d" */
    const char  *name;         /* the menu's */
    const char  *description;  /* one line a player reads */
    const char  *group;        /* the menu heading it sits under */
    TAK_EnhScope scope;
    const char  *deviation;    /* its docs/MANUAL_DEVIATIONS.md entry */
    uint32_t     presets;      /* TAK_IN_PRESET of each preset it is in */
} TAK_EnhInfo;

/* The one question the engine asks. NULL is the original's rules. Sim
 * code passes &world->cfg. */
static inline int TAK_Rules_On(const BattleConfig *rules, TAK_EnhId id) {
    return rules && (unsigned)id < TAK_ENH_ID_LIMIT &&
           ((rules->enhancements >> (unsigned)id) & 1u) != 0;
}

/* The registry, in menu order. */
int                TAK_Rules_Count(void);
const TAK_EnhInfo *TAK_Rules_At(int index);
const TAK_EnhInfo *TAK_Rules_Info(TAK_EnhId id);
const TAK_EnhInfo *TAK_Rules_ByKey(const char *key);   /* case insensitive */

/* Every registered bit, or those of one scope. */
uint32_t TAK_Rules_KnownMask(void);
uint32_t TAK_Rules_ScopeMask(TAK_EnhScope scope);
static inline uint32_t TAK_Rules_SimMask(uint32_t mask) {
    return mask & TAK_Rules_ScopeMask(TAK_ENH_SIM);
}

const char  *TAK_Rules_PresetName(TAK_PresetId p);   /* Custom for any other */
const char  *TAK_Rules_PresetDescription(TAK_PresetId p);
uint32_t     TAK_Rules_PresetMask(TAK_PresetId p);
/* The preset whose bits within `over` are the mask's, else Custom. A
 * room's rules are named over the sim bits alone. */
TAK_PresetId TAK_Rules_PresetOf(uint32_t mask, uint32_t over);

/* A spec: a preset's name, or keys separated by commas or spaces, either
 * case. "Enhanced" is every enhancement this build has. 0, or -1 with
 * the word it could not read in `why`. NULL or empty is Classic. */
int TAK_Rules_Parse(const char *spec, uint32_t *mask, char *why, size_t cap);

/* 0 when every bit is registered, else -1 and a reason a player reads. */
int TAK_Rules_Check(uint32_t mask, char *why, size_t cap);

/* The sim bits as they ride in a room's options word, and back. */
uint32_t TAK_Rules_ToRoomOptions(uint32_t mask);
uint32_t TAK_Rules_FromRoomOptions(uint32_t options);

/* The host game's choice. A desktop Kingdoms never calls it, so it plays
 * Classic with the lobby open. With lock 0 the spec is only what a fresh
 * lobby starts on. With lock 1 every battle and hosted room plays it, the
 * lobby shows it read only and rooms on other rules are refused. 0, or -1
 * with the reason, leaving the last choice in place. */
int      TAK_Rules_SetHost(const char *spec, int lock, char *why, size_t cap);
uint32_t TAK_Rules_HostMask(void);
int      TAK_Rules_HostLocked(void);
/* What a lobby starts on: the host's mask when locked, else `saved` with
 * its unknown bits dropped. */
uint32_t TAK_Rules_LobbyStart(uint32_t saved);

/* 0 when this machine may play a room on these options, else -1 and why:
 * a bit this build lacks, or a locked host on other rules. */
int TAK_Rules_RoomRefusal(uint32_t room_options, char *why, size_t cap);

/* The player's own local scope choices, which no battle carries. */
uint32_t TAK_Rules_LocalMask(void);
void     TAK_Rules_SetLocalMask(uint32_t mask);
/* A world's mask: the battle's sim bits and this machine's local ones. */
uint32_t TAK_Rules_ForWorld(uint32_t battle_mask);

#endif /* TAK_RULES_H */
