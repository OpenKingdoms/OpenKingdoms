#ifndef TAK_UNIT_H
#define TAK_UNIT_H

#include "tak_types.h"
#include "tak_platform.h"
#include "tak_cob.h"      /* for CobScript */
#include "tak_cob_vm.h"   /* for CobEngine, CobPiece */
#include "tak_tex_atlas.h" /* for TexShadeMap */

/* Forward-declared; Units_Render uses it in its signature but the
 * header doesn't dereference it. Files that actually consume a
 * GameWorld include tak_world.h. */
struct GameWorld;

/* ── UnitMesh: GPU-friendly flattened 3DO ────────────────────────────
 *
 * Phase C M4-M5 lives here. Obj3DFile is a *tree* — convenient for
 * inspection, terrible to render (recursion + per-node vertex arrays
 * + per-prim variable-length index lists). Mesh_Bake walks an Obj3DFile
 * once and produces this flat layout:
 *
 *   positions[3*v]    model-space float vertex coords (TA units)
 *   uvs[2*v]          atlas-space UV pairs in [0..1]
 *   colors[v]         per-vertex RGBA8888 (white if textured, palette
 *                     lookup if FLAT_COLOR)
 *   indices[3*t]      triangle list, fan-triangulated from 3DO prims
 *   batches[]         draw groups by atlas — every triangle in
 *                     [first_index, first_index+index_count) samples
 *                     from the same atlas_tex. NULL atlas_tex means
 *                     "no texture, modulate per-vertex color directly"
 *                     (the FLAT_COLOR fallback for primitives whose
 *                     texture name doesn't resolve via TexAtlas).
 *
 * Per-node parent offsets are *baked into* positions during the walk,
 * so each vertex is already in the unit's model frame (origin = feet)
 * — render-time math just rotates/scales/projects, no tree traversal.
 *
 * One UnitMesh per UnitDef. Lazy-baked on first spawn; M6 moves the
 * bake call into LS_LOAD_UNITS for all defs. */

/* Forward — full struct lives in tak_gpu.h (opaque outside that file). */
typedef struct GPU_Texture GPU_Texture;

typedef struct UnitMeshBatch {
    GPU_Texture *atlas_tex;     /* NULL = flat-color fallback batch */
    int          first_index;   /* offset into UnitMesh.indices */
    int          index_count;   /* triangle-count * 3 */
    TexShadeMap  shade;         /* how its atlas draws each light level */
} UnitMeshBatch;

/* One 3DO primitive, lit flat as a whole each frame: its vertices are
 * `vert_count` running from `first_vert`. */
typedef struct UnitMeshFace {
    float    normal[3];         /* outward unit normal, node-local */
    uint16_t first_vert;
    uint16_t vert_count;
    uint16_t node;
    uint8_t  batch;
    uint8_t  flat_idx;          /* palette index of an untextured face */
    uint16_t anim;              /* TexAtlas_AnimOf its texture, 0 when still */
} UnitMeshFace;

#define UNIT_MESH_MAX_BATCHES 32
#define UNIT_MESH_MAX_NODES   128   /* shipped TAK monarchs have ≤50 */

/* Per-3DO-node info preserved at bake time so the submit path can
 * apply per-piece runtime transforms (Phase D animation).
 *
 * The node tree is depth-first in `nodes[]`: parents always precede
 * children. node[0] is the root and has parent=-1. */
typedef struct UnitMeshNode {
    char    name[32];
    int16_t parent;             /* index in nodes[]; -1 for root */
    uint8_t emit_count;         /* of the piece's first two vertices, below */
    uint8_t _pad;
    float   offset[3];          /* static offset from parent (TA units) */
    float   half_xz[2];         /* the piece's own vertices' half extents, x and z */
    /* The piece's first two 3DO vertices, node-local: a wake or thrust
     * runs from one toward the other. */
    float   emit[2][3];
} UnitMeshNode;

/* One piece's transform from its node's local space to the model's
 * frame, composed down the parent chain from the piece state a COB
 * script left: a row major 3x3 rotation and a translation. */
typedef struct UnitNodeXform {
    float rot[9];
    float trans[3];
    uint8_t hidden;       /* COB HIDE: draws nothing */
    uint8_t shadow_off;   /* COB DONT-SHADOW */
    uint8_t _pad[2];
} UnitNodeXform;

typedef struct UnitMesh {
    /* Vertex data is in NODE-LOCAL space (Phase D M3 change). To get
     * a vertex's unit-space position, transform by the owning node's
     * cumulative world transform (parent chain × per-piece COB rot/pos).
     * For all-identity piece state, the cumulative transform is pure
     * translation by the parent chain offsets, recovering Phase C's
     * flat-fold positions. */
    float          *positions;   /* 3 * vert_count, node-local (TA units) */
    float          *uvs;         /* 2 * vert_count, atlas-space [0..1] */
    uint32_t       *colors;      /* 1 * vert_count, RGBA8, unlit */
    uint16_t       *indices;     /* 3 * tri_count, into positions */
    uint16_t       *vert_node_idx; /* vert_count entries; index into nodes[] */
    /* Authored draw order per triangle in the 3DO walk (legacy:197793-197807).
     * The original keys each pixel by height within a unit (legacy:265317),
     * so this order decides only ties. */
    uint32_t       *tri_seq;     /* tri_count entries */
    /* An artist's model brings these. A baked 3DO leaves them NULL and
     * the 3D view makes a flat normal per triangle instead. */
    float          *normals;     /* 3 * vert_count, node-local, or NULL */
    float          *tangents;    /* 4 * vert_count, xyz and a sign, or NULL */
    int             vert_count;
    int             tri_count;
    /* A baked 3DO's faces for the light, NULL for an artist's model.
     * `flat_ramp`: the side palette through every level, or NULL. */
    UnitMeshFace   *faces;
    int             face_count;
    const uint32_t *flat_ramp;

    UnitMeshBatch   batches[UNIT_MESH_MAX_BATCHES];
    int             batch_count;

    /* Per-node tree info — used by the renderer to compose per-piece
     * world transforms each frame. */
    UnitMeshNode    nodes[UNIT_MESH_MAX_NODES];
    int             node_count;

    /* Model-space AABB. Used for frustum culling. */
    float           aabb_min[3];
    float           aabb_max[3];
} UnitMesh;

/* ── Unit type registry (UnitDef) ───────────────────────────────────
 *
 * One UnitDef per entry in the units/ FBI tree. Loaded once per map at
 * LS_LOAD_UNITS time from every FBI the VFS exposes. Instances (Unit
 * struct, below) reference their definition by index into the global
 * UnitDef array.
 *
 * Phase C first pass captures only the fields needed to identify a
 * unit and find its sprite — weapons, damage tables, buttons, sounds
 * all live in the FBI but go unread for now. Add fields to UnitDef
 * and extend fbi_parser.c as Phase C features need them.
 */

#define TAK_UNITDEF_NAME_MAX   32     /* UnitName is usually ≤16 chars */
#define TAK_UNITDEF_SIDE_MAX   16     /* "ARA"/"VER"/"TAR"/"ZON" + null */
#define TAK_UNITDEF_OBJ_MAX    32
#define TAK_UNITDEF_DESC_MAX   64
#define TAK_UNITDEF_CAT_MAX    64     /* "ARA Monarch", "VER Infantry Attack", etc. */
#define TAK_DAMAGE_CATEGORY_MAX 16

typedef struct UnitDamageScale {
    char  category[32];
    float scale;
} UnitDamageScale;

/* Per-weapon stats parsed from FBI [WEAPONn] subsections. Up to 3
 * per unit. Sprint 1 captures the minimum needed for combat;
 * Phase G extends this with damage-category multipliers, projectile
 * physics (weaponvelocity, areaofeffect, edgeeffectiveness, etc.). */
typedef struct UnitWeapon {
    char    name[32];
    char    type[32];          /* type: Ballistic, Line of Sight, Remote Effect */
    char    damage_type[32];   /* damagetype */
    /* damagetype = paralyzer: a hit holds the target for its damage in
     * frames instead of wounding it (legacy:250385-250398,
     * legacy:233857-233878). */
    uint8_t paralyzer;
    /* The death type a kill by this weapon passes to Killed and Dying,
     * UNIT_DEATH_CAUSE_*, from its damagetype. */
    uint8_t death_cause;
    /* lightmap: small, medium or large, UNIT_GLOW_*. Drawing only. */
    uint8_t lightmap;
    /* nimbus: its cast plays the side's nimbus sheet round the caster
     * (legacy:249668-250439). Drawing only. */
    uint8_t nimbus;
    char    explosion_class[32]; /* explosionclass */
    /* waterexplosionclass, read for a host's look. The simulation never reads it. */
    char    water_explosion_class[32];
    char    weapon_art[32];    /* weaponart */
    char    model[32];         /* model projectile 3DO basename */
    char    subtype[32];       /* subtype for spell/special rules */
    char    hit_sound_class[24]; /* soundhitclass → soundclasses hit table */
    char    hit_sound[24];       /* soundhit — direct wav fallback */
    char    start_sound[24];     /* soundstart — played at each emission */
    char    water_sound[24];     /* soundwater: a shot landing in water (legacy:250181) */
    uint8_t sound_trigger;       /* soundtrigger: soundstart per emission (legacy:250030) */
    /* Line-of-Sight weapons (lightning/fire/mindcontrol/...): instant
     * ray + held beam effect rather than a travelling bolt. */
    /* Legacy dispatches Line-of-Sight weapons on SUBTYPE (:249761-249836):
     * 0 = plain flying LOS bolt (draws its model/weaponart like a
     * ballistic shot), 1 = lightning beam, 2 = flame cone (emittime),
     * 3 = instant effect with no projectile of its own. */
    uint8_t los_kind;
    uint8_t is_los;             /* los_kind != 0 */
    int32_t emit_ticks;          /* emittime (30Hz frames) → 60Hz ticks */
    int16_t bolt_ticks;          /* a lightning bolt's drawn life, ticks */
    uint8_t beam_inner[3];       /* innercolor RGB */
    uint8_t beam_middle[3];      /* middlecolor RGB */
    uint8_t beam_outer[3];       /* outercolor RGB */
    uint8_t beam_add;            /* its hweffect is translucent: drawn added */
    /* Remote Effect spells, from their own keys: kind 1 lays
     * ring_count rings of sprite_count radiusart sprites, kind 2
     * rains rain_per_second weaponart drops for rain_ticks. */
    uint8_t remote_kind;
    char    radius_art[3][32];
    int16_t radius_sprite[3];
    int16_t rain_sprite;
    int32_t ring_count, ring_delay_ticks, ring_duration_ticks, sprite_count;
    int32_t buildup_ticks, decay_ticks;
    int32_t rain_per_second, rain_ticks;
    int16_t rain_head;        /* a drop's picture drawn this far up, px, */
    int16_t rain_head_dx;     /* and this far right, so its head meets its burst */
    int32_t water_weapon;     /* waterweapon targeting flag */
    /* unitsonly: only units stop the shot. groundbounce: it bounces
     * off the ground (legacy:250034-250036). */
    uint8_t units_only;
    uint8_t ground_bounce;
    /* firestarter: its blast sets scenery that can burn alight rather
     * than wounding it (legacy:250028, 128781-128795). */
    uint8_t fire_starter;
    /* Remote Effect and Wandering shots are never stopped on the way
     * (legacy:249842-249950, :249099-249160). */
    uint8_t path_free;
    /* type = Wandering (legacy:249968-249979): the start, loop and end
     * art as sprite slots (-1 none), duration and variationtime in the
     * original's frames, maxvariation, and weaponvelocity in 1/65536 px
     * a frame cut into substeps (legacy:249000-249044, 250426-250433). */
    uint8_t is_wandering;
    uint8_t wander_steps;
    int16_t wander_art[3];
    int32_t wander_duration;
    int32_t wander_every;
    int32_t wander_max_variation;
    int32_t wander_step_fp;
    int32_t to_air_weapon;    /* toairweapon targeting flag */
    /* AimTolerance: how far off its target a unit that turns to shoot
     * may face and still fire, never under 0x200 (legacy:250064,
     * legacy:249365-249377). */
    int32_t aim_tolerance;
    int32_t no_air_weapon;    /* noairweapon targeting flag */
    int32_t no_radar;         /* noradar projectile/minimap flag */
    int32_t range;            /* world pixels */
    int32_t min_range;        /* minrange; 0 means no minimum */
    int32_t area_of_effect;   /* areaofeffect radius in world pixels */
    float   edge_effectiveness; /* edgeeffectiveness; AoE damage at radius */
    int32_t burst;            /* burst projectile count; 0/1 = single shot */
    int32_t burst_rate_ticks; /* burstrate converted to 60Hz ticks */
    int32_t spray_angle;      /* sprayangle authored angular spread */
    int32_t reload_ticks;     /* ticks (60 Hz); converted from FBI's seconds */
    int32_t switch_reload_ticks; /* switchreloadtime, else reload_ticks: the wait a switch to this slot sets */
    int32_t damage;           /* HP per hit (default damage; categories ignored for MVP) */
    int32_t damage_scale_count;
    UnitDamageScale damage_scales[TAK_DAMAGE_CATEGORY_MAX];
    int32_t mana_per_shot;    /* manapershot — drained from owner's pool on each fire */
    int32_t velocity_pps;     /* weaponvelocity → projectile pixels/sec (0 = hitscan) */
    /* Projectile art, resolved once at parse. Legacy reads `model` into
     * the weapon's 3DO slot and `weaponart` into its GAF slot
     * (legacy:250074, legacy:250088) and draws whichever is set. */
    uint8_t art_kind;         /* UNIT_WEAPON_ART_* */
    char    art_name[32];     /* model basename or weaponart sequence */
    /* A shooter ranked at or past veteranlevel fires veteranmodel in
     * place of model (legacy:250079, legacy:246620). veteranlevel
     * defaults to 10, the rank cap, so a weapon that names only the
     * model never swaps. */
    char    veteran_art_name[32];
    int32_t veteran_level;
    int16_t explosion_idx;    /* explosionclass slot, -1 = none */
    int16_t water_explosion_idx; /* waterexplosionclass slot, -1 = none */
    /* shakemagnitude in pixels and shakeduration in seconds: the view
     * shakes where a shot of this weapon lands (legacy:250066). */
    int16_t shake_magnitude;
    float   shake_duration;
    /* shadowgaf plus shadowart resolve to the sprite each shot lays on
     * the ground under it. Legacy needs both keys (legacy:250152). */
    int16_t shadow_sprite;    /* projectile sprite slot, -1 = none */
    /* Spin: when all three are zero the projectile's pitch tracks its
     * velocity vector instead (legacy:250016-250020, legacy:246661). */
    int32_t spin_pitch;       /* spinpitch, 65536/turn per legacy tick */
    int32_t spin_heading;     /* spinheading */
    int32_t spin_roll;        /* spinroll */
    /* Ballistic flight. gravityadjustment scales the engine constant
     * and lobpreferred picks the high arc (legacy:246477). */
    float   gravity_adjust;
    uint8_t lob_preferred;
    uint8_t is_gravity;       /* type = Ballistic → arced flight */
    uint8_t dropped;          /* subtype = Dropped → no launch impulse */
    /* subtype = mindcontrol: the hit rolls to take the unit over and
     * deals no damage (legacy:249801, legacy:247761). A turntostone or
     * turntofrozen shot flies the same way and its roll turns the unit
     * to stone or ice (legacy:249811-249826, legacy:247868-247996).
     * One of UNIT_SPELL_*, 0 for any other weapon. */
    uint8_t mind_control;
    /* `dontleadtargets`: no lead, the shot aims at its target's sweet
     * spot where it stands (legacy:234045, read at legacy:250050). */
    uint8_t dont_lead;
    /* A hover attacker's standoff and height with this weapon, 0 to take
     * the unit's (legacy:250022-250024), and the `dropped` key, which
     * sends the attack another way (legacy:250054-250055, 30051). */
    int16_t hover_attack_dist;
    int16_t hover_attack_alt;
    uint8_t drop_key;
    /* A Guided weapon's own turnrate, how fast its shot turns onto its
     * target, in degrees a second. 0 flies straight. */
    uint16_t turn_rate;
    /* Button icon JPEG names (no extension, no path) — resolve to
     * `data/anims/weaponpic/<lowercased>.jpg`. The legacy engine reads
     * these `buttonimage*` fields from the inline [WEAPONn] section
     * to render per-weapon icons on the Primary/Secondary/Special
     * sidebar buttons (legacy:250088+). */
    char    icon_up[32];        /* buttonimageup     — normal state    */
    char    icon_down[32];      /* buttonimagedown   — pressed state   */
    char    icon_selected[32];  /* buttonimageselected — active weapon */
    char    icon_disabled[32];  /* buttonimagedisabled — out of mana   */
} UnitWeapon;

#define UNIT_SPELL_MIND   1
#define UNIT_SPELL_STONE  2
#define UNIT_SPELL_FROZEN 3

/* In-flight projectile spawned when a weapon fires. Travels toward
 * the target unit (or its last-known position) at weapon velocity;
 * applies damage + despawns on arrival. Rendered as a small bright
 * dot until per-weapon GAF sprites are wired (legacy: explosionclass /
 * model from the [WEAPONn] FBI block). Mirrors legacy data flow at
 * legacy:249423 (`Weapon_SpawnProjectile`). */
typedef struct Projectile {
    int32_t  world_x, world_y;
    float    sub_x, sub_y;        /* the fraction of a pixel owed  */
    float    dir_x, dir_y;        /* unit vector in world space   */
    float    speed_ppt;           /* pixels per tick (60Hz)        */
    int32_t  damage;
    int32_t  area_of_effect;
    float    edge_effectiveness;
    int32_t  damage_scale_count;
    UnitDamageScale damage_scales[TAK_DAMAGE_CATEGORY_MAX];
    int16_t  target;              /* unit slot, or -1              */
    int16_t  shooter;             /* firing unit slot — for XP credit */
    int16_t  ttl_ticks;           /* despawn safety net            */
    uint8_t  alive;
    uint8_t  player_id;
    uint8_t  visual_kind;         /* UNIT_PROJECTILE_VIS_* */
    uint8_t  friendly_fire;       /* ground shot: damage ALL teams */
    uint8_t  mind_control;        /* copied from the firing weapon */
    uint8_t  death_cause;         /* copied from the firing weapon */
    int32_t  dest_x, dest_y;      /* detonation point when target < 0 */
    char     hit_sound_class[24]; /* copied from the firing weapon */
    char     hit_sound[24];
    char     water_sound[24];
    /* LOS beam: holds the visual for ttl_ticks. Lightning hit at fire,
     * src→world is its ray. A flame's front flies from src as a shot does,
     * age_ticks counting its life, and both speeds are 0 once it ends. */
    uint8_t  is_beam;
    uint8_t  beam_rgb[3][3];      /* [inner|middle|outer][r,g,b] */
    uint8_t  beam_add;            /* drawn added. Drawing only, not saved. */
    int32_t  src_x, src_y;
    /* Arc + orientation. Legacy integrates gravity into the vertical
     * velocity each substep and derives pitch from the velocity vector
     * unless the weapon spins (legacy:246648-246676). */
    float    height;              /* world px above the launch ground   */
    float    vel_up_ppt;          /* vertical velocity, px per tick     */
    float    gravity_ppt2;        /* per-tick gravity; 0 = flat flight  */
    float    heading, pitch, roll;/* render orientation, radians        */
    float    spin_pitch, spin_heading, spin_roll;  /* radians per tick  */
    int32_t  src_height;          /* terrain height under the muzzle    */
    /* The height the shot left at, and 1 when that is the QueryWeapon
     * piece rather than the flat clearance. Drawing only, not saved. */
    float    muzzle_height;
    uint8_t  from_piece;
    uint16_t age_ticks;           /* drives the weaponart frame cycle   */
    uint8_t  art_kind;            /* UNIT_WEAPON_ART_*                  */
    uint8_t  color_idx;           /* owner team colour (legacy:249446)  */
    int16_t  art_idx;             /* art cache slot, -1 = unresolved    */
    int16_t  explosion_idx;       /* explosionclass slot, -1 = none     */
    int16_t  shadow_idx;          /* ground shadow sprite, -1 = none    */
    uint8_t  hidden;              /* a spell's shot, drawn by effects  */
    /* TAK_SHOT_* weapon flags (tak_shot_path.h) plus
     * UNIT_PROJ_PATH_TESTED on a shot that meets what it flies into. */
    uint8_t  path_flags;
    /* UNIT_BLAST_*: what the shot's blast does to scenery. */
    uint8_t  blast_flags;
    /* A Wandering shot (legacy:249059-249174), stepped once a frame:
     * its UNIT_WANDER_* phase, the picture and hold of the art it
     * shows, its 16.16 position and velocity, the velocity it set out
     * with, the two spreads its turns draw from and their stream, the
     * frames left of its run and to its next turn, and the frames
     * between turns. wander is 0 for every other shot. */
    uint8_t  wander;
    uint8_t  wander_steps;
    uint16_t wander_hold;
    uint16_t wander_pic;
    int32_t  wander_x_fp, wander_y_fp;
    int32_t  wander_vx_fp, wander_vy_fp;
    int32_t  wander_base_vx, wander_base_vy;
    float    wander_amp_x, wander_amp_y;
    uint32_t wander_seed;
    int32_t  wander_left, wander_turn, wander_every;
    int16_t  wander_art[3];       /* start, loop, end sprite slots      */
    /* A guided shot's turn onto its target, its weapon's turn_rate. */
    uint16_t turn_rate;
} Projectile;

/* The phases of a Wandering shot: one frame waiting on its caster, its
 * start art, the run that bursts every frame, its end art. */
#define UNIT_WANDER_WAIT  1
#define UNIT_WANDER_START 2
#define UNIT_WANDER_LOOP  3
#define UNIT_WANDER_END   4

/* The weapon is unitsonly, so its blast leaves scenery alone
 * (legacy:245240), and the weapon is a fire starter (legacy:250028). */
#define UNIT_BLAST_UNITS_ONLY   0x01u
#define UNIT_BLAST_FIRE_STARTER 0x02u
/* The shot's weapon is a paralyzer: it holds what it hits. */
#define UNIT_BLAST_PARALYZER    0x04u

/* A shot that runs the per cell test on its way (legacy:245377-245476).
 * Remote effect and wandering shots never do. */
#define UNIT_PROJ_PATH_TESTED 0x80u

#define UNIT_PROJECTILE_VIS_GENERIC 0
#define UNIT_PROJECTILE_VIS_ARROW   1
#define UNIT_PROJECTILE_VIS_CANNON  2
#define UNIT_PROJECTILE_VIS_MAGIC   3
#define UNIT_PROJECTILE_VIS_REMOTE  4
#define UNIT_PROJECTILE_VIS_FLAME   5   /* a flame beam: particles, no ray */

/* Resolved projectile art (legacy:250074 model / legacy:250088
 * weaponart / the beam subtypes at legacy:249761). */
#define UNIT_WEAPON_ART_NONE   0
#define UNIT_WEAPON_ART_MODEL  1
#define UNIT_WEAPON_ART_SPRITE 2
#define UNIT_WEAPON_ART_BEAM   3

/* One-shot impact effect: the weapon's explosionclass sprite played at
 * the point of impact (legacy:245025). */
typedef struct ProjectileEffect {
    int32_t  world_x, world_y;
    int32_t  height;
    int32_t  height_fp;        /* height in 16.16 while it rises or falls */
    int32_t  rise;             /* height change per tick, 16.16 (sparkles) */
    int32_t  stop_fp;          /* a riser ends above this, a faller at it */
    int16_t  sprite_idx;
    uint16_t age_ticks;
    uint16_t life_ticks;       /* gone at this age, 0 when the height ends it */
    uint8_t  ticks_per_frame;  /* ticks each picture shows */
    uint8_t  sheet_timed;      /* each picture holds the frames its sheet says */
    uint8_t  loops;            /* the pictures repeat instead of playing out */
    uint8_t  alive;
    int16_t  owner;            /* the unit it plays for, -1 for none */
    int32_t  vx_fp, vy_fp;     /* ground travel a tick, 16.16 */
    int32_t  x_acc, y_acc;     /* the fraction of a pixel carried */
    uint16_t delay_ticks;      /* neither shown nor moved until this runs out */
    int16_t  land_explosion;   /* explosionclass played where a faller lands, -1 none */
    int16_t  pic_dx, pic_dy;   /* its picture drawn this far right and up, px */
    uint32_t damage_owner_id;  /* damage flame: stable owner, 0 for other effects */
    int16_t  damage_node;      /* authored damage attachment in the owner's model */
    /* A puff of smoke or steam: its unit's stable id, and the picture it
     * shows, the ticks that picture has left and the one it ends on. */
    uint32_t puff_owner_id;
    uint8_t  pic, pic_end;
    uint16_t pic_left;
    /* A wake or thrust point: its unit's stable id, its colour (the
     * original's ARGB), its stage and the ticks the stage holds and has
     * left. A point has no sprite. */
    uint32_t wake_owner_id;
    uint32_t argb;
    uint8_t  wake_stage, wake_hold;
    uint16_t wake_left;
    /* Drawn added to what is under it rather than blended over it. */
    uint8_t  add;
    /* A burst's fire, drawn before the other effects of its pass so the
     * same burst's dust lies over it. On a lit weapon's flash: drawn under
     * every picture of the pass. */
    uint8_t  under;
    /* A ring particle on the far side of its unit, drawn before the units. */
    uint8_t  behind;
    /* A sparkle's unit's stable id, so a reused slot does not claim it. */
    uint32_t ring_owner_id;
    /* Provisional: a soft oblong of light, no picture, its half width
     * and height in px. 0 for any other effect. */
    uint8_t  glow_w, glow_h;
    /* Its brightness in 16ths of the original Wisp's flash. */
    uint8_t  glow_root16;
    /* A large body's bloom: flatter in the middle than a strike's flash. */
    uint8_t  glow_flat;
    /* A cast's nimbus: flat on the ground under every unit. */
    uint8_t  ground;
    /* The stable id of the unit it follows by its ground point, 0 for none. */
    uint32_t follow_id;
    /* A flame of the breath in shot slot flame_beam - 1, 0 for none. */
    int16_t  flame_beam;
    /* Its sheet plays once over this many ticks, 0 by ticks_per_frame. */
    uint16_t sheet_ticks;
} ProjectileEffect;

/* Blood on the ground: where a speck came down, in its colour. Seen
 * only, so it is in no save and no hash. */
typedef struct UnitStain {
    int32_t  world_x, world_y, height;
    uint32_t argb;      /* 0 for a slot never used */
} UnitStain;

/* Every stain there is room for, live or not, how many, and the slot
 * the next one takes, which holds the oldest. out_next may be NULL. */
const UnitStain *Units_GetStains(int *out_count, int *out_next);
/* Whether the screen draws a stain: on any ground once seen, in sight
 * or under the fog. */
int Units_StainShows(const struct GameWorld *world, const UnitStain *s);

/* A speck of blood in the air, from a thrown piece, in world px and px
 * a tick. Seen only, so it is in no save and no hash. */
typedef struct UnitGibSpeck {
    uint8_t  alive;
    uint32_t argb;
    float    x, y, h;
    float    vx, vy, vh;
} UnitGibSpeck;

/* Every such speck there is room for, live or not, and how many. */
const UnitGibSpeck *Units_GetGibSpecks(int *out_count);
/* "160 35 0" as an RGB triple. 0 when the text holds no three numbers. */
int Units_ParseBloodColor(const char *text, uint8_t rgb[3]);

/* The light flash sizes, as a weapon's `lightmap` names them. */
enum { UNIT_GLOW_NONE = 0, UNIT_GLOW_SMALL, UNIT_GLOW_MEDIUM, UNIT_GLOW_LARGE };

/* The picture an effect shows now, whatever has played it so far. */
int Units_EffectPicture(const ProjectileEffect *e);
/* 1 when the local player sees the effect: its ground is in sight, and a
 * unit's flame or puff shows only while the unit does. */
int Units_EffectShows(const struct GameWorld *world, const ProjectileEffect *e);
/* An aura a unit casts round itself: its file's [AdjustArmor],
 * [AdjustAttack] or [AdjustJoy] section (legacy:163515-163527), read as
 * legacy:231765-231795. A radius of 0 is no aura. */
typedef struct UnitAura {
    float   adjustment;      /* a scale for armour and attack, a heal for joy */
    int32_t radius;          /* px */
    float   edge;            /* edgeeffectiveness */
    uint8_t affects_enemy;   /* the other side only, else its own and allies */
} UnitAura;

#define UNIT_AURA_ARMOR  0
#define UNIT_AURA_ATTACK 1
#define UNIT_AURA_JOY    2

typedef struct UnitDef {
    char     unitname[TAK_UNITDEF_NAME_MAX];   /* canonical id, e.g. "ARAKING" */
    char     side    [TAK_UNITDEF_SIDE_MAX];   /* "ARA" / "VER" / "TAR" / "ZON" */
    char     objectname[TAK_UNITDEF_OBJ_MAX];  /* 3DO/GAF asset name           */
    /* `corpse` names the feature this unit leaves where it fell, and
     * the two adjust fields shift that feature's footprint origin by
     * whole cells. Only the big keeps and castles use them, because
     * their corpse footprint is not the same shape as the building
     * (legacy:163152-163159). */
    char     corpse[TAK_UNITDEF_OBJ_MAX];
    int32_t  corpse_adjust_x;
    int32_t  corpse_adjust_z;
    /* `stone` and `frozen` name the statue a unit turned to stone or
     * ice leaves, placed as its corpse is (legacy:163161-163176,
     * legacy:227395-227416). */
    char     stone[TAK_UNITDEF_OBJ_MAX];
    char     frozen[TAK_UNITDEF_OBJ_MAX];
    /* `animatetype`: the unit an animator raises out of an animatable
     * feature, where a resurrector brings back the unit the corpse
     * came from (legacy:163138-163145, 13061-13072). */
    char     animate_type[TAK_UNITDEF_NAME_MAX];
    /* FBI's `name` field — display name shown in the HUD's status box.
     * For monarchs this is the character's name ("Elsin", "Lokken",
     * "Kirenna", "Thirsha"); for other units a class label like "Bowman". */
    char     display_name[TAK_UNITDEF_DESC_MAX];
    /* FBI's `description` field — faction or unit-class tag, e.g.
     * "Aramon", "Taros", "Veruna", "Zhon" for monarchs. Shown as
     * subtitle/tooltip in legacy. */
    char     description[TAK_UNITDEF_DESC_MAX];
    char     category[TAK_UNITDEF_CAT_MAX];    /* free-form, e.g. "ARA Monarch" */
    char     damage_category[32];              /* damagecategory lookup key */
    char     soundclass[32];                   /* voice class, unit_default when absent (legacy:162820) */
    char     bodytype[16];                     /* hit sound material, "default" when absent (legacy:163138) */
    /* bloodcolor1..3 of the unit file as RGB, and whether it names any.
     * A unit with none whose script answers QueryBlood bleeds red. */
    uint8_t  has_blood;
    uint8_t  blood_rgb[3][3];
    float    mogrium_bounty;                   /* mana granted to the killer (def+0x222) */
    int      unitnumber;
    float    buildtime;
    int      build_cost;        /* mana spent to construct this unit  */
    float    worker_time;       /* builder work rate from FBI workertime */
    int32_t  build_distance;    /* builddistance — reach to the build site */
    /* `builderlimited`: helps build only the types on its own build
     * list (legacy:163099-163100, legacy:233569-233572). */
    uint8_t  builder_limited;
    /* `healtime`: build work per second of free self repair, not hit
     * points per second. Health restored each second is
     * heal_time/buildtime of the maximum, so a unit left alone mends
     * fully in buildtime/heal_time seconds. */
    float    heal_time;
    /* `experiencepoints` from FBI — when this unit dies, the killer
     * gains this many XP (legacy legacy:162918, default
     * 0x29a = 666). Drives the veteran-rank system. */
    int      kill_xp_value;
    int      noveteran;     /* never gains rank (legacy:163080) */
    /* `commander` (legacy:163074). With Monarch Expendable off its death
     * removes the owner's whole army at once (legacy:227174). */
    int      commander;
    /* `isfeature` (legacy:163000), the walls. Created but never counted
     * as a unit built (legacy:226971). */
    int      is_feature;

    /* Combat / movement stats from FBI UNITINFO. */
    int32_t  max_health;       /* maxdamage; 0 if not specified */
    int32_t  sight_distance;   /* world pixels; 0 if not specified */
    int32_t  radar_distance;   /* radardistance; radar-only detection radius */
    /* radardistancejam and sightdistancejam, in world pixels: tags of
     * our own for mods, which no shipped unit sets (docs/MODDING.md). */
    int32_t  radar_jam_distance;
    int32_t  sight_jam_distance;
    int32_t  can_fly;          /* canfly; needed for air target filters */
    int32_t  cruise_alt;       /* cruisealt: flight height above ground (legacy:162970) */
    /* hoverattack, hoverattackdistance and hoverattackaltitude, the last
     * cruisealt when unset (legacy:163005-163011). */
    uint8_t  hover_attack;
    int16_t  hover_attack_dist;
    int16_t  hover_attack_alt;
    int16_t  attack_run_length;   /* attackrunlength (legacy:163062) */
    /* activatewhenbuilt — legacy activates the unit the moment it
     * finishes (sets ACTIVATION and runs the COB Activate script;
     * lodestones raise their crystal through this). */
    int32_t  activate_when_built;
    int32_t  floater;          /* floater; unit floats on water surface */
    /* canhover and upright (legacy:162991-162994): an upright unit that
     * hovers wades with its origin waterline under the sea. */
    uint8_t  can_hover;
    uint8_t  upright;
    /* ghost (legacy:163076): drawn half see through (legacy:197442-197457). */
    uint8_t  ghost;
    /* amphibious (legacy:162997): a flyer with it may land under water,
     * down to its maxwaterdepth (legacy:220103-220109). */
    uint8_t  amphibious;
    /* Shadow keys. `noshadow` drops the shadow (legacy:163001), and a
     * unit naming both `shadowgaf` and `shadowart` blits that sprite
     * instead of casting a silhouette (legacy:163413-163418). */
    int32_t  no_shadow;
    char     shadow_gaf[32];
    char     shadow_art[32];
    int32_t  waterline;        /* waterline; model waterline offset */
    int32_t  transport_size;   /* transportsize; carried slot footprint */
    int32_t  transport_capacity; /* transportcapacity; carried unit count */
    int32_t  transport_size_capacity; /* transportsizecapacity; size budget */
    int32_t  cant_be_transported; /* cantbetransported flag */
    /* wind or windgenerator: the unit's script hears WindChange when
     * the wind changes (legacy:162879-162890, 178908-178916). */
    uint8_t  wind;
    /* cantbecaptured (legacy:163021): mind control neither aims at
     * this unit nor takes it. */
    int32_t  cant_be_captured;
    /* cantbestoned and cantbefrozen, forced on for a monarch and for
     * anything that is not bmcode 1 (legacy:163161-163180). */
    uint8_t  cant_be_stoned;
    uint8_t  cant_be_frozen;
    /* immunetoparalyzer: a paralyzer's hit leaves it free
     * (legacy:163003, legacy:233866). */
    uint8_t  immune_to_paralyzer;
    int32_t  transported_size; /* transportedsize override when carried */
    int32_t  transport_distance; /* transportdistance; load/unload radius */
    char     movement_class[32];/* movementclass key into moveinfo.tdf */
    int32_t  min_water_depth;  /* minwaterdepth */
    int32_t  max_water_depth;  /* maxwaterdepth */
    int32_t  bad_min_water_depth; /* badminwaterdepth */
    int32_t  bad_max_water_depth; /* badmaxwaterdepth */
    int32_t  bad_slope;        /* badslope */
    int32_t  max_water_slope;  /* maxwaterslope */
    int32_t  bad_water_slope;  /* badwaterslope */
    float    max_velocity;     /* TAK units/sec from FBI; convert to pixels/tick at runtime */
    float    water_multiplier; /* watermultiplier: speed and turning below the sea */
    float    road_multiplier;  /* roadmultiplier: the same on a road */
    /* Movement law (FBI acceleration/brakerate/turnrate). Authored at
     * the original 30 Hz frame rate: acceleration and brakerate are
     * velocity-units gained/lost per frame, turnrate is TA angle units
     * (65536 = full circle) per frame. Converted at runtime so the
     * authored times-to-speed and turn periods are preserved at 60 Hz. */
    float    acceleration;
    float    brake_rate;
    float    turn_rate;
    /* turninplacerate, the turn of a walker standing still. One with
     * none never turns its body onto what it shoots (legacy:162866,
     * legacy:249301-249306). */
    float    turn_in_place_rate;
    /* bankscale, how far a flyer is drawn rolled into its turns. */
    float    bank_scale;

    /* Capability bitmask — drives which action buttons appear when
     * this unit is selected (legacy:150627+, where each bit of the
     * def's flag word lights its button). FBI fields parsed: canmove,
     * canstop, canattack, canguard, canpatrol, cancloak, cantransport,
     * builder. The ATTACK and stance buttons go by Units_DefTakesAttack
     * and Units_DefHasStances instead. */
    uint32_t cap_flags;
#define UNIT_CAP_MOVE      (1u << 0)
#define UNIT_CAP_STOP      (1u << 1)
#define UNIT_CAP_ATTACK    (1u << 2)   /* canattack, for the def hash only */
#define UNIT_CAP_GUARD     (1u << 3)
#define UNIT_CAP_PATROL    (1u << 4)
#define UNIT_CAP_CLOAK     (1u << 5)
#define UNIT_CAP_TRANSPORT (1u << 6)
#define UNIT_CAP_BUILDER   (1u << 7)
#define UNIT_CAP_RECLAIM   (1u << 8)   /* canreclaim — CLEAR button */
#define UNIT_CAP_RESURRECT (1u << 9)   /* canresurrect              */
#define UNIT_CAP_REPAIR    (1u << 10)  /* canrepair  — HEAL button  */
#define UNIT_CAP_LOAD      (1u << 11)  /* canload    — LOAD button  */
#define UNIT_CAP_W_SWITCH  (1u << 12)  /* weaponswitching — Pri/Sec/Special */
#define UNIT_CAP_CAPTURE   (1u << 14)  /* cancapture (legacy:163056)  */
#define UNIT_CAP_ANIMATE   (1u << 13)  /* cananimate (legacy:163045)  */
    /* unitstandorders: the stance buttons show unless it is 0
     * (legacy:163025). */
    uint8_t  unit_stand_orders;

    /* Mana economy fields. The legacy engine treats two FBI pairs
     * as additive contributions to the owning player's pool:
     *   `MaxMana`            (monarch built-in capacity)
     *   `ManaRechargeRate`   (monarch built-in regen, per-second)
     *   `mogriumstorage`     (lodestone capacity bonus)
     *   `mogriumincome`      (lodestone regen bonus, per-second)
     *
     * The unit contributes (max_mana + mogrium_storage) to its
     * player's pool capacity and (mana_recharge_per_sec +
     * mogrium_income_per_sec) to regen on spawn, and removes the
     * same on death. Spending side (manapershot) is per-weapon and
     * lives on UnitWeapon. */
    int32_t  max_mana;
    float    mana_recharge_per_sec;
    int32_t  mogrium_storage;
    float    mogrium_income_per_sec;

    /* Building footprint in tiles (16 world-pixels per tile). 0 for
     * non-buildings. The placement preview uses this to draw the
     * outline at the cursor and clip-test against terrain features.
     * `max_slope` bounds the steepest tile the unit can be built on
     * (legacy maxslope/badslope at FBI offsets 0x10/0x11). */
    int      footprint_x;
    int      footprint_z;
    int      max_slope;

    /* Occupancy inputs. `bmcode` is the FBI build-menu code
     * (legacy:162925): 0 means a building, and only buildings get a
     * parsed yardmap (legacy:163208). `yardmap` is footprint_z rows of
     * footprint_x bytes, one per map cell. See tak_occupancy.h.
     * `is_gate` (FBI gate=, legacy:163110-163112) tags the cells that
     * block only while closed as gate cells; `onoffable`
     * (legacy:163023-163024) is what puts the Active/Inactive order
     * buttons on the HUD. */
    uint8_t *yardmap;
    int32_t  bmcode;
    int32_t  is_gate;
    int32_t  onoffable;
    UnitAura auras[3];       /* UNIT_AURA_* */
    /* Set when any yardmap cell carries the sacred bit ('S',
     * legacy:163237): the building only stands on a sacred site. */
    int      yardmap_sacred;
    /* Set for a building whose yard has no ground cell: it goes up at sea
     * level less its waterline (legacy:218971-218975, :219464-219481). */
    uint8_t  yard_floats;

    /* Inline [WEAPON1..3] sections from FBI. num_weapons is 0..3. */
    int          num_weapons;
    UnitWeapon   weapons[3];
    /* The weapons a death bursts with: [EXPLODEAS], then [SELFDESTRUCTAS]
     * for a self destruct (legacy:163574-163603). Bit k of death_weapon_set
     * says death_weapons[k] was read. */
    UnitWeapon   death_weapons[2];
    uint8_t      death_weapon_set;
    /* `selfdestructcountdown`: seconds a self destruct counts down, 2
     * when the file has none (legacy:163089-163095). */
    uint8_t      selfd_countdown;
    /* The cloak (legacy:162947-162963): mana a second still and moving,
     * the latter cloakcost when the file has none, the distance an
     * enemy keeps it off at, 80 when unset (legacy:163619-163620), and
     * whether a new unit wants it. cloakcost above 0 is what lets a unit
     * cloak (legacy:9760). */
    float        cloak_cost_per_sec;
    float        cloak_cost_moving_per_sec;
    int32_t      min_cloak_distance;
    uint8_t      init_cloaked;

    /* Per-player-color baked meshes. NULL until first spawn with
     * that color; Mesh_Bake fills it lazily. */
    UnitMesh *mesh_per_color[12];

    /* The model's lowest and highest points above the unit's base in
     * whole px, the original's def+0x13e and def+0x14a. Read from the
     * def's 3DO on first use, the same file on every machine, and never
     * from a bake. A shot inside this span strikes the unit
     * (legacy:236955-236975, :245426-245437). */
    int16_t  body_bottom_px;
    int16_t  body_top_px;
    uint8_t  body_span_set;
    /* The original's type height in 16.16, read with the span: the highest
     * vertex of the whole model at rest, never under 0 (legacy:163410,
     * legacy:270822-270856). Sight reads it. */
    int32_t  model_top16;
    /* The same model's box across and along, def+0x13a to def+0x14e,
     * which a blast measures to unturned (legacy:245164-245209). */
    int16_t  body_min_x_px, body_max_x_px;
    int16_t  body_min_z_px, body_max_z_px;
    /* The root piece's selection quad in model units, read with the span.
     * A shot in the unit's cell strikes only inside it (legacy:237007-237027).
     * No model takes its footprint, a model without one leaves it unset. */
    int32_t  body_quad[4][2];
    uint8_t  body_quad_set;

    /* A ship's hull in px from its 3DO (M-012): bow ahead of the centre,
     * stern behind, half the beam. hull_set is 0 until worked out, 1 for
     * a ship and 2 for anything else. */
    int16_t  hull_fore_px;
    int16_t  hull_aft_px;
    int16_t  hull_half_beam_px;
    uint8_t  hull_set;

    /* maneuverleashlength (legacy:163060). */
    int32_t  leash_length;

    /* fireatwillrandom: a target search draws at random among what is
     * in range rather than taking the nearest (legacy:163097). */
    uint8_t  fire_at_will_random;
    /* standingunitorder: the stance a unit is born with, 1 hold
     * position and 2 maneuver (legacy:162926-162947). has_standing_order
     * is 0 when the file does not say, and the unit starts offensive. */
    uint8_t  has_standing_order;
    uint8_t  standing_order;
    /* Without standingunitorder the movement is standingmoveorder,
     * default 2, roam, which has no leash (legacy:162930-162934,
     * legacy:13733-13737). */
    uint8_t  roams;
    /* The script releases the shot itself, by setting port 23 during
     * FireWeapon (legacy:223397-223400). Found by reading the script. */
    uint8_t  script_launches;
    /* The battle's mission leaves the type off its roster, so no one
     * may make one (legacy:226872-226874). */
    uint8_t  mission_barred;
    /* Its script runs its own walk cycle, from a watcher thread or from
     * MoveRate, by calling or starting `walk` itself. */
    uint8_t  script_walks;
    /* totalallowed: the most of the type one seat may own, frames
     * counted. 0 is no cap, as the key's absence, and below 0 none. */
    int16_t  total_allowed;

    /* COB script bundle (Phase D). Loaded eagerly per-def. */
    CobScript *cob_script;
} UnitDef;

/* ── Unit instance ──────────────────────────────────────────────────
 *
 * One Unit per thing on the map. Stored in a flat array on the
 * GameWorld side (Units_GetActive etc.) so the render loop is a
 * simple linear walk. The array holds TAK_MAX_UNITS, room for eight
 * seats of about a thousand units each, and the lobby's units per
 * player limit (2000 at most) caps each seat inside it. Every table
 * kept by unit slot is this size. */
#define TAK_MAX_UNITS 8192
/*
 *
 * Coordinates are **world pixels** — same space as cam_x/cam_y. The
 * render layer converts to window pixels with (world_x - cam_x).
 */
/* Command kinds for unit orders (Sprint 1 minimal RTS).
 * Eventually Phase H formalises this with a queue and richer kinds. */
#define UNIT_CMD_NONE    0
#define UNIT_CMD_MOVE    1   /* walk to (cmd_x, cmd_y) */
#define UNIT_CMD_ATTACK  2   /* approach + attack target_handle */
#define UNIT_CMD_BUILD   3   /* approach (cmd_x,cmd_y) and add HP to target */
#define UNIT_CMD_PATROL  4   /* walk between (cmd_x,cmd_y) and patrol_x/y */
#define UNIT_CMD_GUARD   5   /* follow/protect friendly target_handle */
#define UNIT_CMD_REPAIR  6   /* target friendly damaged unit/building */
#define UNIT_CMD_RECLAIM 7   /* reclaim/clear target feature or unit */
#define UNIT_CMD_LOAD    8   /* transport pickup target */
#define UNIT_CMD_UNLOAD  9   /* transport drop point */
#define UNIT_CMD_ATTACK_GROUND 10 /* fire at (cmd_x,cmd_y) until new order */
#define UNIT_CMD_RESURRECT 11 /* raise the corpse at reclaim_tile (or, in
                               * animate mode, the animatable feature) */
#define UNIT_CMD_BOARD   12  /* walk to target transport and wait to be
                              * picked up (legacy:10505-10580) */

#define UNIT_PATH_MAX_WAYPOINTS 96

/* ── Animation state machine ───────────────────────────────────────
 *
 * A unit is always in exactly one anim state. The per-tick
 * update_animation function reconciles the *desired* state (derived
 * from cmd, target, health, etc.) with the *active* state, firing
 * COB scripts on entry and killing them on exit. Extending the
 * machine to spell-cast, build, takeoff, etc. is a matter of
 * adding new states + their script names.
 *
 * Per-weapon state is independent of the unit-level state — a unit
 * can be MOVING while weapon[0] is mid-aim. The combat system
 * loops over weapons each tick; each has its own cooldown +
 * AimWeapon thread reference. Multi-weapon units (some monarchs
 * have 3 weapons) get all of them firing on schedule. */
typedef enum {
    UNIT_ANIM_IDLE     = 0,   /* Create finished, no orders */
    UNIT_ANIM_MOVING   = 1,   /* walk script keeps animating legs */
    UNIT_ANIM_ATTACKING= 2,   /* in weapon range, AimWeapon/FireWeapon */
    UNIT_ANIM_BUILDING = 3,   /* StartBuilding script (Phase F) */
    UNIT_ANIM_DYING    = 4,   /* Killed script running */
    UNIT_ANIM_DEAD     = 5    /* Killed done; cleanup pending */
} UnitAnimState;

/* Entry points legacy invokes exactly once per state edge. The engine
 * counts its own invocations so tests can assert the contract without
 * caring whether a given script defines the entry point.
 * See docs/notes/2026-09-09-cob-entry-points.md. */
typedef enum {
    UNIT_SCRIPT_EV_START_BUILDING = 0,
    UNIT_SCRIPT_EV_STOP_BUILDING  = 1,
    UNIT_SCRIPT_EV_START_MOVING   = 2,
    UNIT_SCRIPT_EV_STOP_MOVING    = 3,
    UNIT_SCRIPT_EV_ACTIVATE       = 4,
    UNIT_SCRIPT_EV_BEGIN_FLIGHT   = 5,
    UNIT_SCRIPT_EV_BEGIN_LANDING  = 6,
    UNIT_SCRIPT_EV_END_TRANSPORT  = 7,
    UNIT_SCRIPT_EV_COUNT          = 8
} UnitScriptEvent;

/* Per-weapon runtime state, one per slot up to UnitDef.num_weapons.
 * cooldown_ticks counts down each tick after a shot. aim_target names
 * what the last AimWeapon was asked to aim at, -1 to ask again, and
 * aim_ready says its script has set port 22 for the slot since. */
typedef struct UnitWeaponState {
    int32_t cooldown_ticks;
    int32_t burst_ticks;
    int16_t burst_remaining;
    int16_t burst_target;
    int8_t  aim_thread_slot;     /* the thread the last AimWeapon took */
    int16_t aim_ticks;           /* ticks since that AimWeapon began */
    int16_t aim_target;          /* target handle for the active aim */
    int16_t aim_heading;         /* the heading that aim was asked for */
    uint8_t aim_ready;
    /* A drawn shot waiting on the script's release, port 23
     * (legacy:245900-245904): UNIT_DRAW_*, and the target drawn at. */
    int8_t  draw;
    int16_t draw_target;
} UnitWeaponState;

#define UNIT_DRAW_NONE    0
#define UNIT_DRAW_DRAWN   1   /* FireWeapon runs, nothing released yet */
#define UNIT_DRAW_RELEASE 2   /* the script set port 23 */
#define UNIT_DRAW_LOST    3   /* its target went, until the next draw */
/* draw_target of a shot drawn at an attack-ground order's point. */
#define UNIT_DRAW_GROUND  (-2)

/* Aggression posture per the legacy engine
 * (the legacy reference ~9063 + 151409). Stored at unit+0x264 bits
 * 21..23 in legacy; we keep a clean enum here. Drives the auto-target
 * loop: passive units never auto-attack, defensive only fires at
 * close threats, offensive actively pursues enemies in sight range. */
#define UNIT_AGGRO_PASSIVE    0
#define UNIT_AGGRO_DEFENSIVE  1
#define UNIT_AGGRO_OFFENSIVE  2

/* Mover route bits, the same bits the legacy mover keeps in its flag
 * word: a refused step (legacy:184173-184178) and a held neighbouring
 * cell (legacy:184714-184728). */
#define UNIT_ROUTE_BLOCKED       0x08
#define UNIT_ROUTE_BLOCKED_HARD  0x04
#define UNIT_ROUTE_NEAR_BLOCK    0x20

#define UNIT_ALIVE_DEAD        0
#define UNIT_ALIVE_ACTIVE      1
#define UNIT_ALIVE_DYING       2
#define UNIT_ALIVE_TRANSPORTED 3

/* The death type Killed and Dying hear: 0 with no weapon, 1 for a weapon
 * of any other damagetype, 2 fire, which leaves a burning body, and 3
 * explosion, which throws every piece, as the original shows
 * (legacy:227088-227181). */
#define UNIT_DEATH_CAUSE_NONE      0
#define UNIT_DEATH_CAUSE_WEAPON    1
#define UNIT_DEATH_CAUSE_FIRE      2
#define UNIT_DEATH_CAUSE_EXPLOSION 3

/* Whiteout death length. The original subtracts 0.03 from a fade that
 * starts at 1.0 once per 30 Hz tick and destroys the unit at zero
 * (legacy:236366-236372), which is 34 ticks. Our simulation runs at
 * 60 Hz, so the same wall time is 68. */
#define UNIT_MAGIC_DEATH_TICKS 68

/* One order queued behind the order in hand, or a formation move's part
 * in hand. kind is a UNIT_LEG_*. For a move, group names the formation,
 * which every unit given the same move shares, and with paced set a unit
 * walks no faster than the slowest of its group still walking that move.
 * With face set it turns to heading on arrival, in 65536ths of a turn, as
 * Units_HeadingFromTurn reads it. target is the stable id of the unit the
 * order names, and a build carries its def and quarter turns, and with
 * endless set summons the def there without end. */
typedef struct UnitMoveLeg {
    int32_t  x, y;
    uint32_t group;
    uint16_t heading;
    uint8_t  face;
    uint8_t  paced;
    uint8_t  kind;
    uint8_t  facing;
    int16_t  def;
    uint32_t target;
    uint8_t  endless;
} UnitMoveLeg;
/* Our own bound. The original keeps a unit's orders in a list with
 * none (legacy:181640-181660), so a patrol route can be long. */
#define UNIT_MOVE_LEGS_MAX 32

/* UnitMoveLeg.kind, the orders Shift queues (manual section IV). */
#define UNIT_LEG_MOVE          0
#define UNIT_LEG_ATTACK        1   /* target */
#define UNIT_LEG_ATTACK_GROUND 2   /* x, y */
#define UNIT_LEG_PATROL        3   /* x, y */
#define UNIT_LEG_GUARD         4   /* target */
#define UNIT_LEG_REPAIR        5   /* target: heal it, or finish its frame */
#define UNIT_LEG_RECLAIM       6   /* target */
#define UNIT_LEG_SWEEP         7   /* x, y, and target as the sweep takes it */
#define UNIT_LEG_RAISE         8   /* x, y */
#define UNIT_LEG_CAPTURE       9   /* target */
#define UNIT_LEG_UNLOAD       10   /* x, y */
#define UNIT_LEG_BUILD        11   /* def at x, y, turned facing */
#define UNIT_LEG_SPECIAL      12   /* the special weapon at target, or x, y */
/* A sweep over a box centred on x, y, heading its half size in cells,
 * across << 8 | down. target is UNIT_LEG_AREA_LAST | the cell of the last
 * thing it went for, x << 12 | y, or 0. For a body in the sea, which can
 * share its cell, it is UNIT_LEG_AREA_SEA | the low 30 bits of the stable
 * id of the unit that left it. */
#define UNIT_LEG_SWEEP_AREA   13
#define UNIT_LEG_KINDS        14
#define UNIT_LEG_AREA_LAST    0x80000000u
#define UNIT_LEG_AREA_SEA     0x40000000u
/* A pickup, as Units_OrdersOf reports one. Pickups keep a queue of their
 * own, so no leg holds one. */
#define UNIT_LEG_LOAD         14

/* Unit.rally_set: where a factory's products go and how. */
#define UNIT_RALLY_NONE   0
#define UNIT_RALLY_MOVE   1
#define UNIT_RALLY_PATROL 2

/* Unit.attack_explicit. */
#define UNIT_ATTACK_ORDER 1
#define UNIT_ATTACK_HELD  2
/* The computer's engage: an order, on the leash of a fight it took itself. */
#define UNIT_ATTACK_FIGHT 3

/* Unit.post_set: a fight the unit took on for itself, which it walks
 * back from to (post_x, post_y), or a patrolling builder's repair, after
 * which its patrol goes on to (post_x, post_y). */
#define UNIT_POST_NONE  0
#define UNIT_POST_FIGHT 1
#define UNIT_POST_WORK  2

/* Unit.air_mode: an airborne flyer stepping out of a crowd, making for a
 * clear spot to land on, or circling while it finds none. */
#define UNIT_AIR_NONE    0
#define UNIT_AIR_STEP    1
#define UNIT_AIR_SPOT    2
#define UNIT_AIR_CIRCLE  3
/* Stopped while still fast, a flyer flies on toward a point 32 px ahead
 * until it holds no more than a tenth of its speed, then looks for
 * ground (legacy:24276-24295). */
#define UNIT_AIR_GLIDE   4
/* A landing spot or circle point reached: the next look tests the ground
 * under it straight away, with no glide (legacy:24296-24382). */
#define UNIT_AIR_LOOK    5

/* Set in Unit.air_band once a flyer's move has given its point up for
 * its ring, which the low bits give in 16 px (M-017). */
#define UNIT_AIR_BAND_RING 0x80u

/* Unit.hover_state, the hover attack's stages (legacy:30164-30449):
 * closing to within its distance plus 160 px, a point to pick next
 * frame, holding it until a look, a random bearing to pick next frame,
 * and flying round to that bearing's point. */
#define UNIT_HOVER_NONE   0
#define UNIT_HOVER_CLOSE  1
#define UNIT_HOVER_PICK   2
#define UNIT_HOVER_WAIT   3
#define UNIT_HOVER_RANDOM 4
#define UNIT_HOVER_ROUND  5
/* The attack run of a flyer without hoverattack, in the same field
 * (legacy:28491-29118): flying at its target, on past it, and off to
 * one side before it comes round again. */
#define UNIT_RUN_IN       6
#define UNIT_RUN_PAST     7
#define UNIT_RUN_TURN     8
/* Unit.hover_events: a shot fired, a shot landed that did not hurt the
 * other side more than twice its own, the point reached, closing from
 * further than its distance plus 160 px, the weapons set on the target,
 * and the point still to reach. */
#define UNIT_HOVER_EV_FIRED   0x01u
#define UNIT_HOVER_EV_LANDED  0x02u
#define UNIT_HOVER_EV_ARRIVED 0x04u
#define UNIT_HOVER_FAR        0x20u
#define UNIT_HOVER_ARMED      0x40u
#define UNIT_HOVER_GOING      0x80u

/* Unit.face_mode: no heading asked for, one to take on arrival, or one
 * reached and held until the next order. */
#define UNIT_FACE_NONE    0
#define UNIT_FACE_ARRIVE  1
#define UNIT_FACE_HOLD    2

typedef struct Unit {
    uint32_t   stable_id;   /* deterministic replay/network identity */
    int32_t    world_x;     /* pixel position, top-left of footprint */
    int32_t    world_y;
    float      heading;     /* radians, 0 = facing north, turning east */
    float      pitch, roll; /* model tilt, radians, 0 = upright      */
    int32_t    velocity;    /* current speed in COB units/sec; 0 = stationary */
    int32_t    health;      /* current HP (Sprint 1 placeholder — Phase G refines) */
    int32_t    max_health;
    int32_t    cmd_x, cmd_y;/* command target world coords (when MOVE/ATTACK) */
    int32_t    patrol_x, patrol_y; /* patrol return point */
    int16_t    target;      /* target unit slot index, or -1 if none */
    int16_t    cmd_kind;    /* UNIT_CMD_* */
    int16_t    attack_cooldown; /* ticks until next attack swing      */
    uint16_t   def_idx;     /* index into the UnitDef registry       */
    uint8_t    player_id;   /* 1..TAK_MAX_PLAYERS                    */
    uint8_t    team_color_idx;/* 0..11, indexes Units_GetTeamColorRGBA */
    uint8_t    alive;       /* UNIT_ALIVE_* lifecycle state          */
    uint8_t    aggro_mode;  /* UNIT_AGGRO_* (default: OFFENSIVE)     */
    uint8_t    weapon_slot; /* 0..2 — which UnitWeapon fires (legacy
                              * Minimap_SetMode mode) */
    int32_t    experience_pts; /* accumulated XP for veteran ranks    */
    uint16_t   kills;          /* enemies this unit killed (legacy unit+0xfe) */
    /* When cmd_kind == UNIT_CMD_BUILD: handle of the building this
     * unit is constructing. The builder walks to (cmd_x, cmd_y) and
     * adds delta-HP to the target each tick until it reaches max.
     * -1 when not building. */
    int16_t    build_target;
    /* UNIT_CMD_RECLAIM with target < 0: the map feature being cleared,
     * held as its tile so the world feature array stays free to
     * compact when something else is removed. -1 when not reclaiming a
     * feature. */
    int16_t    reclaim_tile_x, reclaim_tile_y;
    float      reclaim_accum;   /* fractional feature HP removed */
    /* When that feature is a body in the sea, the stable id of the unit
     * that left it (MapFeature.sea_from), else 0. Also a raise's. */
    uint32_t   reclaim_sea;
    /* What the death script asked to leave behind, read back from
     * Killed's out-param the moment the unit dies: 0 nothing, 1 the
     * def's corpse, 2 the wreck that corpse decays to (legacy:227142,
     * 227165). Consumed when the death finishes. */
    uint8_t    corpse_type;
    /* UNIT_CMD_RESURRECT: 0 brings back the unit the corpse came from,
     * 1 animates the def's animatetype out of the feature
     * (legacy:12988-12997). raise_left is the work still owed in the
     * original's 16.16 frame units, 0 before the first work tick
     * (legacy:13076-13078). */
    uint8_t    raise_mode;
    int32_t    raise_left;
    int16_t    carried_by;  /* transport handle when TRANSPORTED, else -1 */
    int16_t    cargo_count; /* number of units carried by this transport */
    int16_t    cargo_size_used; /* sum of transported_size/transportsize */
    /* Transport state (docs/notes/2026-09-11-transport-load-unload.md):
     * pickups and the boarding hold (legacy:14365-14482), the drop
     * (legacy:14487-14649), carry_seq so the last aboard leaves first. */
#define UNIT_LOAD_QUEUE_MAX 32
    int16_t    load_queue[UNIT_LOAD_QUEUE_MAX];
    uint8_t    load_queue_len;
    uint8_t    xfer_ticks;
    int16_t    xfer_cargo;
    uint8_t    xfer_wait;
    uint8_t    unload_stage;
    uint8_t    unload_delay;
    uint8_t    unload_hold;
    uint8_t    unload_tries;
    uint8_t    unload_rests;
    uint8_t    unload_approach;
    uint16_t   carry_seq;
    uint16_t   carry_next;
    int32_t    unload_gx, unload_gy;
    /* Building under construction: 1 while health < max_health and
     * a builder is feeding it; lets render code show construction
     * scaffolding/dust without confusing it with battle damage. */
    uint8_t    under_construction;
    /* A building's quarter turns clockwise from how the original
     * places it, 0 to 3. Always 0 for a mobile unit. */
    uint8_t    facing;
    /* COB SET-VALUE port state written by unit scripts (0x10082000)
     * and read back by GET ports 1 / 5 / 18. */
    uint8_t    cob_activation;    /* port 1  ACTIVATION    */
    uint8_t    cob_build_stance;  /* port 5  INBUILDSTANCE */
    uint8_t    cob_yard_open;     /* port 18 YARD_OPEN     */
    uint8_t    cob_bugger_off;    /* port 19 BUGGER_OFF    */
    /* Death ports. A Dying script ends on one of two SET-UNIT-VALUEs.
     * Port 31 raises the whiteout and starts the fade at full
     * (legacy:223406-223410), port 26 just says the death is over
     * (legacy:223401-223403). The fade is a tick countdown, not a
     * float, because simulation state has to stay integer for
     * lockstep. */
    uint8_t    magic_death;       /* port 31 MAGIC_DEATH   */
    uint8_t    death_finished;    /* port 26 FINISHED_DYING */
    uint8_t    magic_death_fade;  /* ticks of whiteout left */
    /* The death weapon a dying unit bursts with when its death ends,
     * 1 + its index in death_weapons, 0 for none (legacy:227346-227349). */
    uint8_t    death_blast;
    /* Flight. A flyer takes off when it gets something to do and lands
     * when it goes idle (legacy:24117, legacy:24302). flight_alt is the
     * height above the ground it is drawn and hit at; sfx_occupy is the
     * last setSFXoccupy state sent (legacy:185079-185112). */
    float      flight_alt;
    uint8_t    flying;
    uint8_t    sfx_occupy;
    /* Air traffic (legacy:236083-236120, legacy:32733-32880,
     * legacy:24297-24399). air_crowd is the crowd score, air_mode a
     * UNIT_AIR_* leg flown to (air_x, air_y) until within air_reach px,
     * and air_circles counts the circles flown round (air_ox, air_oy) at
     * bearing air_bearing while no landing spot is clear. air_band's
     * low bits are the ring a move falls back to, in 16 px: rand(5) + 5,
     * or 1 for a product off its factory, which draws none. 0 is not yet
     * drawn, and UNIT_AIR_BAND_RING is set once the move has given its
     * point up for the ring (M-017). On a patrol it is the draw of the
     * point the leg makes for, 1 to 127, and every order clears it.
     * air_hold is the frames before the move may end or, once it has,
     * before the flyer may land. course is the way it travels, 65536ths
     * of a turn, which its heading turns onto and need not match
     * (flyer_seek). air_floor is the floor it last flew over plus 1, 0
     * when down, so it keeps its height where the floor steps (D-060). */
    int8_t     air_crowd;
    uint8_t    air_mode;
    uint8_t    air_band;
    uint8_t    air_hold;
    uint8_t    air_floor;
    uint16_t   course;
    uint8_t    air_reach;
    uint8_t    air_circles;
    uint16_t   air_bearing;
    int32_t    air_x, air_y;
    int32_t    air_ox, air_oy;
    /* Hover attack (legacy:30139-30705): hover_state a UNIT_HOVER_*
     * stage, hover_wait the frames before it looks again, hover_steps
     * the step outs this attack, hover_events the UNIT_HOVER_EV_* bits
     * raised since it last looked, and (hover_x, hover_y) its point on
     * the map, which stays where it was picked. An attack run keeps its
     * UNIT_RUN_* stage, its passes in hover_steps and its leg's reach
     * draw in hover_events. */
    uint8_t    hover_state;
    uint8_t    hover_wait;
    uint8_t    hover_steps;
    uint8_t    hover_events;
    int32_t    hover_x, hover_y;
    /* Ticks left before a self destruct ends the unit, 0 for none. It
     * counts down beside whatever orders the unit holds. */
    uint16_t   selfd_ticks;
    /* The cloak: wanted by its player's order, hidden now, and the ticks
     * before it may hide again (legacy:8700-8736, legacy:9757-9779). */
    uint8_t    cloak_want;
    uint8_t    cloaked;
    uint16_t   cloak_wait;
    /* Ticks a paralyzer still holds the unit, 0 when it is free
     * (legacy:9564-9599). */
    uint16_t   paralyzed_ticks;
    /* The last enemy unit that hit this one, by stable id, 0 for none,
     * and the engine tick of that hit, for its guards to answer. */
    uint32_t   hit_by;
    uint32_t   hit_tick;
    /* An attack order, not a target it took itself: UNIT_ATTACK_ORDER,
     * UNIT_ATTACK_HELD for a mission script's, which D-025 never lets go,
     * or UNIT_ATTACK_FIGHT for the computer's engage. */
    uint8_t    attack_explicit;
    /* D-025: shots in a row at target blocked_id that stopped short of
     * it, with the walk they sent the unit on packed above them (CHASE_*
     * in units.c), and the target passed over until sim tick skip_until,
     * while this unit stays by (skip_x, skip_y) and the target by
     * (skip_tx, skip_ty). */
    uint8_t    blocked_shots;
    uint32_t   blocked_id;
    uint32_t   skip_id;
    uint32_t   skip_until;
    int32_t    skip_x, skip_y, skip_tx, skip_ty;
    /* Where a builder walks to reach its site: fixed on its side of the
     * site when the order is given, so the route has one goal. */
    int32_t    build_gx, build_gy;
    /* A walking builder's summons without end (legacy:150077-150084,
     * 12272-12315), read only with UNIT_CMD_BUILD: build_def goes up
     * again at cmd_x, cmd_y once each is done, build_wait ticks on, and
     * build_tries counts the looks while a unit still stands there. */
    uint8_t    build_endless;
    uint8_t    build_tries;
    uint8_t    build_wait;
    int16_t    build_def;
    /* A build order on its way: no frame yet. build_def goes up at cmd_x,
     * cmd_y turned to build_facing once the builder is there and no unit
     * stands on the site, looked for as build_endless's next is
     * (legacy:12063-12147). */
    uint8_t    build_held;
    uint8_t    build_facing;
    /* Ticks left in the attack handler's wait, after which a fight it
     * took on for itself looks again (legacy:11485-11509). 0 when not
     * waiting. */
    uint8_t    research_wait;
    /* On a move order, the stable id of what its weapons took for
     * themselves on the way, 0 for none. The walk never turns for it
     * (legacy:10354-10356, legacy:19247-19285). */
    uint32_t   pass_id;
    /* On a unit that fires every weapon, what each weapon but the one in
     * hand took for itself, by stable id, 0 for none (legacy:19247-19285,
     * legacy:233882-233896). */
    uint32_t   slot_id[3];
    /* UNIT_POST_*: where a fight it took on for itself began and how far
     * from there it follows, 0 for no limit (legacy:181900-181947), or
     * the point a patrol interrupted for repairs goes on to. */
    uint8_t    post_set;
    uint16_t   post_leash;
    int32_t    post_x, post_y;
    /* A caster's own mana: a value and its cap (legacy unit+0xd8),
     * filled by manarechargerate per frame and spent per shot. */
    float      mana;
    float      mana_max;
    /* Occupancy bookkeeping: occ_on once the footprint is stamped,
     * occ_pending while an imprint yielded a cell and must retry
     * (legacy:217994-218006). gate_scan_cd staggers the gate
     * proximity scan; gate_hold keeps a manual open/close order from
     * being undone by the next scan. */
    uint8_t    occ_on;
    uint8_t    occ_pending;
    int16_t    gate_scan_cd;
    int16_t    gate_hold;
    /* Top-left occupancy tile of the footprint currently stamped for a
     * mobile unit; lets the per-tick update early-out when it has not
     * changed cell (legacy:217933-217971 re-imprints on every move). */
    int16_t    occ_tx;
    int16_t    occ_ty;
    /* Move-class footprint in tiles, resolved once at spawn: the step
     * test runs per probe and must not re-search the move-class table. */
    uint8_t    occ_fx;
    uint8_t    occ_fz;
    float      build_hp_accum;  /* fractional construction HP fed by builders */
    /* Free self repair carry, one byte of 1/256 hit points. Kept apart
     * from the builders' accumulator above, which build and repair own
     * between them (legacy:39571-39574). */
    uint8_t    heal_frac_256;
    /* What the unit deals and takes, in percent of the weapon's figure,
     * 100 each unless a mission's script says otherwise
     * (legacy:178579-178588). */
    uint16_t   attack_pct;
    uint16_t   armor_pct;
    /* Presentation only, outside the hash and the save: the seed of
     * the next build sparkle's place on the ring. */
    uint16_t   build_fx_seq;
    /* Ticks since a builder last fed this nanoframe. Past a 10s grace
     * an abandoned frame decays at half build rate, refunding mana
     * proportionally (legacy :9629-9657 + :39510-39524). */
    int16_t    nano_idle_ticks;
    /* The closest this builder has stood to the frame it is
     * building, in pixels, 0 before the first reading. A builder
     * still beating it is on its way and holds the site. */
    int16_t    build_near_best;
    /* Sub-pixel movement accumulator: per-tick movement is often
     * less than one pixel, so we keep a float remainder and only
     * advance integer world_x/y when it crosses 1.0. */
    float      subpixel_x, subpixel_y;
    /* Current speed in pixels/tick for the bang-bang movement law
     * (accelerates toward max, brakes inside stopping distance). */
    float      cur_speed_ppt;
    int32_t    path_goal_x, path_goal_y;
    uint8_t    path_len;
    uint8_t    path_index;
    uint8_t    path_failed;
    uint8_t    path_pending;    /* A* deferred by the per-tick budget */
    uint8_t    path_wait;       /* ticks waiting for that plan */
    uint8_t    blocked_ticks;   /* consecutive terrain-blocked steps */
    int16_t    wp_stall;        /* ticks without closing on the waypoint */
    int32_t    wp_best_d2;      /* closest approach to it so far */
    /* Cooldown between exhausted-path replans — a crowd parked on a
     * shared goal must not re-run A* per unit per tick. */
    int16_t    path_replan_cd;
    /* Bumped whenever the route is dropped or planned again, so state
     * summed from one plan is never used against another. */
    uint16_t   route_serial;
    /* Issue #60 stall recovery. Progress is ground CLOSED on the goal,
     * never ground covered, which is why a dropped route cannot reset
     * it the way blocked_ticks and wp_stall are reset: those measure a
     * route, and the unit that cannot move is usually the one without
     * one. With a route the measure is the way left to walk along it,
     * and with none the straight line to the order point. Each keeps
     * the least it has ever been (best) and the least it had been
     * when the ladder last started over (mark), so ground closed for
     * the first time starts the ladder over and ground paced over
     * again does not. stall_px/py is where the unit stood last tick
     * and stall_route_left the way left to walk then, 0x7fffffff when
     * it had no route. stall_order is the order point the ladder is
     * climbing against, so a fresh order starts it over. */
    int32_t    stall_px, stall_py;
    int32_t    stall_route_left;
    int32_t    stall_route_best, stall_route_mark;
    int32_t    stall_line_best, stall_line_mark;
    /* The way left to walk is wanted every tick and all but its first
     * leg only changes when a waypoint is passed or a plan replaced.
     * stall_tail is that sum, from the waypoint being walked to the
     * goal, and the serial and index are the plan and waypoint it was
     * summed for. Index 0xff is no sum yet: a route never has that
     * many waypoints. */
    int32_t    stall_tail;
    uint16_t   stall_tail_serial;
    uint8_t    stall_tail_index;
    int32_t    stall_order_x, stall_order_y;
    int16_t    stall_ticks;
    uint8_t    stall_esc;       /* rungs of the ladder taken so far */
    /* Route following state (legacy mover, legacy:183376-183801).
     * route_seg is the start of the segment being walked, the point
     * before path_x[path_index]. route_check_cd counts down to the next
     * waypoint check. route_flags holds the UNIT_ROUTE_* bits. */
    int32_t    route_seg_x, route_seg_y;
    int16_t    route_check_cd;
    uint8_t    route_flags;
    /* Standing-still bookkeeping for the planning obstacle flag
     * (TAK_OCC_PARKED): ticks on the same cells, and whether the
     * footprint is currently tagged. */
    uint8_t    occ_parked;
    uint16_t   still_ticks;
    int32_t    path_x[UNIT_PATH_MAX_WAYPOINTS];
    int32_t    path_y[UNIT_PATH_MAX_WAYPOINTS];
    /* Where this unit's fog reveal was last worked out from, and the
     * sight it was worked out for. src/game/fog.c recomputes the
     * revealed cells only once a unit has moved 16 px from here, and
     * re-stamps the same cells until then, so the ground a unit lights
     * up is a function of this anchor rather than of where it stands.
     * That makes the anchor simulation state: without it a load would
     * light up a slightly different patch of ground than the battle it
     * restored. fog_lit is 0 before the first reveal. */
    int32_t    fog_x, fog_y;
    int16_t    fog_sight;
    uint8_t    fog_lit;
    /* Animation state machine — see UnitAnimState above. */
    uint8_t    anim_state;
    int8_t     walk_thread_slot;     /* -1 if no walk thread active */
    int8_t     killed_thread_slot;   /* -1 if no Killed thread active */
    int8_t     build_thread_slot;    /* -1 if no StartBuilding thread active */
    /* Cached values legacy compares against before invoking MoveRate
     * and TurnDirection, so each fires only on a change
     * (legacy:184448, legacy:183171). */
    int8_t     move_rate_tier;
    int8_t     turn_dir_sign;
    /* Engine-driven entry-point invocations, counted so the guard
     * tests can assert legacy's once-per-edge contract. */
    uint16_t   script_ev[UNIT_SCRIPT_EV_COUNT];
    /* Per-weapon runtime state. weapons.num_weapons in UnitDef tells
     * how many slots are populated; trailing slots are unused. */
    UnitWeaponState weapon_state[3];
    /* Factory production queue, runs of one def in the order they were
     * clicked, as the original keeps them (legacy:181790-181866). A run
     * is prod_more[i] units beyond the first, or never ends with
     * UNIT_PROD_ENDLESS. The product in hand is build_target. */
#define UNIT_PROD_QUEUE_MAX 32
#define UNIT_PROD_ENDLESS   0xFFFFu
#define UNIT_PROD_RUN_MAX   9999
    int16_t    prod_queue[UNIT_PROD_QUEUE_MAX];
    uint8_t    prod_queue_len;
    /* Rally point (manual: select the structure and click Move —
     * units emerging rally to that point). UNIT_RALLY_*, and the
     * factory's legs are the standing orders behind it. */
    uint8_t    rally_set;
    int32_t    rally_x, rally_y;
    uint16_t   prod_more[UNIT_PROD_QUEUE_MAX];
    /* Ticks before an idle factory tries its queue again. */
    uint8_t    prod_wait;

    /* A formation move's extras for the order in hand, and the moves a
     * queued formation left behind it, taken in turn when the unit has
     * no order. Any new order that is not queued forgets them. */
    uint32_t   move_group;      /* the formation walking now, 0 for none */
    uint8_t    move_paced;      /* keeps to its group's slowest */
    uint16_t   face_heading;    /* 65536ths of a turn */
    uint8_t    face_mode;       /* UNIT_FACE_* */
    uint8_t    leg_count;
    UnitMoveLeg legs[UNIT_MOVE_LEGS_MAX];

    /* COB engine — heap-allocated per unit. Owns the per-piece state
     * the renderer reads each frame. NULL if the unit's def has no
     * cob_script. Allocated on Spawn, freed on death/clear. */
    CobEngine *cob;

    /* What the auras round it scale its attack and its armour by this
     * tick. Worked out afresh before any hit lands, so neither saved
     * nor hashed. */
    float      aura_attack, aura_armor;
} Unit;

/* ── UnitDef registry (static, per-world) ─────────────────────────── */

/* Walk every .fbi under units, parse each into a UnitDef, store in the global
 * registry. Replaces any previous registry (safe to call per-world).
 * Returns number of defs loaded (>= 0), or -1 on allocation failure. */
int               Units_LoadDefs(void);
/* The same with the battle's balance: crusades_balance reads each unit
 * from unitscb/ where the Crusades set has it (legacy:162511-162515). */
int               Units_LoadDefsFor(int crusades_balance);

/* Tear down the registry and free all defs. Called from World_End.
 * Safe to call when no registry is loaded. */
void              Units_FreeDefs(void);

/* Lookup by unitname (case-insensitive). Returns -1 if not found.
 * The index is stable for the lifetime of the registry. */
int               Units_FindDefByName(const char *unitname);

/* Find the faction's monarch UnitDef. side_prefix is the ALL-CAPS
 * faction tag as it appears in the FBI's `category` field —
 * "ARA" / "VER" / "TAR" / "ZON". Returns -1 if no monarch def is
 * registered for that faction. */
int               Units_FindMonarchDef(const char *side_prefix);

/* Read-only accessor; returns NULL on out-of-range index. */
const UnitDef    *Units_GetDef(int idx);

int               Units_GetDefCount(void);

/* ── Active unit array (per-world) ──────────────────────────────── */

/* Reset the active unit array to empty. Call once per map load. */
void              Units_ClearInstances(void);

/* The anchor src/game/fog.c works a unit's reveal out from, handed
 * back in *out_x and *out_y. Re-anchors on the unit's current
 * position first when it has moved 16 px from the old anchor or its
 * sight has changed, which is the same rule the reveal cache used to
 * apply to itself. The anchor lives on the unit because the ground a
 * unit lights up follows it rather than the unit's exact position, so
 * it is state a save has to carry. */
void              Units_FogAnchor(int handle, int sight,
                                  int32_t *out_x, int32_t *out_y);
/* What sight reads of a unit, in 16.16: the height it stands at (the
 * ground, the sea's surface for a floater, its altitude for a flyer) and
 * its model's top over that, the original's type height
 * (legacy:163410, legacy:270822-270856). src/game/fog.c makes the eye. */
void              Units_FogBody(int handle, int32_t *out_y16, int32_t *out_top16);

/* ── Restoring a battle from a save ──────────────────────────────
 *
 * Every handle the simulation holds is a slot index. A slot is reused
 * once its unit dies, but a unit never moves slot and nothing is ever
 * compacted down, so putting slot i back in slot i keeps Unit.target,
 * build_target, carried_by, load_queue, xfer_cargo, Projectile.target
 * and Projectile.shooter all valid with no remap pass. A restore that
 * skipped a dead slot would break every one of them, so the
 * tombstones are written and read like any other slot.
 *
 * The order is Units_LoadBegin, then per slot fill the record handed
 * back by Units_LoadSlot and call Units_LoadAttachScript, then
 * Units_LoadProjectiles, then Units_LoadFinish. */

/* The id the next spawn will take. A save carries it so ids stay
 * unique after a load rather than restarting from one. */
uint32_t          Units_NextStableId(void);
/* The engine's own tick count, which paces self healing. It runs on
 * after a battle ends, so it is saved rather than worked out. */
uint32_t          Units_SimTick(void);
void              Units_SetSimTick(uint32_t tick);
/* The game clock in the original's 30 Hz frames, which pictures play
 * by: half the tick. */
uint32_t          Units_ViewFrame(void);
/* Set every player's mana cap and income from the finished units they
 * hold, as the original does each frame (legacy:235842-235974). */
struct GameWorld;
void              Units_RecomputeEconomy(struct GameWorld *world);

/* Clear the battle and claim `slot_count` slots, all zeroed. Returns
 * 0, or -1 when the count is out of range. */
int               Units_LoadBegin(int slot_count, uint32_t next_stable_id);

/* Slot `i` for the caller to fill. NULL when out of range. */
Unit             *Units_LoadSlot(int i);

/* Allocate slot i's COB engine and bind it to its def's script and
 * the mesh's node names, without running Create: the saved threads
 * are the script mid execution and re-running Create would replay its
 * side effects on top of them. Returns the piece count, 0 when the
 * def carries no script or no mesh, -1 on failure. */
int               Units_LoadAttachScript(int i);

/* Recount a restored engine's live threads. The count is derived, so
 * it is not in the file. */
void              Units_LoadSyncThreadCount(int i);

/* Claim `count` projectile slots, all zeroed, and hand back the pool.
 * NULL when the count is out of range. */
Projectile       *Units_LoadProjectiles(int count);

/* Close the restore: rebuild the unit spatial grid and invalidate the
 * clearance cache. The occupancy layer is not rebuilt here, because it
 * comes out of the file: a cell two footprints both cover is held by
 * whichever claimed it first, which is history and not a function of
 * where everyone stands now. */
void              Units_LoadFinish(void);

/* Spawn one unit at the given world coords, owned by player_id.
 * team_color_idx (0..11) picks which entry of the team-color palette
 * tints flagged vertices at render time. Returns a unit handle
 * (index >= 0) on success, -1 if the array is full or def_idx is
 * invalid. */
int               Units_Spawn(int def_idx, int player_id, int team_color_idx,
                               int32_t world_x, int32_t world_y);

/* Units_Spawn exempt from the seat's unit limit, for the units a
 * mission places at its start. The type's totalallowed still holds,
 * as every placement goes through the original's create
 * (legacy:226875-226888). */
int               Units_SpawnUncapped(int def_idx, int player_id,
                                      int team_color_idx,
                                      int32_t world_x, int32_t world_y);

/* The seat's unit limit: the mission's maxunits, else the lobby's. */
int               Units_SeatUnitCap(void);

/* Whether the seat owns totalallowed of the type already. */
int               Units_TypeCapReached(int player_id, int def_idx);

/* Times Units_Spawn refused, for any cap, a barred type or an exhausted
 * slot pool, for the probes and the tests that watch it. */
uint32_t          Units_DebugSpawnFailures(void);

/* Render a one-shot translucent "ghost" of a building at the given
 * world coords — used by the placement cursor to preview what the
 * player is about to build. Tinted green when valid, red when the
 * site is blocked, and untinted for UNITS_GHOST_QUEUED, a building a
 * builder has queued. alpha255 = peak opacity (e.g. 128 for ~50%). */
#define UNITS_GHOST_QUEUED 2
/* The most queued ghosts one frame draws, and the new previews they may
 * settle in it. A settle runs Create for up to 600 script ticks, so a
 * ghost past the budget is drawn on a later frame. */
#define UNITS_GHOSTS_QUEUED_MAX        64
#define UNITS_GHOST_SETTLES_PER_FRAME  2
/* Start a frame's queued ghosts with a fresh settle budget. */
void              Units_GhostFrameBegin(void);
/* Test hook: previews settled since start up. */
uint32_t          Units_DebugGhostSettles(void);
struct GameWorld;
struct TAK_Platform;
void              Units_RenderBuildGhost(struct TAK_Platform *plat,
                                          const struct GameWorld *world,
                                          int def_idx, int color_idx,
                                          int32_t world_x, int32_t world_y,
                                          uint8_t alpha255, int valid);
void              Units_RenderBuildGhostFacing(struct TAK_Platform *plat,
                                                const struct GameWorld *world,
                                                int def_idx, int color_idx,
                                                int32_t world_x, int32_t world_y,
                                                uint8_t alpha255, int valid,
                                                int facing);
/* The same at (world_x, world_y) as given, unsnapped: the armed cursor's. */
void              Units_RenderBuildGhostFree(struct TAK_Platform *plat,
                                              const struct GameWorld *world,
                                              int def_idx, int color_idx,
                                              int32_t world_x, int32_t world_y,
                                              uint8_t alpha255, int valid,
                                              int facing);

/* ── Read only accessors for a second view ───────────────────────────
 *
 * The 3D view draws the same baked models the classic view draws and
 * poses them from the same COB piece state. These hand that data out
 * without the view reaching into this file. None of it is simulation
 * state and nothing here writes any. */

/* Bake a model by object name (objects3d/<name>.3do) for a team colour,
 * with the world's palette for its flat colours. The caller owns the
 * result and frees it with Units_FreeBakedMesh. NULL when the model is
 * missing. */
UnitMesh         *Units_BakeObjectMesh(const char *object_name, int color_idx);
/* The same with every face painted with one texture, a statue's. */
UnitMesh         *Units_BakeObjectMeshPainted(const char *object_name,
                                              int color_idx, const char *paint);
void              Units_FreeBakedMesh(UnitMesh *m);
/* The texture a stone or ice statue is painted with, NULL for any
 * other feature. */
struct FeatureDef;
const char       *Units_FeaturePaint(const struct FeatureDef *fd);

/* Compose every node's transform for a mesh from a unit's piece state,
 * or from rest when pieces is NULL. out holds m->node_count entries.
 * hide_alt_pieces hides the *_off and *_dead alternates at rest the
 * way a live unit's Create does, and a corpse passes 0. */
void              Units_ComposeNodeXforms(const UnitMesh *m,
                                          const CobPiece *pieces,
                                          UnitNodeXform *out,
                                          int hide_alt_pieces);

/* A unit being built draws as an Intangible Mass over its body, at an
 * alpha that rises to 255 at half built and falls to 0 at done
 * (legacy:197480-197489). 0 for a unit not being built. */
int               Units_IntangibleMassAlpha(const Unit *u);
/* Its body draws only once more than half is built (legacy:197474). */
int               Units_NanoframeBodyShown(const Unit *u);
/* The 128 colours a side's mass is filled from, entries 0x20 to 0x9f
 * of its sidedata buildpalette, RGBA with A in the high byte. NULL
 * when the side names none. */
const uint32_t   *Units_BuildPaletteRGBA(const char *side_prefix);

/* A map feature's sprite, decoded once a battle and cached: frame
 * `frame` of the def's sequence in RGBA, its size, and the hotspot the
 * classic view anchors on the feature's footprint centre. The pixels
 * last until Units_FreeDefs. Returns the frame count, 0 when the def
 * has no sprite or it failed to load. */
struct FeatureDef;
int               Units_FeatureSpriteFrame(const struct FeatureDef *fd,
                                           const uint32_t *palette, int frame,
                                           const uint32_t **out_pixels,
                                           int *out_w, int *out_h,
                                           int *out_off_x, int *out_off_y);

/* Backface culling toggle. On by default; off draws both sides of
 * every triangle (useful for diagnosing whether TAK's models use
 * the opposite winding convention). */
int               Units_GetBackfaceCullOn(void);
void              Units_SetBackfaceCullOn(int on);
int               Units_GetBackfaceCullInvert(void);
void              Units_SetBackfaceCullInvert(int v);

/* Rotate every alive unit's heading by `delta_rad` radians. Used by
 * the debug panel's heading +/- buttons so you can see the front and
 * sides of the model. */
void              Units_DebugRotateAll(float delta_rad);

/* Set one unit's heading (radians, 0 = facing north). No-op if `handle`
 * is out of range or the slot is not alive. */
void              Units_SetHeading(int handle, float heading);

/* Apply a mission-authored starting health percentage after spawn.
 * pct is clamped to 0..100; units with a positive max health stay at
 * least 1 HP so scenario placement cannot create an immediately empty
 * live slot by accident. */
void              Units_SetHealthPercent(int handle, int pct);

/* Phase D M3 debug: rotate the head piece of every alive unit by
 * delta_units (in COB fixed-point: 65536 = 2π). Used by ingame
 * hotkey 'H' to verify per-piece transforms work. Falls back to no-op
 * if the unit's mesh has no node named "Head". */
void              Units_DebugRotateHead(int32_t delta_units);

/* Phase D M5 debug: invoke a named script (e.g. "walk") on every
 * alive unit. Each call spawns a fresh thread on the unit's COB
 * engine — multiple invocations stack until thread slots fill (16).
 * Returns the number of threads successfully started across all
 * units. */
int               Units_DebugInvokeScript(const char *script_name);

/* Phase D M5b debug: nudge every alive unit's velocity by delta
 * (units/sec). MoveWatcher and walk scripts poll this via
 * GET-UNIT-VALUE, so a non-zero velocity can drive walk animation. */
void              Units_DebugBumpVelocity(int32_t delta);

/* Phase D M6 debug: invoke Killed on the first alive unit. The
 * script's "Killed" thread runs (typically explodes pieces, plays
 * death sfx); when its threads finish the unit is despawned by
 * Units_TickEngines. */
int               Units_DebugKillFirst(void);
int               Units_DebugKillHandle(int handle);
/* Run a script's EXPLODE of model piece `piece` with type word `how`
 * for the unit. For tests. */
void              Units_DebugExplode(int handle, int piece, int32_t how);
/* How many thrown pieces are in the air, and the first one's height and x. */
int               Units_DebugThrownPieces(int *out_height, int *out_x);
/* How many bodies lie unplaced in the sea, and the first one's ticks
 * going down. */
int               Units_DebugSinkingBodies(int *out_age);
/* The drawn heights and alphas of up to `most` of them, in list order.
 * out_alpha may be NULL. */
int               Units_DebugSinkingHeights(int *out_height, int *out_alpha, int most);
/* Test hook: the same death by a blow of a weapon of this damagetype. */
int               Units_DebugKillHandleBy(int handle, const char *damage_type);
/* Test hook: take a unit out at once, as elimination does, script or
 * no script. */
int               Units_DebugRemove(int handle);
/* Set a standing unit down at (x, y) at once, for tests. */
int               Units_DebugPlace(int handle, int32_t x, int32_t y);
/* Whether (x, y) is inside the unit's selection quad as it stands. */
int               Units_DebugQuadHolds(int handle, int32_t x, int32_t y);
/* Corpse model meshes currently baked and cached. */
int               Units_DebugCorpseMeshCount(void);
/* A unit's sub-pixel movement offset, for tests. */
void              Units_DebugSubpixel(int handle, float *sx, float *sy);
/* Pieces a corpse model draws hidden, -1 when it has no model. */
int               Units_DebugCorpseHiddenPieces(int feat_idx);
int               Units_DebugCorpseDrawHeight(int instance_idx);
/* Remove every unit of a player at once, no death sequence, the way the
 * original clears a beaten player's army (legacy:227541-227580).
 * keep_handle (or -1) is left alone so a dying monarch can finish its
 * death script. */
void              Units_EliminatePlayer(int player_id, int keep_handle);
/* Test hook: set posture on any unit (PASSIVE also clears its target). */
void              Units_DebugSetAggro(int handle, int aggro_mode);

/* How high over the ground a unit is drawn: its altitude, over the sea
 * for a flyer (legacy:190499-190507), and a floater, wader or floating
 * building at its waterline (legacy:234287-234330, :218971-218975). */
float             Units_DrawnAlt(const struct GameWorld *w, const Unit *u);
/* The screen row a unit draws on over a flat map: its y lifted by half its
 * ground and altitude (legacy:197689). The radar places its blip there. */
int32_t           Units_DrawnY(const struct GameWorld *w, const Unit *u);
/* The height a building of def_idx stands at on (x, y): the ground, or
 * its waterline under the sea for one whose yard floats. */
float             Units_SiteHeight(const struct GameWorld *w, int def_idx,
                                   int32_t x, int32_t y);

/* How opaque a unit is drawn, 0..255: a ghost at half (legacy:197442-197457,
 * legacy:372436-372441), or 255. */
int               Units_DrawnAlpha(const Unit *u);
/* The roll a unit is drawn at: its own and a flyer's bank into its turn.
 * Drawing only. */
float             Units_DrawRoll(const Unit *u);

/* Test hook: the height a unit stands at for the simulation, its shots
 * and the shots aimed at it. -1 for a bad handle. */
float             Units_DebugStandHeight(int handle);

/* Test hook: what a unit's script reads from GET port `port`. */
int32_t           Units_DebugScriptPort(int handle, int port);

/* Test hook: 1 when the original's landing test would let this flyer
 * land with its footprint at (x, y), 0 when not, -1 for a bad handle. */
int               Units_DebugCanLandAt(int handle, int32_t x, int32_t y);

/* Test hook: how many times the engine has invoked one of the
 * once-per-edge entry points on this unit. -1 for a bad handle. */
int               Units_DebugScriptEventCount(int handle, UnitScriptEvent ev);
/* 1 when the renderer would skip this piece, 0 when it draws it,
 * -1 when the unit or the piece is not there. */
int               Units_DebugPieceHidden(int handle, const char *piece_name);
/* A piece's current script angle and offset on a live unit, and on
 * the placement preview of a kind. Return 1 when found. */
int               Units_DebugPieceState(int handle, const char *piece_name,
                                        int32_t out_rot[3], int32_t out_pos[3]);
int               Units_DebugGhostPieceState(int def_idx, int color_idx,
                                             const char *piece_name,
                                             int32_t out_rot[3], int32_t out_pos[3]);
/* Piece count of a live unit's script engine, and a copy of every
 * piece's angle and offset (three of each per piece). */
int               Units_DebugPieceCount(int handle);
int               Units_DebugSnapshotPieces(int handle, int32_t *out_rot,
                                            int32_t *out_pos, int cap);
/* 1 when the placement preview of this unit's kind holds the pose the
 * unit holds, 0 with the first difference in why, -1 if uncomparable.
 * Pieces that moved since the optional earlier sample are skipped. */
int               Units_DebugGhostMatchesUnit(int handle,
                                              const int32_t *rot_before,
                                              const int32_t *pos_before,
                                              char *why, size_t cap);
/* Set the veteran rank outright: experience becomes rank times the
 * kind's experiencepoints. */
void              Units_DebugSetVeteranLevel(int handle, int level);
/* The rank a map's script gives: half way into it, as the original's
 * setter puts it, and none for a noveteran kind (legacy:232954). */
void              Units_SetVeteranLevel(int handle, int level);
/* A map script's own hands on a unit: a death as from a lethal hit, a
 * heal held to full health, a hurt with no attacker, and its health
 * scaled by a percent that may take it past full. */
int               Units_ScriptKill(int handle);
int               Units_ScriptHeal(int handle, int amount);
int               Units_ScriptHarm(int handle, int amount);
void              Units_ScaleHealth(int handle, int pct);

/* Test hook: world heading (radians, 0 = north, +x = east at pi/2) that
 * a named mesh piece faces, its authored forward composed through the
 * unit's own heading. Lets a test assert a turret points at its target
 * instead of away from it. Returns 0 if the piece is not found. */
int               Units_DebugPieceWorldHeading(int handle,
                                               const char *piece_name,
                                               float *out_heading);

/* Test hook: where a named mesh piece sits relative to its unit, in
 * world px (x east, y up, z south): its origin and the mean of its own
 * vertices. Lets a test assert a gate door slides into its wall rather
 * than across the gateway. Returns 0 if the piece is not found. */
int               Units_DebugPieceWorldOffset(int handle,
                                              const char *piece_name,
                                              float *out_origin,
                                              float *out_centroid);

/* Test hook: hide or show a piece the way the script's HIDE and SHOW
 * do. Returns 1 when the piece was found. */
int               Units_DebugSetPieceHidden(int handle, const char *piece_name,
                                            int hidden);
/* Test hook: raise a piece by dy model units off its script position. */
int               Units_DebugLiftPiece(int handle, const char *piece_name, int32_t dy);

/* Test hook: overwrite a piece's script rotation (TA angle units, 65536
 * per turn) so a test can probe how turns compose. */
int               Units_DebugSetPieceRot(int handle, const char *piece_name,
                                         int32_t rx, int32_t ry, int32_t rz);

/* Sprint 1 debug: spawn an enemy monarch (player_id = 2, opposite
 * faction from player 1) near the camera center for fight testing. */
int               Units_DebugSpawnEnemy(int32_t world_x, int32_t world_y);

/* Read-only slice of in-flight projectiles. Render walks this list
 * and draws each; iterate [0, *out_count) and skip entries where
 * alive == 0. */
const Projectile *Units_GetProjectiles(int *out_count);

/* Read-only slice of live impact effects (explosionclass sprites). */
const ProjectileEffect *Units_GetProjectileEffects(int *out_count);

/* A shot, a spell or a death bursting, told to a host that draws more
 * than the original does. The hook runs inside the tick and must only
 * read. World pixels, y south. */
#define UNITS_BLAST_SLOT_DEATH (-2)
typedef struct UnitsBlast {
    int32_t x, y;
    float   height;
    float   dir_x, dir_y, dir_up;   /* the way it travelled, unit length or 0 */
    int32_t area_of_effect, damage;
    int32_t def, slot;     /* the weapon: its unit def and slot, -1 unknown */
    int32_t shooter;       /* the unit slot that fired, or -1 */
    int32_t struck;        /* the unit slot it came down on, or -1 */
    uint8_t player;
    uint8_t in_water;
} UnitsBlast;
typedef void (*UnitsBlastHook)(const UnitsBlast *blast);
/* NULL, the default, tells no one. */
void Units_SetBlastHook(UnitsBlastHook hook);

/* A weapon's sprite art decoded once: frames side by side in one
 * strip, each cell_w apart, with the per frame size and anchor. */
typedef struct ProjSpriteStrip {
    const uint32_t *pixels;
    int             num_frames, cell_w, cell_h;
    const int      *fw, *fh, *ox, *oy;
} ProjSpriteStrip;
int         Units_ProjectileSpriteStrip(int sprite_idx, ProjSpriteStrip *out);
/* Frame `frame` of a sprite feature's death or burn sequence, or of its
 * back or front flame: the art the classic view draws while it is at
 * work. The frame count, 0 when the def has none. */
enum { UNITS_FEAT_SEQ_DIE = 0, UNITS_FEAT_SEQ_BURN, UNITS_FEAT_SEQ_BACK_FLAME,
       UNITS_FEAT_SEQ_FRONT_FLAME };
int         Units_FeatureSequenceFrame(const struct FeatureDef *fd, int which,
                                       const uint32_t *palette, int frame,
                                       const uint32_t **out_pixels,
                                       int *out_w, int *out_h,
                                       int *out_off_x, int *out_off_y);
int         Units_ProjectileVisible(const struct GameWorld *world, const Projectile *p);
/* How high a beam leaves: its firing piece, a flyer's in the air. */
float       Units_BeamStartHeight(const Projectile *p);
const char *Units_ProjectileModelName(int art_idx);
/* The art slot a sequence name resolved to, -1 when never seen. */
int         Units_FindSpriteArt(const char *name);
/* The anims file a sprite slot reads, NULL for none, and the slot for
 * a file, added on first ask. A save names a wandering shot's art. */
const char *Units_SpriteArtFile(int idx);
int         Units_SpriteArtSlot(const char *file);
/* The pictures in a sprite slot's sequence, read from the file, 0 for
 * none: what a wandering shot's phases are timed by. */
int         Units_SpriteArtPictures(int idx);
/* Fires weapon `slot` of a unit at the ground, for tests. 1 when it fired. */
int         Units_DebugFireGround(int handle, int slot, int32_t x, int32_t y);
/* Lightning bolts being drawn, beams from a save among them: the beam, its
 * age and drawn life in ticks, and its strength then out of 256. */
int               Units_GetBoltCount(void);
const Projectile *Units_GetBolt(int i, int *out_age, int *out_life);
int               Units_BoltStrength(int age, int life);
/* Weapon `slot` of unit `handle` goes off on the ground at (x, y), as a
 * shell that came down there. Returns 1 when it did. */
int         Units_DebugBlastAt(int handle, int slot, int32_t x, int32_t y);
/* Fire on the ground at (x, y): every unit whose model is within `reach`
 * px takes `damage`, credited to nobody (D-036). */
void        Units_ScorchAt(int32_t x, int32_t y, int reach, int damage);
/* Fires weapon `slot` of a unit at unit `target` once, for tests. 1 when
 * it fired. */
int         Units_DebugFireAt(int handle, int slot, int target);
/* Is weapon `slot` of a def a melee weapon, by its type = Melee
 * (legacy:249726)? */
int         Units_WeaponIsMelee(int def_idx, int slot);
/* Art and current frame of live effect i. 0 when i is not live. */
int               Units_GetEffectInfo(int i, const char **out_file,
                                      const char **out_seq, int *out_frame);
/* Load (0) or unload (1) sounds requested since the world started. */
int               Units_DebugTransportSoundCount(int unload);

/* Resolved projectile art for one weapon slot. Returns UNIT_WEAPON_ART_*
 * or -1 for a bad slot; when out_name is given it receives the model
 * basename or weaponart sequence (empty for beams and melee). */
int               Units_GetWeaponArtKind(int def_idx, int weapon_slot,
                                         char *out_name, int out_cap);

/* Build the route planner's layers for every walking def now, at
 * load, rather than in the first tick that plans for each. */
void              Units_WarmPathCaches(const struct GameWorld *w);

/* Eager-bake the four canonical monarch meshes (ARAKING, TARNECRO,
 * VERMAGE, ZONHUNT). Called once during LS_LOAD_UNITS after
 * Units_LoadDefs. Lazy-bake still works for any def the eager pass
 * skipped. Returns the number of meshes successfully baked. */
int               Units_BakeMonarchMeshes(void);
/* The band path: note the brightest level each atlas's meshes can reach,
 * from every unit, feature and shot model, before the first bake. */
void              Units_PlanShadeBands(void);
/* 1 when models draw through the GL classic path's depth. */
int               Units_ModelDepthReady(struct TAK_Platform *plat);

/* The RGBA of an authored player colour, the same one the setup
 * screen shows for that index. Out of range wraps, as
 * BattleConfig_PlayerColor does. */
uint32_t          Units_GetTeamColorRGBA(int idx);

/* Whether the local player may see this unit at all: own units always,
 * anyone else's only while sight covers the ground under them
 * (legacy:208633-208707). The world view, the selection code and the
 * minimap all gate on this one rule. */
int               Units_IsVisibleToLocalPlayer(const Unit *u);
/* The local viewer's radar shows this unit as a blip on the minimap
 * and the full screen radar. Drawing only: the main view, picking and
 * the simulation never read it (legacy:208470-208526). */
int               Units_RadarShowsToLocalPlayer(const Unit *u);

/* A jammer works while it is finished and alive, and one that can be
 * switched on and off only while it is on. */
static inline int Unit_JamsNow(const Unit *u, const UnitDef *d) {
    return u && d && u->alive == UNIT_ALIVE_ACTIVE && !u->under_construction &&
           (!d->onoffable || u->cob_activation);
}

/* Does seat player_id see unit `handle`, by the test its units take
 * targets with and its screen draws by (legacy:206797)? */
int               Units_SideSees(int player_id, int handle);
/* Would unit `victim` turn on `shooter` if it hit it now: in reach or
 * inside its leash? Sight does not come into it, as in the original. */
int               Units_CanAnswer(int victim, int shooter);

/* Read-only slice of the active array. *out_count is set to the
 * number of valid entries; iterate [0, *out_count) and skip entries
 * where alive == 0. Pointer is invalidated by any Spawn/Kill call. */
const Unit       *Units_GetActive(int *out_count);
/* A unit's identity on the wire and in a replay. Slots are reused
 * within a session and mean nothing on another machine, so a command
 * names a unit by this and never by its slot. */
uint32_t          Units_GetStableId(int handle);
int               Units_FindByStableId(uint32_t stable_id);

/* Frames this player has lost unfinished since the units were cleared.
 * The original counts such a loss but credits no killer for it
 * (legacy:227294 against legacy:227308), so a probe that weighs losses
 * against kills has to know how many there were. Instrumentation. */
uint32_t          Units_DebugFramesLost(int player_id);
/* Slots probed by the last Units_FindByStableId. The index keeps this
 * at a small constant however many units are alive, which is what
 * lets a command name 256 of them without a scan per name. */
int               Units_DebugStableIdProbes(void);

/* ── Orders, one unit at a time ───────────────────────────────────
 *
 * The command executor checks the seat once and then calls these, so
 * none of them looks at an owner or at the selection. Each returns 1
 * when the order took and 0 when the unit refused it, which is how a
 * command that names a unit with no weapon or no reclaim ability ends
 * up doing nothing on every machine alike. */
int               Units_OrderMove(int handle, int32_t world_x, int32_t world_y);
/* One unit's part of a formation move: leg's point, pace and heading.
 * queued puts it behind the order in hand and the legs already queued,
 * up to UNIT_MOVE_LEGS_MAX, and otherwise it replaces them all. A unit
 * that cannot walk refuses it. */
int               Units_OrderMoveLeg(int handle, const UnitMoveLeg *leg, int queued);
/* Any order as a leg, leg->kind saying which. Not queued it replaces
 * the unit's orders the way the Units_Order* call for it does. Queued it
 * goes behind the order in hand and the legs before it, as Shift does,
 * and runs when those are done (manual section IV). A unit that could
 * not take it, a full queue, or a builder holding a summons without end
 * refuses it. A factory takes a move or a patrol as a standing order for
 * its products. */
int               Units_OrderLeg(int handle, const UnitMoveLeg *leg, int queued);
/* Units_OrderLeg's queued for the manual's Ctrl-click: the order replaces
 * the one in hand and the queued ones stay behind it. */
#define UNIT_ORDER_KEEP 2
/* Units_OrderLeg's queued for Ctrl+Shift: the order goes in hand and the
 * one it displaces waits ahead of the queued ones. A patrol, a load or a
 * boarding in hand has no queued form and is replaced, as with Ctrl. */
#define UNIT_ORDER_FRONT 3
/* The orders a unit holds, the one in hand first and then each queued
 * leg, patrol points with the one the route comes back through, and a
 * factory's rally with its standing orders. Writes up to cap, returns
 * how many there are. */
typedef struct UnitOrderView {
    uint8_t  kind;       /* UNIT_LEG_* */
    uint8_t  queued;     /* behind the one in hand */
    uint8_t  formation;  /* a formation move's part */
    uint8_t  face;       /* heading is the one to turn to */
    uint8_t  back;       /* the point a patrol comes back through */
    uint8_t  rally;      /* a factory's standing order for its products */
    uint8_t  facing;
    int16_t  def;
    int32_t  x, y;
    int32_t  target;     /* handle, -1 for none */
    uint16_t heading;
} UnitOrderView;
int               Units_OrdersOf(int handle, UnitOrderView *out, int cap);
/* The pace a formation keeps to: the slowest maxvelocity among its
 * units still walking its move, 0 when none is. */
float             Units_GroupPace(uint32_t group);
/* A heading in 65536ths of a turn as the radians Unit.heading holds,
 * in -pi..pi, and back. */
float             Units_HeadingFromTurn(uint16_t turn);
uint16_t          Units_TurnFromHeading(float heading);
int               Units_OrderPatrol(int handle, int32_t world_x, int32_t world_y);
int               Units_OrderAttackGround(int handle,
                                          int32_t world_x, int32_t world_y);
int               Units_OrderGuard(int handle, int target_handle);
int               Units_OrderAttack(int handle, int target_handle);
/* A mission script's attack: held like a player's order, never let go
 * for shots that stop short (D-025), whoever owns the unit. */
int               Units_OrderAttackHeld(int handle, int target_handle);
/* The capture order: the attack, for a unit that carries cancapture.
 * The shipped HUD has no button for it, so the attack order is the
 * way a player reaches the same shot. */
int               Units_OrderCapture(int handle, int target_handle);
/* The mind control roll, out of 100, against a victim of this veteran
 * level: (level + 16) * 5 held to 99 (legacy:247788-247793). */
int               Units_CaptureThreshold(int veteran_level);
/* A fresh unit of the same kind for the new owner where the old one
 * stood, keeping health, facing and build progress, and the old one
 * gone with no death (legacy:228891-228998). New handle or -1. */
int               Units_Capture(int handle, int player_id);
int               Units_OrderRepair(int handle, int target_handle);
int               Units_OrderReclaim(int handle, int target_handle);
/* The load cursor on target_handle for a group of units: exactly one
 * transport among them queues the pickup, replacing its list unless
 * queued, and a canload unit that is no transport walks to the target
 * (legacy:238106-238132). Returns the units given an order. */
int               Units_OrderLoadGroup(const int *handles, int count,
                                       int target_handle, int queued);
/* A pickup of each rider in turn by one transport. The first follows
 * queued and the rest append (legacy:238685-238687). */
int               Units_OrderLoadList(int carrier, const int *riders,
                                      int count, int queued);
/* The one transport in the local player's selection, or -1 for none
 * or several. Presentation, like every selection read. */
int               Units_SelectedTransport(void);
/* Own units drawn inside a box that carrier could carry, in unit
 * order. The box is in drawn positions, so this is presentation too:
 * it turns a drag into the list a command carries. */
int               Units_LoadCandidatesInRect(int32_t x0, int32_t y0,
                                             int32_t x1, int32_t y1,
                                             int carrier, int *out, int cap);
int               Units_OrderUnload(int handle, int32_t world_x, int32_t world_y);
/* Whether carrier could take rider aboard now, with what it carries. */
int               Units_CanCarry(int carrier, int rider);
/* An order list's boarding: aboard now, whoever owns the transport and
 * however full it is. 0 when either cannot. */
int               Units_BoardAtOnce(int rider, int carrier);
int               Units_OrderStop(int handle);
int               Units_OrderSetAggro(int handle, int aggro_mode);
int               Units_OrderSetWeaponSlot(int handle, int slot);
/* A weapon button or the computer's pick: a change of slot also starts
 * the new slot's switch reload. */
int               Units_OrderSwitchWeapon(int handle, int slot);
/* The sweep cursor, one unit at a time. Each unit makes its own
 * choice between raising a body and clearing it. target_handle is the
 * unit under the click, or -1: it is taken only once the cell holds
 * nothing and only when it is a building this unit's player owns
 * (deviation D-015). */
int               Units_OrderReclaimFeature(int handle,
                                            int32_t world_x, int32_t world_y,
                                            int target_handle);
int               Units_OrderResurrectFeature(int handle,
                                              int32_t world_x, int32_t world_y);
/* The colour a seat plays in, which handing units over has to carry. */
int               Units_PlayerColorIndex(int player_id);

/* The seat this machine plays. Presentation only: the selection, the
 * sidebar and the order acknowledgements read it, and nothing in the
 * simulation may. Defaults to 1. Setting it turns the fog view to that
 * seat too. */
int               Units_LocalPlayer(void);
/* The kingdom a player is playing, as a TakSide. 0 with no world. */
int               Units_PlayerSide(int player_id);
void              Units_SetLocalPlayer(int player_id);

/* ── 3D render path (Phase C M4) ──────────────────────────────────── */

/* Phase D: tick every alive unit's COB engine — animator pass + run
 * threads. Currently called per render frame from ingame.c (will move
 * to the 60Hz fixed sim tick proper once that wiring lands). */
void              Units_TickEngines(void);

/* Toggle the per-unit health bars rendered above each unit. Default
 * on. Bound to '~' per manual §IV.2 ("Health bars can be turned on
 * and off with the '~' key"). */
void              Units_ToggleHealthBars(void);
void              Units_SetHealthBarsOn(int on);
/* The map's features, drawn as ground: a view puts them under the fog
 * and Units_Render draws none. */
void              Units_RenderFeatures(const struct GameWorld *world,
                                       TAK_Platform *plat);
/* Ground shadows under units and features, the DrawShadows video
 * setting (legacy:197182). Default on. */
void              Units_SetShadowsOn(int on);
/* Build sparkles off, for a probe that measures a model alone. */
void              Units_SetBuildSparklesOn(int on);
int               Units_GetShadowsOn(void);
/* Where the unit's damage bar would draw this frame, in viewport
 * pixels, or 0 when the original's rule draws none (setting off, not
 * the local player's unit without cheat codes, or under 1 HP). */
int               Units_DebugHealthBarRect(int handle, SDL_Rect *out);
int               Units_GetHealthBarsOn(void);
/* The unit's own mana reserve. Returns 0 for a unit without one. */
int               Units_GetMana(int handle, float *out_cur, float *out_max);
/* What one shot of weapon `slot` costs this unit in mana, a veteran's
 * discount taken off, in whole mana and at least 1 from a player's pool.
 * 0 for a weapon that costs none. */
float             Units_ShotManaCost(int handle, int slot);
/* The scales a mission's script sets with SetAttribute, in percent.
 * A set clamps to 1..10000. 100 is the unit as authored. */
int               Units_SetAttackPercent(int handle, int pct);
/* What a hit of `damage` from `shooter` takes off `victim`: the scales,
 * then +DoubleShot or +HalfShot. */
int32_t           Units_HitDamage(int shooter, int victim, int32_t damage);
int               Units_SetArmorPercent(int handle, int pct);
int               Units_GetAttackPercent(int handle);
int               Units_GetArmorPercent(int handle);
/* What a hit does once the two scales are on it: the attacker's attack
 * scale up, the victim's armour scale down, never below one point when
 * there was one to begin with. */
int32_t           Units_ScaleDamage(int attack_pct, int armor_pct, int32_t damage);
/* The same with each side's veteran level on it: attack and armour are
 * each times 1 + 0.1 per level, levels capped at 10 (legacy:232971-232984,
 * legacy:235826-235862). */
int32_t           Units_ScaleDamageVeteran(int attack_pct, int armor_pct,
                                           int attack_level, int armor_level,
                                           int32_t damage);
void              Units_DebugSetMana(int handle, float value);
/* +ManaMe fills a unit's own mana, +NoMana empties it. */
void              Units_FillOwnMana(int handle, int full);
/* Kill every standing or carried unit of `player_id`, or of everyone
 * for 0, each the way a lethal hit does, for +Kill, +IWin and +ILose.
 * Returns how many died. */
int               Units_KillAllOf(int player_id);

/* ── Selection + manual commands ──────────────────────────────────
 *
 * Left-click selects (replaces selection); shift-click toggles a unit
 * in/out of the selection; drag-rectangle marquee-selects every own
 * unit whose centre falls inside (shift-drag adds). Ctrl+0..9 stores
 * the selection in a control group, plain 0..9 recalls it. Commands
 * issued through Units_Command*Selected apply to every selected unit. */

#define UNITS_SELECTION_MAX 100

/* Add one unit to the selection (no-op if full/dead/duplicate). */
void              Units_SelectAdd(int handle);
/* Shift-click semantics: remove if selected, else add. */
void              Units_SelectToggle(int handle);
/* Marquee: select own (player 1) alive units whose centre lies inside
 * the world-space rect (corners in any order). additive keeps the
 * existing selection (shift-drag). Returns the new selection count. */
int               Units_SelectInRect(int32_t x0, int32_t y0,
                                     int32_t x1, int32_t y1, int additive);
/* The same box, leaving out units whose FBI category line holds the
 * word skip (NULL leaves none out). */
int               Units_SelectInRectExcept(int32_t x0, int32_t y0,
                                           int32_t x1, int32_t y1, int additive,
                                           const char *skip);
/* Control groups 0..9: assign copies the current selection; recall
 * replaces the selection with the group's still-living members and
 * returns the resulting count. */
void              Units_AssignControlGroup(int group);
int               Units_RecallControlGroup(int group);
/* The group's living members added to the selection. */
int               Units_AddControlGroup(int group);
/* The original's select keys over your finished units not aboard a
 * transport: every unit of a type the selection holds (Ctrl+Z), every
 * unit (Ctrl+A), and those whose FBI category names the word, in place
 * of the selection or added to it (Ctrl+B and the rest). Each returns
 * the selection count. */
int               Units_SelectSameType(void);
int               Units_SelectAllOwn(void);
int               Units_SelectCategory(const char *word, int add);

/* Find the alive unit closest to (world_x, world_y) within radius pixels.
 * Returns the unit's slot handle, or -1 if no unit is in range. */
int               Units_PickAt(int32_t world_x, int32_t world_y, int radius);
/* The unit a ray from the 3D view's eye meets first, by the same box
 * Units_PickAt reads, standing where the unit is drawn, a flyer at its
 * height. Coordinates are the 3D view's: x, height, world y. -1 for
 * none. */
int               Units_PickRay(const float origin[3], const float dir[3]);
/* The cursor's and the click's test of one unit against an enemy
 * (legacy:186135-186330): its weapon in hand can take the target, so
 * no noairweapon against a flyer in the air. */
int               Units_WeaponCanTake(int handle, int target_handle);
/* How many of your selected units can take the target, and in *armed
 * how many of them carry a weapon at all. */
int               Units_SelectionCanAttack(int target_handle, int *armed);
int               Units_IsArmed(int handle);
/* The order buttons a def shows: ATTACK for a unit with a weapon, the
 * stances unless its file sets unitstandorders = 0. */
int               Units_DefTakesAttack(const UnitDef *d);
int               Units_DefHasStances(const UnitDef *d);
int               Units_CanWalk(int handle);
/* 0 for a unit the player cannot select: none there, dead, or still
 * being built, which the original never selects. */
int               Units_IsSelectable(int handle);
/* A selection ring in its unit's frame, px: centre and half axes across (x)
 * and along (z). It tilts by the unit's own pitch and roll, radians. */
typedef struct UnitSelectRing { float cx, cz, hx, hz, pitch, roll; } UnitSelectRing;
/* The ring a selected unit shows, 0 for one that shows none: not in
 * the selection, dead, or out of the local player's sight. */
int               Units_SelectionRing(int handle, UnitSelectRing *out);
/* The ring's point at angle t, tilted with the unit and turned to the
 * heading, as a screen offset from the unit's ground point. */
void              Units_SelectRingPoint(const UnitSelectRing *r, float heading,
                                        float t, float *dx, float *dy);
/* The ground under a pointer read flat off the screen. Terrain draws
 * lifted by its height times the tilt, so the world point under the
 * pointer sits further down the map than the flat reading, and a near
 * face hides a far one (legacy:212277). */
void              Units_GroundUnderPoint(int32_t flat_x, int32_t flat_y,
                                         int32_t *out_x, int32_t *out_y);
/* Put any visible unit in the selection so the sidebar can show it.
 * Returns 1 when it took. */
int               Units_SelectForInspect(int handle);
/* Selected units the local player owns: an inspected foreign unit
 * alone counts 0, and orders, the cursor and the minimap use this. */
int               Units_SelectionOwnedCount(void);

/* Look up player_id of a unit by handle. Returns 0 if handle is invalid
 * or the slot is not alive — used by the click handler to distinguish
 * friendly vs enemy clicks. */
int               g_units_get_player(int handle);
int               Units_IsUnderConstruction(int handle);
/* Frames of the build sparkle cached for a side prefix ("CRE"), 0 when
 * none has loaded. */
int               Units_ConstructFxFrames(const char *side_prefix);
/* The build sparkles a site carries: how many are playing on it now,
 * and its ring's radius in px. */
int               Units_DebugBuildSparkles(int handle);
int               Units_DebugBuildSparkleRadius(int handle);
int               Units_CanStandAt(int handle, int32_t x, int32_t y);
/* Veteran rank 0..10 (0 = not a veteran). */
int               Units_GetVeteranLevel(int handle);
void              Units_CommandAttackGroundSelected(int32_t world_x,
                                                    int32_t world_y);
int               Units_SelectionHasBuilder(void);
/* Could this unit join the work on that frame (legacy HelpBuild,
 * legacy:233556-233574): its own player's frame, a builder that walks,
 * and for a limited builder a type on its own build list. */
int               Units_CanHelpBuild(int helper, int frame);
/* Ctrl+D on these units: any already counting down stop, otherwise all
 * start. Returns how many changed. */
int               Units_ToggleSelfDestruct(const int *handles, int n);
/* 1 while the unit counts down to its self destruct. */
int               Units_SelfDestructing(int handle);
/* The self destruct goes off now, as a mission's `d` order has it.
 * Returns the handle, or -1 when there is no live finished unit there. */
int               Units_SelfDestructNow(int handle);
/* The death type a kill by a weapon of this damagetype passes to the
 * unit's Killed and Dying: UNIT_DEATH_CAUSE_*. NULL is no weapon. */
int               Units_DeathCauseOf(const char *damage_type);
/* The cloak order, on or off, for a unit that can cloak. Returns 1 when
 * it was taken. */
int               Units_OrderCloak(int handle, int on);
/* The cloak order the local player's selection holds: 1 all of it
 * wants the cloak, 0 none of it, 2 some, -1 none of it can cloak. */
int               Units_SelectedCloakState(void);
/* Any selected unit of the local player's that could help that frame. */
int               Units_SelectionCanHelpBuild(int frame);

/* HUD-side accessors for the first selected unit (NULL/zero when no
 * selection). Display strings are derived from the unit's anim_state
 * and def fields. The strings are static — caller must not free or
 * cache them past the next call. */
const char       *Units_GetSelectedStatus(void);
/* The first selected unit's mission as the original names it, a key in
 * english/translate/unitmissions.tdf such as "UNITMISSIONCODE_PATROL".
 * NULL when nothing is selected or the state has no key (dying, or a
 * Creon animating a feature), where Units_GetSelectedStatus has the
 * English text. */
const char       *Units_GetSelectedMission(void);
void              Units_GetSelectedHealth(int *out_hp, int *out_max);
const UnitDef    *Units_GetSelectedDef(void);   /* NULL when nothing selected */
/* Passengers aboard the first selected unit, 0 when nothing is selected
 * or it carries none. Counted from the units recorded as carried by it,
 * the way the original walks the carrier's chain (legacy:152083-152086). */
int               Units_GetSelectedCargoCount(void);
/* Bit p set when player p owns a live unit. */
uint32_t          Units_PlayersWithUnits(void);
/* The units whose centre may lie in the box, from the simulation's
 * own spatial grid, into out: every active unit there is named, some
 * outside may be, and one may be named twice, so the caller tests each
 * as a scan would. -1 when the grid cannot answer, and the caller scans
 * every unit. A scan and this pick the same units, in another order. */
int               Units_Candidates(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                                   int *out, int cap);
/* Test hook: 0 answers every grid question and sacred site lookup by
 * the scan they replace, for showing the two pick the same. */
void              Units_DebugSetGridQueries(int on);
int               Units_DebugGridQueries(void);

/* Put a frame up now at (world_x, world_y) for this builder, wherever it
 * stands. A factory's product goes through here, and a walking builder's
 * once it has reached its site. An order goes through Units_OrderBuild. */
int               Units_BeginBuildingForUnit(int builder_handle,
                                             int building_def_idx,
                                             int32_t world_x,
                                             int32_t world_y);
/* The same, with the building turned `facing` quarter turns clockwise
 * seen from above. A def that cannot turn is placed at facing 0. */
int               Units_BeginBuildingForUnitFacing(int builder_handle,
                                                   int building_def_idx,
                                                   int32_t world_x,
                                                   int32_t world_y,
                                                   int facing);
/* A build order as a command gives it: 1 when the builder took it. A
 * walking builder goes to the site and the frame goes up once it is there
 * and no unit stands on the site, so until then nothing holds the site
 * (legacy:12063-12147). With endless it summons a def Units_DefCanRepeat
 * names there again and again (legacy:12272-12315). */
int               Units_OrderBuild(int builder_handle, int def_idx,
                                   int32_t world_x, int32_t world_y,
                                   int facing, int endless);
/* Whether a placing click's order for def reaches this unit: a builder,
 * held to its own list when it is limited (legacy:39200-39203) or when
 * own_list is set. 1 for one that walks, 2 for a structure, 0 for neither. */
#define UNITS_BUILD_TAKER_WALKS     1
#define UNITS_BUILD_TAKER_STRUCTURE 2
int               Units_BuildOrderTaker(int handle, int def_idx, int own_list);
/* 1 when Ctrl on a walking builder's button summons def without end,
 * which takes bmcode 1 (legacy:150077-150084). */
int               Units_DefCanRepeat(int def_idx);

/* ── Building facing ─────────────────────────────────────────────────
 *
 * A building can be placed turned by quarter turns (docs/MANUAL_DEVIATIONS.md).
 * Facing 0 is the original's orientation. An odd facing swaps the
 * footprint's sides, and the yardmap turns with the model. */
#define UNIT_FACINGS 4
/* 0 for a def that always stands as the original placed it. A lodestone
 * does, since its yard has to cover the pad it stands on. */
int               Units_DefCanTurn(int def_idx);
/* The rule itself, for code that holds a def: a building that is no
 * lodestone. */
static inline int UnitDef_CanTurn(const UnitDef *d) {
    return d && !d->yardmap_sacred && !(d->max_velocity > 0.0f);
}
/* The facing a def is actually placed at for a requested one. */
int               Units_DefFacing(int def_idx, int facing);
/* The def's footprint in cells, turned by facing. */
void              Units_DefFootprint(int def_idx, int facing,
                                     int *out_fx, int *out_fz);
/* A live unit's facing, 0 for a bad handle. */
int               Units_GetFacing(int handle);
/* A ship's hull in px: bow ahead of its centre, stern behind, half the
 * beam. 1 for a ship, 0 for anything else, with the outputs zeroed.
 * Needs a loaded world, whose move classes say what is a ship. */
int               Units_DefHull(int def_idx, int *out_fore, int *out_aft,
                                int *out_half_beam);
/* The cells a walking def blocks with, from its move class, as its
 * step stamps them. Needs a loaded world. */
void              Units_DefMobileFootprint(int def_idx, int *out_fx, int *out_fz);
/* How far two live ships' hulls run into each other in px, 0 when they
 * are clear or either is not a ship. For tests. */
float             Units_DebugHullOverlap(int handle_a, int handle_b);

/* ── Factory production queue + rally (manual §Summoning Units) ────
 *
 * Enqueue a unit for factory production. Starts at once when the factory
 * is idle with its yard open, otherwise appends to the FIFO (cap
 * UNIT_PROD_QUEUE_MAX). Returns 0 on success, -1 on bad args/full
 * queue. Queue advances automatically as each unit completes. */
int               Units_FactoryEnqueue(int factory_handle, int product_def_idx);
/* The build button, as the original's does it (legacy:181790-181866).
 * count units of def go on the queue, merged into the last run when it
 * is the same def, or the def runs without end with UNIT_PROD_ENDLESS.
 * Nothing goes behind a run that never ends. unfinished lets a factory
 * still being built take them, to start once it is finished, which the
 * original never allowed. 0 when the queue changed. */
int               Units_FactoryAdd(int factory_handle, int def_idx, int count,
                                   int unfinished);
/* The right click: count units of def come off, the last queued first
 * and the one in hand last. UNIT_PROD_ENDLESS, or reaching a run that
 * never ends, takes every one of def. On a builder that walks, count of
 * its build orders of def come off from the head, the one in hand
 * first, which stops the builder and leaves its frame standing. 0 when
 * the queue changed. */
int               Units_FactoryRemove(int factory_handle, int def_idx, int count);
/* How many buildings of def a builder has queued behind its order in
 * hand. */
int               Units_QueuedBuildCountForDef(int handle, int def_idx);
/* The same, with the build order in hand counted when it is for def. */
int               Units_BuildOrderCountForDef(int handle, int def_idx);
/* The def the factory makes without end, or the one a walking builder
 * summons without end, in hand or queued. -1 for none. */
int               Units_FactoryRepeatOf(int factory_handle);

/* Cancel the in-progress production (removes the nanoframe; mana
 * already fed is forfeit — TAK pays per tick during construction) and
 * starts the next queued item, if any. Returns 0 if something was
 * cancelled. */
int               Units_FactoryCancelCurrent(int factory_handle);

/* Number of queued (not yet started) products. */
int               Units_FactoryQueueCount(int factory_handle);
/* In-progress + queued count of one product def (HUD badge). */
int               Units_FactoryQueuedCountForDef(int factory_handle,
                                                 int def_idx);
/* Right-click on a build card: remove last queued of def, else cancel
 * the in-progress one. Returns 0 on removal, -1 if none. */
int               Units_FactoryDequeueDef(int factory_handle, int def_idx);

/* Set/clear the rally point: completed products walk here instead of
 * the default yard-exit spot. Mirrors the manual's "click Move on the
 * structure" flow — Units_CommandMoveSelected routes here for
 * immobile builders. */
void              Units_FactorySetRally(int factory_handle,
                                        int32_t world_x, int32_t world_y);

/* World position of a factory's build pad, the ring at the front of
 * the yard where products materialise. Resolved by running the unit's
 * COB QueryBuildInfo script and mapping the piece it names into world
 * space (legacy:9347-9362). Returns 1 and writes the spot, or 0 when
 * the script names no piece (production then falls back to the yard
 * centre). NOTE: this RUNS the script, so a stateful one advances its
 * own state one step per call, exactly as in legacy. */
int               Units_FactoryBuildSpot(int factory_handle,
                                         int32_t *out_x, int32_t *out_y);

/* Check whether a building of `def_idx` can legally be placed centred
 * at (world_x, world_y) — no other units / buildings inside its
 * footprint. Returns 1 if clear, 0 if blocked. Mirrors legacy
 * `Terrain_FindBuildPlacement` (legacy:219106): walks every
 * footprint tile and checks the occupancy grid. Our occupancy proxy
 * is the active-unit array (no separate tile grid yet); slope + water
 * checks are stubbed until heightmap-aware terrain lands. */
/* Could a unit of this def be set down with its footprint centred on
 * exactly (world_x, world_y)? Terrain, water and every occupant count,
 * with no snap (legacy:14551, :218679-218912). */
int               Units_CanSetDownAt(int def_idx, int32_t world_x,
                                     int32_t world_y);
/* The spot nearest (x, y) within max_r px, in 8 px steps, where this def
 * holds no cell another holds, on ground it may stand on, a ship's hull
 * clear of others. A building takes its build site's test. 0 for none. */
int               Units_NearestFreeSpot(int def_idx, int32_t x, int32_t y,
                                        int max_r, int32_t *out_x,
                                        int32_t *out_y);
int               Units_IsBuildSiteClear(int def_idx,
                                          int32_t world_x, int32_t world_y);
int               Units_IsBuildSiteClearFacing(int def_idx,
                                                int32_t world_x, int32_t world_y,
                                                int facing);
/* The same with one unit taken away, as a building about to go would be. */
int               Units_IsBuildSiteClearWithout(int def_idx,
                                                int32_t world_x, int32_t world_y,
                                                int without);
/* The cursor's test as a seat knows the site: ground it never saw is
 * refused, and units count only where it sees now (legacy:39263-39305,
 * 218741-218806). A viewer below 1 sees everything. */
int               Units_IsBuildSiteClearSeen(int def_idx,
                                              int32_t world_x, int32_t world_y,
                                              int facing, int viewer);
/* The cursor's test above looks for units only on a building's cells.
 * A def that walks has an open yard and is placed over units
 * (legacy:163272-163292, 218800-218811). The frame itself goes up only
 * where no unit stands at all, which this tests (legacy:12088,
 * 219094-219160). */
int               Units_IsBuildSiteFree(int def_idx,
                                        int32_t world_x, int32_t world_y);
int               Units_IsBuildSiteFreeFacing(int def_idx,
                                              int32_t world_x, int32_t world_y,
                                              int facing);

/* Snap a build centre onto the cell grid the way legacy turns a
 * cursor into a build cell and reads its centre back
 * (legacy:184168, :184216). Units_IsBuildSiteClear applies it for
 * you; callers that place or draw at the site apply it too so the
 * ghost, the click and the finished building agree. */
/* The piece state a build preview of this kind draws with, which is
 * what a live one starts with after its script's Create(). NULL with
 * a count of 0 when the unit has no script. The array is the unit
 * side's and stands until the next call. */
struct CobPiece;
const struct CobPiece *Units_GhostPieces(int def_idx, int color_idx, int *out_count);
/* The same for a preview turned `facing` quarter turns, whose Create
 * reads the turned orientation. */
const struct CobPiece *Units_GhostPiecesFacing(int def_idx, int color_idx, int facing,
                                               int *out_count);
/* Test hook: the facing the cached preview script was made for, or -1. */
int               Units_DebugGhostFacing(void);
/* Test hook: the ORIENTATION the preview script reads, TA angle units. */
int32_t           Units_DebugGhostOrientation(void);

/* The heading a building of this kind is placed at, in radians. */
float             Units_BuildHeading(int def_idx);
float             Units_BuildHeadingFacing(int def_idx, int facing);

void              Units_SnapBuildSite(int def_idx,
                                       int32_t *world_x, int32_t *world_y);
void              Units_SnapBuildSiteFacing(int def_idx, int facing,
                                             int32_t *world_x, int32_t *world_y);
/* Where a mission puts a unit of this type given a point in pixels. A
 * placed unit's point is its centre (legacy:169600-169615) and a script's
 * `create` names the top-left cell of its footprint (corner,
 * legacy:178380-178385). A building then snaps onto the cells
 * (legacy:219464-219481). */
void              Units_MissionPlacePoint(int def_idx, int corner,
                                          int32_t *world_x, int32_t *world_y);
/* The cells a build of this def turned `facing` covers, the snap's own:
 * a walker's move class footprint, else its own, 2x2 when it names none. */
void              Units_BuildSiteCells(int def_idx, int facing,
                                       int *out_fx, int *out_fz);

/* Yardmap cell-code bits, as the FBI parse assigns them
 * (legacy:163224-163256) and placement tests them (legacy:218804). */
#define TAK_YARD_LEVEL     0x08   /* cell feeds the ground height span */
#define TAK_YARD_WATER     0x10   /* cell floats: track its height only */
#define TAK_YARD_BLOCK     0x20   /* cell rejects blocking features   */
#define TAK_YARD_SACRED    0x80   /* cell must sit on a sacred site   */
#define TAK_YARD_MAX_CELLS 256    /* largest shipped footprint is 160 */

/* Expand a def's yardmap into one code byte per footprint cell, row
 * major. Returns the cell count written, or 0 when the def has no
 * yardmap or its footprint exceeds `max`. */
int               Units_ExpandYardmap(const UnitDef *d,
                                       uint8_t *out, int max);
/* The same, turned by facing: the rows and columns of the turned
 * footprint (Units_DefFootprint). */
int               Units_ExpandYardmapFacing(const UnitDef *d, int facing,
                                             uint8_t *out, int max);

/* Bars every type the mission's roster leaves out, and none without a
 * roster. Call after the defs load. */
struct MissionData;
void              Units_ApplyMissionRoster(const struct MissionData *mission);

/* ── Build menu ──────────────────────────────────────────────────────
 *
 * For a given builder def, enumerate the unit defs it can build.
 * Returns the count written to out_def_idxs (capped at max_out).
 *
 * The legacy data lives at data/canbuild/<builder>/<buildable>.tdf —
 * each TDF carries a [Menu] section with a Priority field. We sort by
 * priority ascending so the menu order matches legacy, and leave out
 * the types the mission bars. */
int               Units_GetBuildables(int builder_def_idx,
                                       int *out_def_idxs,
                                       int max_out);
/* The same menu as the data set has it, whatever the battle bars. */
int               Units_GetBuildMenu(int builder_def_idx,
                                     int *out_def_idxs,
                                     int max_out);
/* Read every builder's menu now, at match start, so no tick reads a
 * file. Units_FreeDefs clears them with the defs. Returns the number of
 * non-empty menus. */
int               Units_LoadAllBuildables(void);
/* FNV-1a over the def order (case-folded unitnames by index) and every
 * build menu. Two machines that disagree about either would play
 * different battles, so the handshake compares this. */
uint64_t          Units_ContentHash(void);

/* Footprint dimensions in world tiles (16-pixel units). Matches the
 * `footprintx` and `footprintz` FBI fields. Also exposes maxslope so
 * the building-placement preview can color-code valid vs invalid sites
 * without re-parsing the FBI. */
int               Units_GetFootprintX(int def_idx);
int               Units_GetFootprintZ(int def_idx);

/* Replace the current selection with [handle] (or clear if handle < 0). */
void              Units_SelectSingle(int handle);

/* Read-only access to current selection. */
const int        *Units_GetSelection(int *out_count);

/* Issue a MOVE command to all selected friendly units. */
void              Units_CommandMoveSelected(int32_t world_x, int32_t world_y);

/* Direct per-unit command helper for scenario loading and script systems. */
void              Units_CommandMoveUnit(int handle,
                                        int32_t world_x,
                                        int32_t world_y);
/* Standing patrol for one unit (anchor = its current position). */
void              Units_CommandPatrolUnit(int handle,
                                          int32_t world_x,
                                          int32_t world_y);

void              Units_CommandPatrolSelected(int32_t world_x, int32_t world_y);
void              Units_CommandGuardSelected(int target_handle);
void              Units_CommandAttackUnit(int handle, int target_handle);
void              Units_CommandAttackUnitScript(int handle, int target_handle);
/* The fight a computer's idle unit takes: it closes in whatever its stance
 * and gives up at its maneuverleashlength from where it took the first.
 * 0 when refused, a target past the leash of the post it walks back to. */
int               Units_CommandFightUnit(int handle, int target_handle);
/* Whether that fight would be taken: in the leash of the post it keeps, or
 * with none in what its weapon reaches from the end of a fresh leash. */
int               Units_FightMayTake(int handle, int target_handle);
/* A seat handed back to its player: the computer's fights become its
 * units' own. */
void              Units_EndComputerFights(int player_id);

/* Diplomacy as the battle config set it: a slot's team, or a side of
 * its own past the team range when it has none, 0 for a closed slot.
 * Two players are enemies when their teams differ. */
int               Units_PlayerTeamId(int player_id);
int               Units_PlayersAreEnemies(int a, int b);
/* 1 when the attacker's own search passes over the target's seat, a
 * mission's passive neutral seat. Orders still reach it. */
int               Units_HoldsFireOn(int attacker, int target);
/* 1 when some weapon of handle may fire on target_handle (air, water
 * and category masks), so an order will not be dropped unfired, and
 * the target is not one its shots were just found not to reach. */
int               Units_CanAttackTarget(int handle, int target_handle);
void              Units_CommandRepairSelected(int target_handle);
/* Default-action suggestions. Read-only checks of the local selection. */
int               Units_SelectionCanRepair(int target_handle);
int               Units_SelectionCanReclaimAt(int32_t world_x, int32_t world_y);
/* A unit that takes a sweep order: it can reclaim and it walks. */
int               Units_CanSweep(int handle);
void              Units_CommandReclaimSelected(int target_handle);
/* CLEAR / sweep cursor on the terrain: send every selected reclaimer to
 * the map feature under (world_x, world_y). Returns the number of units
 * given the order, 0 when the click hit no reclaimable feature. Legacy
 * resolves the clicked cell the same way (legacy:187186-187198). */
int               Units_CommandReclaimFeatureSelected(int32_t world_x,
                                                      int32_t world_y);
/* Same cursor, corpse under it: send every selected unit that carries
 * canresurrect (or cananimate, for an animatable feature) to raise
 * what lies at (world_x, world_y). The original tries these branches
 * before the plain sweep, so a raiser raises a corpse where another
 * unit would clear it (legacy:187142-187175). Returns the number of
 * units given the order. Units_CommandReclaimFeatureSelected makes the
 * same per-unit choice, so one sweep click serves a mixed selection. */
int               Units_CommandResurrectFeatureSelected(int32_t world_x,
                                                        int32_t world_y);
/* The raise the selection would make of a body under a point: 0 to
 * resurrect, 1 to animate, -1 for none. The choice a sweep click makes
 * for each unit, on ground the local player has explored. Drives the revive
 * cursor and the default click. */
int               Units_SelectionRaiseModeAt(int32_t world_x, int32_t world_y);
/* The sweep and raise orders for any player's units, as the selection
 * versions give them for player 1. Returns the units that took it. */
int               Units_CommandReclaimFeatureFor(int player_id,
                                                 const int *handles, int n,
                                                 int32_t world_x, int32_t world_y);
int               Units_CommandResurrectFeatureFor(int player_id,
                                                   const int *handles, int n,
                                                   int32_t world_x, int32_t world_y);
/* Load cursor on a unit. With exactly one transport selected it queues
 * a pickup of target_handle, replacing the transport's list unless
 * queued (legacy:238106-238132, :181670-181671). */
void              Units_CommandLoadSelected(int target_handle, int queued);
/* Load cursor dragged over a box (world coords, drawn positions): with
 * exactly one transport selected, queue a pickup of every own unit in
 * the box that it can carry, in unit order (legacy:238654-238692).
 * Returns the number queued, or -1 when the selection does not hold
 * exactly one transport. */
int               Units_CommandLoadInRect(int32_t x0, int32_t y0,
                                          int32_t x1, int32_t y1, int queued);
/* Pickups still queued on a transport, head first. Returns the count. */
int               Units_GetLoadQueue(int handle, int16_t *out, int cap);
void              Units_CommandUnloadSelected(int32_t world_x, int32_t world_y);
void              Units_SetOwner(int handle, int player_id, int team_color_idx);
void              Units_SetVelocity(int handle, int32_t velocity);

/* Issue an ATTACK command to all selected friendly units. */
void              Units_CommandAttackSelected(int target_handle);

/* Issue a STOP command to all selected friendly units (clears any
 * pending move/attack/etc; unit halts in place). Mirrors legacy
 * STOP_UNITORDER mission script. */
void              Units_CommandStopSelected(void);
/* The same stop for one unit, selected or not. */
void              Units_StopUnit(int handle);

/* Set aggression posture (UNIT_AGGRO_*) on every selected friendly
 * unit. Mirrors legacy NetPacket_Method03 Selection_IssueAttackOrder
 * dispatch (legacy:151409+). */
void              Units_CommandSetAggroSelected(int aggro_mode);

/* Set active weapon slot (0..2 — Primary/Secondary/Special) on every
 * selected friendly unit. Combat code reads this to pick which
 * UnitWeapon to fire in TickCombat. Mirrors legacy Minimap_SetMode
 * (legacy:233957). */
void              Units_CommandSetWeaponSlotSelected(int slot);

/* Read aggro mode of the first selected unit (or -1 if no
 * selection). Used by the HUD to highlight the active aggro button. */
int               Units_GetSelectedAggroMode(void);

/* ── Activate / deactivate order ──────────────────────────────────
 *
 * The legacy order panel shows an Active / Inactive button pair for
 * any `onoffable` def and issues the ACTIVATE / DEACTIVATE order
 * (legacy:151449-151470), which flips the unit's activation bit and
 * runs the COB Activate / Deactivate thread (legacy:236399-236406).
 * A gate's Activate opens its yard, the Sacred Fire's lights its fire.
 *
 * Units_GateState: 1 active (a gate open), 0 not, -1 if the handle is
 * not an onoffable unit. Units_SetGateOpen issues the order, and holds
 * a gate's briefly against the auto-open scan. */
int               Units_GateState(int handle);
void              Units_SetGateOpen(int handle, int open);

/* Any onoffable unit, a gate or not: 1 on, 0 off, -1 for a unit with
 * no switch. Units_SetOnOff issues the order. */
int               Units_OnOffState(int handle);
void              Units_SetOnOff(int handle, int on);
/* The selection's switch: 1 all on, 0 all off, 2 mixed, -1 none. */
int               Units_SelectedOnOffState(void);

/* Same, for the first selected unit. What the HUD button row calls. */
int               Units_SelectedGateState(void);
void              Units_ToggleSelectedGate(void);

/* Yard state setter behind COB port 18. Refusable: returns 0 without
 * writing when another live unit stands on a cell that would block
 * under the new state (legacy:218984-219042). */
int               Units_TrySetYardOpen(int handle, int open);

/* Read active weapon slot of first selected unit (-1 if none). */
int               Units_GetSelectedWeaponSlot(void);
int               Units_GetWeaponVisualKind(int def_idx, int weapon_slot);
/* A blast's share at `dist` whole px from its centre: the radius is
 * half the areaofeffect, nothing at or past it, all of it at 0, and
 * edge + (1 - edge) * (dist / radius - 1)^2 between (legacy:245089,
 * 245213-245217). The product is truncated like the original's. */
int               Units_ComputeSplashDamage(int base_damage,
                                             int area_of_effect,
                                             float edge_effectiveness,
                                             int dist);
int               Units_ComputeWeaponDamageForCategory(const UnitWeapon *wp,
                                                        const char *category);

/* Build draw cmds for every alive unit, transform their meshes from
 * model→world→screen, and emit triangles via SDL_RenderGeometryRaw.
 * Lazy-bakes UnitDef.mesh on first sight of each def. Called from
 * ingame.c between Terrain_Render and Minimap_Draw.
 *
 * M4 ignores textures (everything renders flat white). M5 wires UVs,
 * M7 adds heading/Y-sort/team color. */
void              Units_Render(const struct GameWorld *world, TAK_Platform *plat);

/* Debug spawn for M4: drop a monarch of the given side ("ARA" / "VER"
 * / "TAR" / "ZON") at the given world coords. Returns 0 on success,
 * -1 if no monarch def is registered for that side or the active
 * array is full. Triggered by hotkey '3' in ingame.c. */
int               Units_DebugSpawnMonarch(const char *side, int32_t world_x, int32_t world_y);

/* Debug stress test (M8): clear the active array, then spawn up to N
 * monarchs of `side` in a ceil(√N) × ceil(√N) grid centered at
 * (cx, cy) with `pitch` world-pixels between rows/cols. Each spawned
 * unit is owned by player_id with team color color_idx. Stops early
 * if Units_Spawn returns -1 (array full). Returns the count actually
 * spawned. Triggered by hotkeys '4' (500) and '5' (2000) in ingame.c. */
int               Units_DebugSpawnGrid(int n, const char *side,
                                        int player_id, int color_idx,
                                        int32_t cx, int32_t cy, int pitch);

/* ── Projection tuning (debug keys, R3) ─────────────────────────── */

/* TA_SCALE: model-space TA units → world-space pixels.
 * TAN_TILT: tan(camera tilt). screen_y = world_z - cam_y - world_y * TAN_TILT.
 *
 * These are file-globals in units.c. Get/Set so ingame.c's '-/=' and
 * '[/]' hotkeys can tune them in real time. R3 (PHASE_C_3DO.md §5.R3)
 * gets answered by iterating these until the monarch looks right. */
float             Units_GetTAScale(void);
void              Units_SetTAScale(float s);
float             Units_GetTanTilt(void);
void              Units_SetTanTilt(float t);

/* Which renderer generation the cached shadow mask and the cached
 * projectile strips were made in. Test hook for the rule that a
 * texture is never reused across renderers. Zero means nothing is
 * cached. */
uint32_t          Units_DebugShadowMaskGen(void);
int               Units_DebugProjStripsOnGen(uint32_t gen);

/* Screen-space AABB of one live unit through the submit-path
 * transform. Test hook for model proportions. 0 on success. */
int               Units_DebugProjectedBounds(int handle,
                                             const struct GameWorld *world,
                                             float out_min[2], float out_max[2]);

/* Owning node and height key of each triangle in submit order for one
 * live unit (out_keys may be NULL). Test hook for piece layering.
 * Returns the triangle count. */
int               Units_DebugDrawRunSize(int handle);
int               Units_DebugSubmitOrder(int handle,
                                         const struct GameWorld *world,
                                         uint16_t *out_nodes, float *out_keys,
                                         int max_tris);
/* Test hook: pixels of a live unit where its submit order shows another
 * face than the original's per pixel height key would (legacy:265317),
 * and in out_covered the pixels it covers. -1 on a bad handle. */
int               Units_DebugOrderMismatch(int handle, const struct GameWorld *world,
                                           int *out_covered);

/* Test hook: replace the def registry with synthetic entries, so a
 * harness can spawn units with no model, script or yardmap and no
 * game files at all. Returns the count registered. */
int               Units_DebugSetDefs(const UnitDef *defs, int count);
/* Test hook: give synthetic def def_idx a script of its own, copied
 * from `words` code words and `scripts` named entry points. */
int               Units_DebugSetDefScript(int def_idx, const uint32_t *code,
                                          int words, const char *const *names,
                                          const uint32_t *offsets, int scripts);
/* Test hook: name the pieces of the script Units_DebugSetDefScript gave
 * def_idx. A def with no model runs the script on those pieces. */
int               Units_DebugSetDefScriptPieces(int def_idx,
                                                const char *const *pieces, int n);
/* Test hook: give a registered def a yardmap from an FBI yardmap string,
 * which makes a def with bmcode 0 a structure. Returns 0 on success. */
int               Units_DebugSetYardmap(int def_idx, const char *spec);
/* Test hook: def_idx's build menu is the n defs in list. */
void              Units_DebugSetBuildables(int def_idx, const int *list, int n);
/* Test hook: the unit dies and lays down the body its death script
 * would ask for with corpse type 1. Returns the feature instance, or -1. */
int               Units_DebugLeaveCorpse(int handle);
/* Test hook: spawn a finished unit standing at a facing, the way a
 * build, a capture or a raise spawns it. Returns the handle, or -1. */
int               Units_DebugSpawnFacing(int def_idx, int player_id,
                                         int32_t world_x, int32_t world_y, int facing);

/* The old name for the whole simulation hash. The movement tests read
 * it and docs/MULTIPLAYER.md names it, so it stays, but there is one
 * hash in the repo and this is TAK_SimHash. Two runs of the same build
 * that diverge give different values, and the mover's float bits are
 * in it, so it compares runs rather than machines. */
uint32_t          Units_DebugStateHash(void);

/* Test hook: what a unit script's PLAY-SOUND gets back for this unit.
 * The same on every machine, whatever each has selected or can see. */
int               Units_DebugCobPlaySound(int handle, const char *sound_name,
                                          int arg);

#endif /* TAK_UNIT_H */
