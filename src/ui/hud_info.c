/*
 * hud_info.c -- what the bottom strip's selected-unit panel describes.
 */

#include "tak_hud_info.h"

#include <stddef.h>

HUDInfoPick HUD_PickInfo(int hover_unit, int hover_feature,
                         const int *sel, int sel_count) {
    HUDInfoPick p = { HUD_INFO_NONE, -1 };
    if (hover_unit >= 0) {
        p.kind = HUD_INFO_UNIT;
        p.index = hover_unit;
    } else if (hover_feature >= 0) {
        p.kind = HUD_INFO_FEATURE;
        p.index = hover_feature;
    } else if (sel && sel_count == 1 && sel[0] >= 0) {
        p.kind = HUD_INFO_UNIT;
        p.index = sel[0];
    }
    return p;
}

int32_t HUD_PoolAverageStep(HUDPoolAverage *a, int player, int32_t pool,
                            int frames) {
    if (!a->primed || a->player != player) {
        for (int k = 0; k < HUD_POOL_AVERAGE_FRAMES; k++) a->sample[k] = pool;
        a->pos = 0;
        a->primed = 1;
        a->player = player;
    }
    if (frames > HUD_POOL_AVERAGE_FRAMES) frames = HUD_POOL_AVERAGE_FRAMES;
    for (int k = 0; k < frames; k++) {
        a->sample[a->pos] = pool;
        a->pos = (a->pos + 1) % HUD_POOL_AVERAGE_FRAMES;
    }
    int64_t sum = 0;
    for (int k = 0; k < HUD_POOL_AVERAGE_FRAMES; k++) sum += a->sample[k];
    return (int32_t)(sum / HUD_POOL_AVERAGE_FRAMES);
}
