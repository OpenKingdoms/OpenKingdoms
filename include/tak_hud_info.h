#ifndef TAK_HUD_INFO_H
#define TAK_HUD_INFO_H

#include <stdint.h>

/* What the bottom strip's selected-unit panel describes: the unit under
 * the pointer, else the feature under it, else the one selected unit, else
 * nothing (legacy:152043-152067). Presentation only, no world read. */
typedef enum HUDInfoKind {
    HUD_INFO_NONE = 0,
    HUD_INFO_UNIT,
    HUD_INFO_FEATURE,
} HUDInfoKind;

typedef struct HUDInfoPick {
    HUDInfoKind kind;
    int         index;   /* unit handle or world->features index, -1 for none */
} HUDInfoPick;

/* hover_unit and hover_feature are -1 when the pointer is over neither. */
HUDInfoPick HUD_PickInfo(int hover_unit, int hover_feature,
                         const int *sel, int sel_count);

/* The crystal ball and its label show the pool averaged over its last 29
 * frames at 30 Hz, as in the original (legacy:8795). */
#define HUD_POOL_AVERAGE_FRAMES 29
typedef struct HUDPoolAverage {
    int32_t sample[HUD_POOL_AVERAGE_FRAMES];
    int     pos;
    int     primed;
    int     player;   /* whose pool the history holds */
} HUDPoolAverage;

/* Takes `frames` samples of `player`'s `pool` and returns the average. The
 * first call, and the first for another player, fills the history with the
 * pool, so a battle or a watcher's Tab opens on that player's own figure. */
int32_t HUD_PoolAverageStep(HUDPoolAverage *a, int player, int32_t pool,
                            int frames);

#endif /* TAK_HUD_INFO_H */
