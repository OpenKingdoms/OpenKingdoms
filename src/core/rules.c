/*
 * rules.c: the enhancement registry and its presets (tak_rules.h,
 * docs/ENHANCEMENTS.md).
 *
 * Every enhancement is one row below and nothing else in the engine lists
 * them. A row is added with the checklist in the doc.
 */

#include "tak_rules.h"

#include "tak_net_protocol.h"

#include <stdio.h>
#include <string.h>

#define ROOM_BIT(id) (1u << (TAK_ROOMOPT_ENH_SHIFT + (unsigned)(id)))

static const TAK_EnhInfo k_rows[] = {
    /* A room option before the registry, so it keeps its room bit, and
     * its rules are read in features.c, units.c, terrain.c and the
     * computer player's sweep and fire steps (D-036). */
    { TAK_ENH_REMASTERED, "battlefield.remastered", "Remastered Battlefield",
      "More scenery breaks, sweeping spells reach it, fire hurts and rubble "
      "blocks until swept",
      "Battlefield", TAK_ENH_SIM, "D-036", "src/game/features.c",
      TAK_IN_PRESET(TAK_PRESET_ENHANCED), TAK_ROOMOPT_REMASTERED },
    { TAK_ENH_FRIENDS_SPARED, "battlefield.friends_spared", "Relaxed Friendly Fire",
      "Instead of AoE attacks being able to hurt your or an ally's units all "
      "the time, they will only hurt allied forces when ground fired. "
      "Projectiles intercepted by allies also deal no damage to them.",
      "Battlefield", TAK_ENH_SIM, "D-024", "src/render/units.c",
      TAK_IN_PRESET(TAK_PRESET_ENHANCED), ROOM_BIT(TAK_ENH_FRIENDS_SPARED) },
    { TAK_ENH_WHOLE_MAP, "map.whole_area", "Whole map",
      "The whole map is playable: units, the camera and the radar reach every "
      "edge, where the original closes a border",
      "Map", TAK_ENH_SIM, "D-062", "include/tak_world.h",
      TAK_IN_PRESET(TAK_PRESET_ENHANCED), ROOM_BIT(TAK_ENH_WHOLE_MAP) },
    { TAK_ENH_TRUE_3D_SIGHT, "sight.true_3d", "True 3D sight",
      "Sight reaches the same way in every direction, and a unit shows when "
      "any part of it is in sight",
      "Sight", TAK_ENH_SIM, "D-061", "src/game/fog.c",
      TAK_IN_PRESET(TAK_PRESET_ENHANCED), ROOM_BIT(TAK_ENH_TRUE_3D_SIGHT) },
};

/* A bit no row takes, standing for one a room or file named that this
 * build lacks, so TAK_Rules_Check refuses it. */
#define UNKNOWN_BIT (1u << 31)

#define ROW_COUNT ((int)(sizeof k_rows / sizeof k_rows[0]))

_Static_assert(TAK_ENH_ID_END <= TAK_ENH_ID_LIMIT, "an id the room's options word cannot carry");
_Static_assert((TAK_ROOMOPT_ENH_MASK >> TAK_ROOMOPT_ENH_SHIFT) == (1u << TAK_ENH_ID_LIMIT) - 1u,
               "the room's enhancement bits are TAK_ENH_ID_LIMIT wide");

static const struct {
    const char *name;
    const char *description;
} k_presets[TAK_PRESET_COUNT + 1] = {
    [TAK_PRESET_CLASSIC]  = { "Classic",  "Everything as the original plays it" },
    [TAK_PRESET_ENHANCED] = { "Enhanced", "Every enhancement on" },
    [TAK_PRESET_CUSTOM]   = { "Custom",   "Enhancements chosen one by one" },
};

/* The host game's choice. */
static uint32_t s_host_mask;
static int      s_host_locked;

static void say(char *why, size_t cap, const char *text) {
    if (why && cap) snprintf(why, cap, "%s", text);
}

static int same_word(const char *a, size_t n, const char *b) {
    if (strlen(b) != n) return 0;
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return 1;
}

int TAK_Rules_Count(void) { return ROW_COUNT; }

const TAK_EnhInfo *TAK_Rules_At(int index) {
    return index >= 0 && index < ROW_COUNT ? &k_rows[index] : NULL;
}

const TAK_EnhInfo *TAK_Rules_Info(TAK_EnhId id) {
    for (int i = 0; i < ROW_COUNT; i++)
        if (k_rows[i].id == id) return &k_rows[i];
    return NULL;
}

const TAK_EnhInfo *TAK_Rules_ByKey(const char *key) {
    if (!key) return NULL;
    for (int i = 0; i < ROW_COUNT; i++)
        if (same_word(key, strlen(key), k_rows[i].key)) return &k_rows[i];
    return NULL;
}

uint32_t TAK_Rules_KnownMask(void) {
    uint32_t m = 0;
    for (int i = 0; i < ROW_COUNT; i++) m |= 1u << (unsigned)k_rows[i].id;
    return m;
}

uint32_t TAK_Rules_ScopeMask(TAK_EnhScope scope) {
    uint32_t m = 0;
    for (int i = 0; i < ROW_COUNT; i++)
        if (k_rows[i].scope == scope) m |= 1u << (unsigned)k_rows[i].id;
    return m;
}

const char *TAK_Rules_PresetName(TAK_PresetId p) {
    if ((unsigned)p > (unsigned)TAK_PRESET_CUSTOM) p = TAK_PRESET_CUSTOM;
    return k_presets[p].name;
}

const char *TAK_Rules_PresetDescription(TAK_PresetId p) {
    if ((unsigned)p > (unsigned)TAK_PRESET_CUSTOM) p = TAK_PRESET_CUSTOM;
    return k_presets[p].description;
}

uint32_t TAK_Rules_PresetMask(TAK_PresetId p) {
    uint32_t m = 0;
    if ((unsigned)p >= (unsigned)TAK_PRESET_COUNT) return 0;
    for (int i = 0; i < ROW_COUNT; i++)
        if (k_rows[i].presets & TAK_IN_PRESET(p)) m |= 1u << (unsigned)k_rows[i].id;
    return m;
}

TAK_PresetId TAK_Rules_PresetOf(uint32_t mask, uint32_t over) {
    for (int p = 0; p < TAK_PRESET_COUNT; p++)
        if ((TAK_Rules_PresetMask((TAK_PresetId)p) & over) == (mask & over))
            return (TAK_PresetId)p;
    return TAK_PRESET_CUSTOM;
}

int TAK_Rules_Parse(const char *spec, uint32_t *mask, char *why, size_t cap) {
    uint32_t m = 0;
    const char *p = spec ? spec : "";
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
        size_t n = (size_t)(p - start);
        if (!n) continue;
        int found = 0;
        for (int k = 0; k < TAK_PRESET_COUNT && !found; k++)
            if (same_word(start, n, k_presets[k].name)) {
                m |= TAK_Rules_PresetMask((TAK_PresetId)k);
                found = 1;
            }
        for (int i = 0; i < ROW_COUNT && !found; i++)
            if (same_word(start, n, k_rows[i].key)) {
                m |= 1u << (unsigned)k_rows[i].id;
                found = 1;
            }
        if (!found) {
            if (why && cap)
                snprintf(why, cap, "\"%.*s\" is no preset or enhancement this build has.",
                         (int)(n > 48 ? 48 : n), start);
            return -1;
        }
    }
    if (mask) *mask = m;
    return 0;
}

void TAK_Rules_Format(uint32_t mask, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    TAK_PresetId p = TAK_Rules_PresetOf(mask, TAK_Rules_KnownMask());
    if (p != TAK_PRESET_CUSTOM) {
        snprintf(out, cap, "%s", TAK_Rules_PresetName(p));
        return;
    }
    size_t used = 0;
    for (int i = 0; i < ROW_COUNT; i++) {
        if (!(mask & (1u << (unsigned)k_rows[i].id))) continue;
        int n = snprintf(out + used, cap - used, "%s%s", used ? "," : "", k_rows[i].key);
        if (n < 0 || (size_t)n >= cap - used) break;
        used += (size_t)n;
    }
}

int TAK_Rules_Check(uint32_t mask, char *why, size_t cap) {
    if (mask & ~TAK_Rules_KnownMask()) {
        say(why, cap, "It plays an enhancement this build does not have.");
        return -1;
    }
    return 0;
}

uint32_t TAK_Rules_ToRoomOptions(uint32_t mask) {
    uint32_t o = 0;
    for (int i = 0; i < ROW_COUNT; i++)
        if (k_rows[i].scope == TAK_ENH_SIM && (mask & (1u << (unsigned)k_rows[i].id)))
            o |= k_rows[i].room_bit;
    return o;
}

uint32_t TAK_Rules_FromRoomOptions(uint32_t options) {
    uint32_t m = 0, taken = 0;
    for (int i = 0; i < ROW_COUNT; i++) {
        taken |= k_rows[i].room_bit;
        if (options & k_rows[i].room_bit) m |= 1u << (unsigned)k_rows[i].id;
    }
    if (options & TAK_ROOMOPT_ENH_MASK & ~taken) m |= UNKNOWN_BIT;
    return m;
}

uint32_t TAK_Rules_RoomBits(void) {
    uint32_t b = TAK_ROOMOPT_ENH_MASK;
    for (int i = 0; i < ROW_COUNT; i++) b |= k_rows[i].room_bit;
    return b;
}

int TAK_Rules_SetHost(const char *spec, int lock, char *why, size_t cap) {
    uint32_t m = 0;
    if (TAK_Rules_Parse(spec, &m, why, cap) != 0) return -1;
    TAK_Rules_SetHostMask(m, lock);
    return 0;
}

void TAK_Rules_SetHostMask(uint32_t mask, int lock) {
    s_host_mask = mask & TAK_Rules_KnownMask();
    s_host_locked = lock != 0;
}

uint32_t TAK_Rules_HostMask(void) { return s_host_mask; }
int TAK_Rules_HostLocked(void) { return s_host_locked; }

uint32_t TAK_Rules_LobbyStart(const char *kept_spec) {
    uint32_t m = s_host_mask;
    if (!s_host_locked && kept_spec && kept_spec[0] &&
        TAK_Rules_Parse(kept_spec, &m, NULL, 0) != 0) m = s_host_mask;
    return m;
}

int TAK_Rules_RoomRefusal(uint32_t room_options, char *why, size_t cap) {
    uint32_t room = TAK_Rules_FromRoomOptions(room_options);
    if (TAK_Rules_Check(room, NULL, 0) != 0) {
        say(why, cap, "That game plays an enhancement this build does not have.");
        return -1;
    }
    uint32_t sim = TAK_Rules_ScopeMask(TAK_ENH_SIM);
    if (!s_host_locked || room == (s_host_mask & sim)) return 0;
    if (why && cap) {
        TAK_PresetId theirs = TAK_Rules_PresetOf(room, sim);
        TAK_PresetId ours = TAK_Rules_PresetOf(s_host_mask, sim);
        if (theirs == TAK_PRESET_CUSTOM || ours == TAK_PRESET_CUSTOM)
            snprintf(why, cap, "That game plays other enhancements than this game allows.");
        else
            snprintf(why, cap, "That game plays the %s rules. This game plays only %s.",
                     TAK_Rules_PresetName(theirs), TAK_Rules_PresetName(ours));
    }
    return -1;
}
