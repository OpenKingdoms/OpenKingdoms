#ifndef TAK_SAVEGAME_H
#define TAK_SAVEGAME_H

#include <stddef.h>
#include <stdint.h>

#include "tak_battle_config.h"
#include "tak_savefile.h"
#include "tak_sha256.h"

/* The game state inside the .oksave container.
 *
 * The container carries bytes and knows nothing about a battle. This
 * module is the other half: it turns the live simulation into section
 * payloads and reads them back. Every field goes out at an explicit
 * width through tak_bytes.h, so a save written by the 32 bit Windows
 * build or the wasm32 browser build opens on a 64 bit macOS or Linux
 * build. No struct is ever handed to a write call.
 *
 * This half covers the light state: which battle was set up, which map
 * it was played on, the world scalars, the generator and the camera.
 * Units, scripts, projectiles and fog land in their own sections on top
 * of it. Nothing here touches a platform or a window. */

/* The simulation field layout. Any record change bumps it. */
#define TAK_SAVE_SCHEMA_VERSION 7u

#define TAK_SECT_DEFS TAK_SAVE_ID('D', 'E', 'F', 'S')
#define TAK_SECT_CFGB TAK_SAVE_ID('C', 'F', 'G', 'B')
#define TAK_SECT_WRLD TAK_SAVE_ID('W', 'R', 'L', 'D')
#define TAK_SECT_CAMR TAK_SAVE_ID('C', 'A', 'M', 'R')

/* The battle as a picture, for the load dialog's RadarView panel. The
 * original keeps a radar image in the save's Summary and paints it
 * there (legacy:164966-164975). It is local view state like the
 * camera, so it is optional: a reader that does not know it steps over
 * it, and a save written before this existed simply has none. */
#define TAK_SECT_THMB TAK_SAVE_ID('T', 'H', 'M', 'B')
/* The panel loadgame.gui authors is 127 by 127. */
#define TAK_THMB_W 128u
#define TAK_THMB_H 128u
/* u16 width, u16 height, u8 bytes per pixel, u8 pad. The size travels
 * in the payload so changing it later needs no version bump. */
#define TAK_THMB_HEADER_BYTES 6u
/* The battle itself. Every one of these is required: each carries
 * simulation state the hash covers, so a reader that skipped one
 * would bring a battle up that is not the one that was saved. */
#define TAK_SECT_UNIT TAK_SAVE_ID('U', 'N', 'I', 'T')
#define TAK_SECT_UPTH TAK_SAVE_ID('U', 'P', 'T', 'H')
#define TAK_SECT_UCOB TAK_SAVE_ID('U', 'C', 'O', 'B')
#define TAK_SECT_PROJ TAK_SAVE_ID('P', 'R', 'O', 'J')
#define TAK_SECT_FEAT TAK_SAVE_ID('F', 'E', 'A', 'T')
#define TAK_SECT_FOGV TAK_SAVE_ID('F', 'O', 'G', 'V')
#define TAK_SECT_ECON TAK_SAVE_ID('E', 'C', 'O', 'N')
#define TAK_SECT_AIST TAK_SAVE_ID('A', 'I', 'S', 'T')
#define TAK_SECT_OCCU TAK_SAVE_ID('O', 'C', 'C', 'U')
#define TAK_SECT_CMDQ TAK_SAVE_ID('C', 'M', 'D', 'Q')
/* A campaign mission's script and order lists. Only a mission has it. */
#define TAK_SECT_MSCR TAK_SAVE_ID('M', 'S', 'C', 'R')
/* A scripted map's rules, timers and tallies. Only such a map has it. */
#define TAK_SECT_SCEN TAK_SAVE_ID('S', 'C', 'E', 'N')
/* What an end screen reads beyond the tallies (tak_battle_record.h).
 * Nothing in the simulation reads it, so it is optional and an older
 * reader skips it. */
#define TAK_SECT_BREC TAK_SAVE_ID('B', 'R', 'E', 'C')

/* Section widths, hand summed and asserted at compile time, so a field
 * added without bumping the version breaks the build rather than
 * corrupting saves. */
#define TAK_DEFS_RECORD_BYTES  12u
#define TAK_CFGB_BYTES        548u
/* What this build writes: the record, then each seat's claimed start, a
 * flags byte and the sim enhancements. A section without the starts is
 * from before claims, one without the enhancements plays Classic. */
#define TAK_CFGB_WRITE_BYTES  (TAK_CFGB_BYTES + 13u)
#define TAK_WRLD_BYTES        829u
/* What this build writes: the record, then the engine tick, the console's
 * changes and a kill count for each of 18 conditions, which a reader that
 * stops at TAK_WRLD_BYTES never sees. */
#define TAK_WRLD_WRITE_BYTES  (TAK_WRLD_BYTES + 4u + 2u + 11u * (TAK_MAX_PLAYERS + 1) + 39u + 72u)
#define TAK_CAMR_BYTES          8u
#define TAK_UNIT_RECORD_BYTES 1477u
#define TAK_PROJ_RECORD_BYTES 281u
#define TAK_FEAT_RECORD_BYTES  56u
#define TAK_ECON_BYTES        324u
#define TAK_FOGV_HEADER_BYTES  16u
#define TAK_OCCU_HEADER_BYTES   8u
#define TAK_OCCU_CELL_BYTES     4u
#define TAK_CMDQ_HEADER_BYTES  16u
#define TAK_CMDQ_ENTRY_BYTES   28u
/* One COB piece and the fixed half of one COB thread. A thread's
 * whole stack follows, since a COB local can sit above the stack
 * pointer. */
#define TAK_COB_PIECE_BYTES   100u
#define TAK_COB_THREAD_BYTES   24u

/* A DEFS entry names a unit definition or a feature definition. */
#define TAK_DEF_KIND_UNIT     0
#define TAK_DEF_KIND_FEATURE  1

/* What a save says before a world exists. The loader reads this to
 * know which battle to bring up and on which map. */
typedef struct TAK_SaveInfo {
    BattleConfig cfg;
    char     map_name[96];
    char     map_kingdom[32];
    uint32_t schema_version;
    uint32_t sim_tick;
    uint32_t sim_state_hash;
    uint64_t saved_at_utc;
    uint8_t  save_kind;
    char     engine_build[TAK_SAVE_BUILD_MAX];
    uint8_t  map_fingerprint[TAK_SHA256_BYTES];
    /* The camera section is optional, so a save may carry none. */
    int32_t  cam_x;
    int32_t  cam_y;
    int      has_camera;
} TAK_SaveInfo;

/* Write the live world to `path`. No platform and no window: the
 * simulation is all the writer reads. A world that has not finished
 * loading is refused, because a battle part way through the loading
 * screen has a map name and little else and the file would not load
 * back. Returns 0, or -1 with a reason in `err`. */
int Save_Write(const char *path, char *err, size_t err_cap);

/* The same battle as bytes, for a match snapshot: no camera and no
 * picture, since both belong to whoever looks. The caller frees with
 * tak_free. NULL with a reason in `err`. */
uint8_t *Save_WriteMemory(size_t *out_len, char *err, size_t err_cap);

typedef struct TAK_SaveGame TAK_SaveGame;

/* Save_Read over bytes in memory, which are copied. */
TAK_SaveGame *Save_ReadMemory(const void *bytes, size_t len, char *err, size_t err_cap);

/* Open a save and decode the light state. The world does not have to
 * exist yet. A save whose map is missing, or whose terrain has changed
 * since it was written, is refused by the map's name. Returns NULL
 * with a reason in `err` on any refusal. */
TAK_SaveGame *Save_Read(const char *path, char *err, size_t err_cap);

/* The picture of the battle this save carries, three bytes per pixel,
 * row major, with its own size through `w` and `h`. NULL when the save
 * has none, which every save written before the section existed does.
 * The bytes belong to the save and die with Save_ReadClose. */
const uint8_t *Save_Thumbnail(TAK_SaveGame *sg, int *w, int *h);

/* The picture to put in the next save, three bytes per pixel, or NULL
 * for none. The container knows about bytes and nothing about maps,
 * and the thing that can draw one lives in the UI lane, so whoever
 * presses Save hands it over rather than the writer reaching for it.
 * Copied here, and cleared by the next Save_Write whether or not that
 * save used it. */
void Save_SetThumbnail(const uint8_t *rgb, int w, int h);

const TAK_SaveInfo *Save_Info(const TAK_SaveGame *sg);

/* Put the battle back into a live world: the world scalars, the
 * generator, the camera, every unit with its orders and its script
 * threads, the shots in flight, the features, every player's fog, the
 * occupancy layer, the economy and the AI.
 *
 * ON FAILURE THE CALLER MUST CALL World_End. This never ends the
 * world itself, on any path: it touches no platform, so it cannot
 * release the map's GPU textures. A refusal past the definition check
 * puts the world's loaded flag down, so a caller that shows the
 * message and forgets the teardown gets an inert screen rather than
 * half a battle to walk around in. Showing the refusal and leaving
 * the half restored world standing is the one outcome a player must
 * never be given.
 *
 * The world has to exist and has to have been through the loading
 * screen already, because this fills in units, fog and occupancy that
 * only have somewhere to go once the map is up. The sequence is
 *
 *   sg = Save_Read(path, err, cap);
 *   info = Save_Info(sg);
 *   World_BeginLoad(plat, &info->cfg, info->map_name, info->map_kingdom);
 *   World_SetRestoring(1);
 *   ... run the loading screen to the end ...
 *   Save_Apply(sg, err, cap);
 *   Save_ReadClose(sg);
 *
 * Every definition the save names is checked by name and by content
 * before anything is written, so a data set that changed under the
 * save is refused by the name of the definition that moved and the
 * world is left exactly as the loading screen made it.
 *
 * Returns 0, or -1 with a reason in `err`. */
int Save_Apply(TAK_SaveGame *sg, char *err, size_t err_cap);

void Save_ReadClose(TAK_SaveGame *sg);

/* A save's battle record as the reader takes it, for tests of an older
 * file's layout. */
void Save_DebugReadConfig(const void *cfgb, size_t len, BattleConfig *out);

#endif /* TAK_SAVEGAME_H */
