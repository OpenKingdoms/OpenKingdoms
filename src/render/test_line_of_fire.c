/*
 * test_line_of_fire.c -- shots meet what they fly into, and a side only
 * takes on what it can see. No game data.
 *
 * The harness is the movement tests' flat world with synthetic defs: an
 * archer, a bolt caster, a lightning caster, a catapult, walls and a
 * target with no weapon. A ridge, a rock and a sea are drawn into the
 * heightmap and the feature list where a case needs them.
 */

#include "test_framework.h"
#include "tak_rules.h"
#include "test_hpi_builder.h"
#include "tak_battle_config.h"
#include "tak_cob_vm.h"
#include "tak_features.h"
#include "tak_fog.h"
#include "tak_rules.h"
#include "tak_hud.h"
#include "tak_ingame.h"
#include "tak_memory.h"
#include "tak_moveinfo.h"
#include "tak_occupancy.h"
#include "tak_pathing.h"
#include "tak_savegame.h"
#include "tak_shot_path.h"
#include "tak_terrain.h"
#include "tak_sim_hash.h"
#include "tak_sim_rand.h"
#include "tak_unit.h"
#include "tak_view_shake.h"
#include "tak_world.h"
#include "tak_economy.h"

#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define LF_TILES  192
#define LF_GROUND 64

enum { LF_ARCHER = 0, LF_BOLT, LF_FIREBALL, LF_LIGHTNING, LF_FLAME, LF_SIEGE,
       LF_TARGET, LF_WALL, LF_SPELL, LF_THROUGH, LF_SEABOLT, LF_LONGBOW,
       LF_VICTIM, LF_SWORD, LF_SPOTTER, LF_KEEP, LF_TOWER, LF_KING, LF_QUICK,
       LF_SPLASH, LF_POST, LF_BONE, LF_STAFF, LF_BOWBLADE, LF_VETERAN,
       LF_HOLDER, LF_ROVER, LF_PICKER, LF_SEEKER, LF_SEEKFAR, LF_ROAMER,
       LF_FLYPICK, LF_BLADEPICK, LF_BROAD, LF_SWIRL, LF_CANNON, LF_TORCH,
       LF_SWEEPER, LF_BOMBER, LF_STURDY, LF_TWISTER, LF_TORNADO,
       LF_ROVEROAM, LF_HAWK, LF_MASON, LF_FREEZER, LF_ICEMAN, LF_BREATHER,
       LF_TURRET, LF_STUNNER, LF_RADAR, LF_JAMMER, LF_PRIEST, LF_PATIENT, LF_SHAMAN, LF_FIRE,
       LF_SLOWBLADE, LF_BLADEROAM, LF_PICKY, LF_STONE, LF_TRACKER, LF_TWOBOW,
       LF_GUIDED, LF_UNGUIDED, LF_BEACON, LF_SWITCHSTUN, LF_STUNFIRST, LF_TRISTUN,
       LF_DEF_COUNT };

/* The shooter stands west of the target on one row of cells. */
#define LF_SX   800
#define LF_TX   1200
#define LF_ROW  1608

static void lf_fill(UnitDef *d, const char *name, float velocity, int health) {
    memset(d, 0, sizeof(*d));
    strncpy(d->unitname, name, sizeof(d->unitname) - 1);
    strncpy(d->display_name, name, sizeof(d->display_name) - 1);
    strncpy(d->movement_class, velocity > 0.0f ? "TESTSMALL" : "",
            sizeof(d->movement_class) - 1);
    d->max_health = health;
    d->sight_distance = 250;
    d->max_velocity = velocity;
    d->acceleration = velocity / 4.0f;
    d->brake_rate = velocity / 2.0f;
    d->turn_rate = 4000.0f;
    d->max_slope = 30;
    d->bmcode = velocity > 0.0f ? 1 : 0;
    d->cap_flags = velocity > 0.0f ? (UNIT_CAP_MOVE | UNIT_CAP_STOP) : 0;
    d->footprint_x = 1;
    d->footprint_z = 1;
    /* A model 30 px tall, what a bake would have found. */
    d->body_span_set = 1;
    d->body_bottom_px = 0;
    d->body_top_px = 30;
}

static UnitWeapon *lf_weapon(UnitDef *d, const char *name, const char *type,
                             int velocity, int range, int damage) {
    UnitWeapon *w = &d->weapons[d->num_weapons++];
    memset(w, 0, sizeof(*w));
    strncpy(w->name, name, sizeof(w->name) - 1);
    strncpy(w->type, type, sizeof(w->type) - 1);
    w->velocity_pps = velocity;
    w->range = range;
    w->damage = damage;
    w->reload_ticks = 600;
    w->burst_rate_ticks = 1;
    w->gravity_adjust = 1.0f;
    w->explosion_idx = -1;
    w->shadow_sprite = -1;
    w->rain_sprite = -1;
    for (int k = 0; k < 3; k++) w->radius_sprite[k] = -1;
    w->emit_ticks = 20;
    return w;
}

static void lf_heights(GameWorld *w, int x0, int x1, int y0, int y1, int h) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            w->tnt.heightmap[y * w->tnt.height_w + x] = (uint8_t)h;
}

/* The feature defs: index 0 is the rock every older case places. */
enum { FD_ROCK = 0, FD_TREE, FD_TREEDEAD, FD_SMUDGE, FD_TREEBURNT, FD_WALL,
       FD_WALLA, FD_WALLB, FD_LONGTREE, FD_ICE, FD_COUNT };

static void lf_feature(FeatureDef *f, const char *name, int fp, int height,
                       int blocking, int damage, const char *dead) {
    memset(f, 0, sizeof(*f));
    strncpy(f->name, name, sizeof(f->name) - 1);
    strncpy(f->filename, "testscenery", sizeof(f->filename) - 1);
    strncpy(f->seqname, name, sizeof(f->seqname) - 1);
    strncpy(f->feature_dead, dead, sizeof(f->feature_dead) - 1);
    f->footprint_x = fp;
    f->footprint_z = fp;
    f->height = height;
    f->blocking = blocking;
    f->damage = damage;
}

static void lf_release_script(void);

static GameWorld *lf_world(int line_of_sight, int fog) {
    lf_release_script();
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = line_of_sight;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    cfg.players[2].kind = TAK_SLOT_HUMAN;
    /* Seats one and three are allies. */
    cfg.players[0].team = 1;
    cfg.players[1].team = 2;
    cfg.players[2].team = 1;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = LF_TILES * 16;
    w->map_pixels_h = LF_TILES * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = 0;
    w->tnt.width_tiles = LF_TILES;
    w->tnt.height_tiles = LF_TILES;
    w->tnt.height_w = LF_TILES + 1;
    w->tnt.height_h = LF_TILES + 1;
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    w->tnt.heightmap = (uint8_t *)tak_malloc(hn);
    if (!w->tnt.heightmap) return NULL;
    memset(w->tnt.heightmap, LF_GROUND, hn);
    memset(&w->moveinfo, 0, sizeof(w->moveinfo));
    w->moveinfo.count = 1;
    strncpy(w->moveinfo.classes[0].name, "TESTSMALL", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[0].footprint_x = 2;
    w->moveinfo.classes[0].footprint_z = 2;
    w->moveinfo.classes[0].max_slope = 255;
    if (!Occ_Ensure(w)) return NULL;
    if (fog && Fog_Init(w) != 0) return NULL;
    TAK_PathCacheReset();
    World_MarkLoaded();

    UnitDef defs[LF_DEF_COUNT];
    /* An archer's low arc, a bowman's numbers. */
    lf_fill(&defs[LF_ARCHER], "TESTBOW", 1.2f, 300);
    UnitWeapon *wp = lf_weapon(&defs[LF_ARCHER], "TESTARROW", "Ballistic", 450, 550, 40);
    wp->is_gravity = 1;
    /* A plain Line of Sight bolt flies straight. */
    lf_fill(&defs[LF_BOLT], "TESTBOLT", 1.2f, 300);
    lf_weapon(&defs[LF_BOLT], "TESTBOLTW", "Line of Sight", 500, 550, 40);
    /* A mage's fireball: the same class of shot, paid for in mana. */
    lf_fill(&defs[LF_FIREBALL], "TESTMAGE", 1.2f, 300);
    wp = lf_weapon(&defs[LF_FIREBALL], "TESTFIREB", "Line of Sight", 400, 550, 60);
    strncpy(wp->weapon_art, "fireball", sizeof(wp->weapon_art) - 1);
    lf_fill(&defs[LF_LIGHTNING], "TESTZAP", 1.2f, 300);
    wp = lf_weapon(&defs[LF_LIGHTNING], "TESTZAPW", "Line of Sight", 2000, 550, 50);
    strncpy(wp->subtype, "lightning", sizeof(wp->subtype) - 1);
    wp->los_kind = 1;
    wp->is_los = 1;
    lf_fill(&defs[LF_FLAME], "TESTFLAME", 1.2f, 300);
    wp = lf_weapon(&defs[LF_FLAME], "TESTFLAMW", "Line of Sight", 300, 550, 50);
    strncpy(wp->subtype, "fire", sizeof(wp->subtype) - 1);
    wp->los_kind = 2;
    wp->is_los = 1;
    wp->emit_ticks = 90;    /* 45 frames drawn */
    /* A catapult throwing high over what stands in front. */
    lf_fill(&defs[LF_SIEGE], "TESTPULT", 0.0f, 600);
    defs[LF_SIEGE].bmcode = 1;
    wp = lf_weapon(&defs[LF_SIEGE], "TESTROCK", "Ballistic", 330, 800, 80);
    wp->is_gravity = 1;
    wp->lob_preferred = 1;
    lf_fill(&defs[LF_TARGET], "TESTDUMMY", 1.2f, 1000);
    /* A wall, two cells square and 40 px tall. */
    lf_fill(&defs[LF_WALL], "TESTWALL", 0.0f, 500);
    defs[LF_WALL].footprint_x = 2;
    defs[LF_WALL].footprint_z = 2;
    defs[LF_WALL].is_feature = 1;
    defs[LF_WALL].body_top_px = 40;
    lf_fill(&defs[LF_SPELL], "TESTWAVE", 1.2f, 300);
    wp = lf_weapon(&defs[LF_SPELL], "TESTWAVEW", "Remote Effect", 400, 550, 40);
    wp->path_free = 1;
    lf_fill(&defs[LF_THROUGH], "TESTMIND", 1.2f, 300);
    wp = lf_weapon(&defs[LF_THROUGH], "TESTTHRU", "Line of Sight", 500, 550, 40);
    wp->units_only = 1;
    lf_fill(&defs[LF_SEABOLT], "TESTHARP", 1.2f, 300);
    wp = lf_weapon(&defs[LF_SEABOLT], "TESTHARPW", "Line of Sight", 500, 550, 40);
    wp->water_weapon = 1;
    lf_fill(&defs[LF_LONGBOW], "TESTLONG", 1.2f, 300);
    lf_weapon(&defs[LF_LONGBOW], "TESTLONGW", "Line of Sight", 500, 750, 40);
    /* The archer the report is about: it outreaches its own sight. */
    lf_fill(&defs[LF_VICTIM], "TESTVICT", 1.2f, 1000);
    defs[LF_VICTIM].sight_distance = 0;
    lf_weapon(&defs[LF_VICTIM], "TESTVICW", "Line of Sight", 500, 550, 40);
    lf_fill(&defs[LF_SWORD], "TESTBLADE", 1.2f, 1000);
    defs[LF_SWORD].sight_distance = 0;
    defs[LF_SWORD].leash_length = 500;
    lf_weapon(&defs[LF_SWORD], "TESTSWORD", "Melee", 0, 40, 40);
    lf_fill(&defs[LF_SPOTTER], "TESTSCOUT", 1.2f, 100);
    /* A keep seven cells square. */
    lf_fill(&defs[LF_KEEP], "TESTKEEP", 0.0f, 2000);
    defs[LF_KEEP].footprint_x = 7;
    defs[LF_KEEP].footprint_z = 7;
    defs[LF_KEEP].body_top_px = 80;
    /* A watch tower: reach 500 and nothing inside 180. */
    lf_fill(&defs[LF_TOWER], "TESTTOWER", 0.0f, 2000);
    defs[LF_TOWER].footprint_x = 2;
    defs[LF_TOWER].footprint_z = 2;
    defs[LF_TOWER].body_top_px = 60;
    wp = lf_weapon(&defs[LF_TOWER], "TESTTOWW", "Line of Sight", 500, 500, 40);
    wp->min_range = 180;
    /* A monarch that builds, sees the default 256 and reaches 500. */
    lf_fill(&defs[LF_KING], "TESTKING", 1.2f, 3000);
    defs[LF_KING].sight_distance = 0;
    defs[LF_KING].commander = 1;
    defs[LF_KING].cap_flags |= UNIT_CAP_BUILDER;
    defs[LF_KING].worker_time = 10.0f;
    lf_weapon(&defs[LF_KING], "TESTKINGW", "Line of Sight", 500, 500, 40);
    /* A bolt that reloads in half a second. */
    lf_fill(&defs[LF_QUICK], "TESTQUICK", 1.2f, 300);
    wp = lf_weapon(&defs[LF_QUICK], "TESTQUICKW", "Line of Sight", 500, 550, 40);
    wp->reload_ticks = 30;
    /* A bolt that splashes. */
    lf_fill(&defs[LF_SPLASH], "TESTSPLASH", 1.2f, 300);
    wp = lf_weapon(&defs[LF_SPLASH], "TESTSPLASW", "Line of Sight", 400, 550, 40);
    wp->area_of_effect = 48;
    wp->edge_effectiveness = 1.0f;

    /* A post one cell square with no weapon. As a structure it can be
     * neither stoned nor frozen. */
    lf_fill(&defs[LF_POST], "TESTPOST", 0.0f, 1000);
    defs[LF_POST].cant_be_stoned = 1;
    defs[LF_POST].cant_be_frozen = 1;

    /* A thrown bone that is a melee weapon by its type alone, reach 50
     * like the goblin's. */
    lf_fill(&defs[LF_BONE], "TESTGOBLIN", 1.2f, 1000);
    lf_weapon(&defs[LF_BONE], "TESTBONE", "Melee", 0, 50, 40);
    /* A staff with no speed and a long reach that is not a melee type. */
    lf_fill(&defs[LF_STAFF], "TESTSTAFF", 1.2f, 1000);
    lf_weapon(&defs[LF_STAFF], "TESTSTAFFW", "", 0, 100, 40);
    /* A shot whose name reads like a blade. */
    lf_fill(&defs[LF_BOWBLADE], "TESTBOWBLD", 1.2f, 1000);
    wp = lf_weapon(&defs[LF_BOWBLADE], "TESTSWORDBOW", "Ballistic", 450, 300, 40);
    wp->is_gravity = 1;
    /* A blade that ranks: one kill of its kind is a level. */
    lf_fill(&defs[LF_VETERAN], "TESTVET", 1.2f, 100000);
    defs[LF_VETERAN].kill_xp_value = 10;
    lf_weapon(&defs[LF_VETERAN], "TESTVETW", "Melee", 0, 40, 100);
    /* An archer that holds position, and one that maneuvers. */
    lf_fill(&defs[LF_HOLDER], "TESTHOLD", 1.2f, 1000);
    defs[LF_HOLDER].has_standing_order = 1;
    defs[LF_HOLDER].standing_order = UNIT_AGGRO_DEFENSIVE;
    defs[LF_HOLDER].leash_length = 500;
    lf_weapon(&defs[LF_HOLDER], "TESTHOLDW", "Line of Sight", 500, 200, 1);
    lf_fill(&defs[LF_ROVER], "TESTROVE", 1.2f, 1000);
    defs[LF_ROVER].has_standing_order = 1;
    defs[LF_ROVER].standing_order = UNIT_AGGRO_OFFENSIVE;
    defs[LF_ROVER].leash_length = 500;
    lf_weapon(&defs[LF_ROVER], "TESTROVEW", "Line of Sight", 500, 200, 1);
    /* An archer that draws its targets at random and barely scratches. */
    lf_fill(&defs[LF_PICKER], "TESTPICK", 1.2f, 1000);
    defs[LF_PICKER].fire_at_will_random = 1;
    wp = lf_weapon(&defs[LF_PICKER], "TESTPICKW", "Line of Sight", 500, 400, 1);
    wp->reload_ticks = 30;
    /* The random picker with canfly, and a melee one that sees 250. */
    defs[LF_FLYPICK] = defs[LF_PICKER];
    strncpy(defs[LF_FLYPICK].unitname, "TESTFLYPICK", sizeof(defs[LF_FLYPICK].unitname) - 1);
    defs[LF_FLYPICK].can_fly = 1;
    lf_fill(&defs[LF_BLADEPICK], "TESTBLADEPICK", 1.2f, 1000);
    defs[LF_BLADEPICK].fire_at_will_random = 1;
    wp = lf_weapon(&defs[LF_BLADEPICK], "TESTBLADEPW", "Melee", 0, 40, 1);
    wp->reload_ticks = 30;
    /* The same with no leash, and one too slow to reach anything soon. */
    lf_fill(&defs[LF_BLADEROAM], "TESTBLADEROAM", 1.2f, 1000);
    defs[LF_BLADEROAM].fire_at_will_random = 1;
    defs[LF_BLADEROAM].roams = 1;
    lf_weapon(&defs[LF_BLADEROAM], "TESTBLADERW", "Melee", 0, 40, 1);
    defs[LF_SLOWBLADE] = defs[LF_BLADEROAM];
    strncpy(defs[LF_SLOWBLADE].unitname, "TESTSLOWBLADE", sizeof(defs[LF_SLOWBLADE].unitname) - 1);
    defs[LF_SLOWBLADE].max_velocity = 0.005f;
    defs[LF_SLOWBLADE].acceleration = 0.005f;
    /* A weapon that does nothing to one kind of body, and that body. */
    lf_fill(&defs[LF_PICKY], "TESTPICKY", 1.2f, 1000);
    wp = lf_weapon(&defs[LF_PICKY], "TESTPICKYW", "Line of Sight", 500, 400, 10);
    strncpy(wp->damage_scales[0].category, "STONE", sizeof(wp->damage_scales[0].category) - 1);
    wp->damage_scale_count = 1;
    lf_fill(&defs[LF_STONE], "TESTSTONE", 0.0f, 1000);
    strncpy(defs[LF_STONE].damage_category, "STONE", sizeof(defs[LF_STONE].damage_category) - 1);
    /* A tower with two bows, the second no use on stone. */
    lf_fill(&defs[LF_TWOBOW], "TESTTWOBOW", 0.0f, 2000);
    lf_weapon(&defs[LF_TWOBOW], "TESTTWOB1", "Line of Sight", 500, 500, 40);
    wp = lf_weapon(&defs[LF_TWOBOW], "TESTTWOB2", "Line of Sight", 500, 500, 40);
    strncpy(wp->damage_scales[0].category, "STONE", sizeof(wp->damage_scales[0].category) - 1);
    wp->damage_scale_count = 1;
    /* A bolt on a unit that turns its body onto what it shoots. */
    lf_fill(&defs[LF_TRACKER], "TESTTRACK", 1.2f, 1000);
    defs[LF_TRACKER].turn_in_place_rate = 2300.0f;
    wp = lf_weapon(&defs[LF_TRACKER], "TESTTRACKW", "Line of Sight", 500, 400, 1);
    wp->aim_tolerance = 1024;
    /* A Fire Swirl's guided shot, turnrate 200, and one with none. */
    lf_fill(&defs[LF_GUIDED], "TESTGUIDE", 1.2f, 300);
    wp = lf_weapon(&defs[LF_GUIDED], "TESTGUIDEW", "Guided", 350, 1200, 40);
    wp->turn_rate = 200;
    defs[LF_UNGUIDED] = defs[LF_GUIDED];
    strncpy(defs[LF_UNGUIDED].unitname, "TESTUNGUIDE", sizeof(defs[LF_UNGUIDED].unitname) - 1);
    defs[LF_UNGUIDED].weapons[0].turn_rate = 0;
    /* Maneuvering archers that take the nearest, one on a short leash,
     * one on a long one, and one that roams. They creep, so the dummy
     * behind stays the nearer for the whole run. */
    lf_fill(&defs[LF_SEEKER], "TESTSEEK", 0.02f, 1000);
    defs[LF_SEEKER].sight_distance = 700;
    wp = lf_weapon(&defs[LF_SEEKER], "TESTSEEKW", "Line of Sight", 500, 200, 1);
    wp->reload_ticks = 30;
    defs[LF_SEEKFAR] = defs[LF_SEEKER];
    strncpy(defs[LF_SEEKFAR].unitname, "TESTSEEKFAR", sizeof(defs[LF_SEEKFAR].unitname) - 1);
    defs[LF_SEEKFAR].leash_length = 1000;
    defs[LF_ROAMER] = defs[LF_SEEKER];
    strncpy(defs[LF_ROAMER].unitname, "TESTROAM", sizeof(defs[LF_ROAMER].unitname) - 1);
    defs[LF_ROAMER].roams = 1;

    /* A dummy whose model reaches 24 px either side of its centre. */
    lf_fill(&defs[LF_BROAD], "TESTBROAD", 1.2f, 1000);
    defs[LF_BROAD].body_min_x_px = -24;
    defs[LF_BROAD].body_max_x_px = 24;
    /* A bolt whose areaofeffect is under 17, the Fire Swirl's 10. */
    lf_fill(&defs[LF_SWIRL], "TESTSWIRL", 1.2f, 300);
    wp = lf_weapon(&defs[LF_SWIRL], "TESTSWIRLW", "Line of Sight", 400, 550, 40);
    wp->area_of_effect = 10;
    wp->edge_effectiveness = 1.0f;
    /* A cannoneer's ball, a fire mage's flame and a sweeping wave. */
    lf_fill(&defs[LF_CANNON], "TESTCANNON", 1.2f, 300);
    wp = lf_weapon(&defs[LF_CANNON], "TESTCANNONW", "Ballistic", 300, 550, 2000);
    wp->area_of_effect = 90;
    lf_fill(&defs[LF_TORCH], "TESTTORCH", 1.2f, 300);
    wp = lf_weapon(&defs[LF_TORCH], "TESTTORCHW", "Line of Sight", 400, 550, 50);
    wp->area_of_effect = 32;
    wp->fire_starter = 1;
    lf_fill(&defs[LF_SWEEPER], "TESTSWEEP", 1.2f, 300);
    wp = lf_weapon(&defs[LF_SWEEPER], "TESTSWEEPW", "Remote Effect", 400, 550, 2000);
    wp->area_of_effect = 90;
    wp->units_only = 1;

    /* A unit that bursts as it dies, a cannon ball's 2000 over 96 px of
     * area with no falloff, and a sandbag that soaks blasts. */
    lf_fill(&defs[LF_BOMBER], "TESTBOMBER", 1.2f, 30);
    wp = lf_weapon(&defs[LF_BOMBER], "TESTDIE", "Ballistic", 300, 0, 2000);
    wp->area_of_effect = 96;
    wp->edge_effectiveness = 1.0f;
    defs[LF_BOMBER].death_weapons[0] = *wp;
    defs[LF_BOMBER].death_weapon_set = 1;
    defs[LF_BOMBER].num_weapons = 0;
    lf_fill(&defs[LF_STURDY], "TESTSTURDY", 1.2f, 100000);
    /* The Tornado's numbers: weaponvelocity 45, a run of 9 seconds that
     * turns every 2, areaofeffect 30, no art. The twister never turns,
     * the tornado turns by up to 5 px a frame. */
    for (int k = LF_TWISTER; k <= LF_TORNADO; k++) {
        lf_fill(&defs[k], k == LF_TWISTER ? "TESTTWISTER" : "TESTTORNADO", 1.2f, 300);
        wp = lf_weapon(&defs[k], "TESTWANDER", "Wandering", 45, 150, 200);
        wp->area_of_effect = 30;
        wp->path_free = 1;
        wp->is_wandering = 1;
        wp->wander_steps = 1;
        wp->wander_step_fp = 98304;
        wp->wander_duration = 270;
        wp->wander_every = 60;
        wp->wander_max_variation = k == LF_TWISTER ? 0 : 5;
        for (int a = 0; a < 3; a++) wp->wander_art[a] = -1;
    }

    /* The maneuvering archer again, roaming. */
    defs[LF_ROVEROAM] = defs[LF_ROVER];
    strncpy(defs[LF_ROVEROAM].unitname, "TESTROVEROAM", sizeof(defs[LF_ROVEROAM].unitname) - 1);
    defs[LF_ROVEROAM].has_standing_order = 0;
    defs[LF_ROVEROAM].roams = 1;
    /* An unarmed flyer, and a builder with no weapon that sees 250. */
    lf_fill(&defs[LF_HAWK], "TESTHAWK", 2.0f, 500);
    defs[LF_HAWK].can_fly = 1;
    defs[LF_HAWK].cruise_alt = 100;
    lf_fill(&defs[LF_MASON], "TESTMASON", 1.2f, 500);
    defs[LF_MASON].cap_flags |= UNIT_CAP_BUILDER;
    defs[LF_MASON].worker_time = 10.0f;
    /* A freeze beam, and a walker that freezes into TESTICE. */
    lf_fill(&defs[LF_FREEZER], "TESTFREEZE", 1.2f, 300);
    wp = lf_weapon(&defs[LF_FREEZER], "TESTFREEZEW", "Line of Sight", 800, 550, 1);
    strncpy(wp->subtype, "turntofrozen", sizeof(wp->subtype) - 1);
    wp->mind_control = UNIT_SPELL_FROZEN;
    wp->los_kind = 3;
    wp->is_los = 1;
    wp->reload_ticks = 30;
    lf_fill(&defs[LF_ICEMAN], "TESTICEMAN", 1.2f, 1000);
    strncpy(defs[LF_ICEMAN].frozen, "TESTICE", sizeof(defs[LF_ICEMAN].frozen) - 1);
    {
        /* The quad a shot of the mind control family must meet. */
        const int32_t q[4][2] = { { -12 * 65536, 12 * 65536 }, { 12 * 65536, 12 * 65536 },
                                  { 12 * 65536, -12 * 65536 }, { -12 * 65536, -12 * 65536 } };
        memcpy(defs[LF_ICEMAN].body_quad, q, sizeof(q));
        defs[LF_ICEMAN].body_quad_set = 1;
    }
    /* A flame breather that turns in place, and a turret on wheels
     * that does not. */
    lf_fill(&defs[LF_BREATHER], "TESTBREATH", 1.2f, 300);
    defs[LF_BREATHER].turn_in_place_rate = 750.0f;
    wp = lf_weapon(&defs[LF_BREATHER], "TESTBREATHW", "Line of Sight", 300, 255, 50);
    strncpy(wp->subtype, "fire", sizeof(wp->subtype) - 1);
    wp->los_kind = 2;
    wp->is_los = 1;
    wp->emit_ticks = 90;
    wp->aim_tolerance = 1024;
    lf_fill(&defs[LF_TURRET], "TESTTORTOISE", 1.2f, 300);
    lf_weapon(&defs[LF_TURRET], "TESTTORTW", "Line of Sight", 500, 550, 40);
    /* A stun bolt that holds for 300 frames. */
    lf_fill(&defs[LF_STUNNER], "TESTSTUN", 1.2f, 300);
    wp = lf_weapon(&defs[LF_STUNNER], "TESTSTUNW", "Line of Sight", 500, 550, 300);
    strncpy(wp->damage_type, "paralyzer", sizeof(wp->damage_type) - 1);
    wp->paralyzer = 1;
    wp->reload_ticks = 30;
    /* A Lighthouse's numbers: a fixed stunner throwing a 125 frame hold
     * every 2.4 s to 480 px. */
    lf_fill(&defs[LF_BEACON], "TESTBEACON", 0.0f, 3000);
    defs[LF_BEACON].sight_distance = 650;
    wp = lf_weapon(&defs[LF_BEACON], "TESTBEACONW", "Ballistic", 695, 480, 125);
    wp->is_gravity = 1;
    strncpy(wp->damage_type, "paralyzer", sizeof(wp->damage_type) - 1);
    wp->paralyzer = 1;
    wp->reload_ticks = 144;
    /* A slow walker that switches weapons, a bolt first and a stun second,
     * as the Grenadier and the Paralyze Arrow archer carry them. */
    lf_fill(&defs[LF_SWITCHSTUN], "TESTSWSTUN", 0.3f, 300);
    defs[LF_SWITCHSTUN].sight_distance = 700;
    defs[LF_SWITCHSTUN].roams = 1;
    defs[LF_SWITCHSTUN].cap_flags |= UNIT_CAP_W_SWITCH;
    lf_weapon(&defs[LF_SWITCHSTUN], "TESTSWBOLT", "Line of Sight", 500, 150, 40);
    wp = lf_weapon(&defs[LF_SWITCHSTUN], "TESTSWSTUNW", "Line of Sight", 500, 150, 300);
    strncpy(wp->damage_type, "paralyzer", sizeof(wp->damage_type) - 1);
    wp->paralyzer = 1;
    wp->reload_ticks = 60;
    /* The same walker with the stun first and the bolt second. */
    lf_fill(&defs[LF_STUNFIRST], "TESTSTUNFIRST", 0.3f, 300);
    defs[LF_STUNFIRST].sight_distance = 700;
    defs[LF_STUNFIRST].roams = 1;
    defs[LF_STUNFIRST].cap_flags |= UNIT_CAP_W_SWITCH;
    wp = lf_weapon(&defs[LF_STUNFIRST], "TESTSFSTUNW", "Line of Sight", 500, 150, 300);
    strncpy(wp->damage_type, "paralyzer", sizeof(wp->damage_type) - 1);
    wp->paralyzer = 1;
    wp = lf_weapon(&defs[LF_STUNFIRST], "TESTSFBOLT", "Line of Sight", 500, 150, 40);
    wp->reload_ticks = 60;
    /* A walker that does not switch, two bolts and a stun third. */
    lf_fill(&defs[LF_TRISTUN], "TESTTRISTUN", 0.3f, 300);
    defs[LF_TRISTUN].sight_distance = 700;
    defs[LF_TRISTUN].roams = 1;
    lf_weapon(&defs[LF_TRISTUN], "TESTTSBOLT", "Line of Sight", 500, 150, 40);
    lf_weapon(&defs[LF_TRISTUN], "TESTTSBOLT2", "Line of Sight", 500, 150, 40);
    wp = lf_weapon(&defs[LF_TRISTUN], "TESTTSSTUNW", "Line of Sight", 500, 150, 300);
    strncpy(wp->damage_type, "paralyzer", sizeof(wp->damage_type) - 1);
    wp->paralyzer = 1;
    /* A scout that sees 100 px and has radar to 600, and a radar
     * jammer reaching 150 as a mod could make one. */
    lf_fill(&defs[LF_RADAR], "TESTRADAR", 1.2f, 300);
    defs[LF_RADAR].sight_distance = 100;
    defs[LF_RADAR].radar_distance = 600;
    lf_fill(&defs[LF_JAMMER], "TESTJAM", 1.2f, 300);
    defs[LF_JAMMER].sight_distance = 100;
    defs[LF_JAMMER].radar_jam_distance = 150;
    /* An acolyte's healing, a unit 1000 build work deep that costs 100 to
     * build, and a shaman's armour and attack, all as the files have them. */
    lf_fill(&defs[LF_PRIEST], "TESTPRIEST", 1.2f, 1000);
    defs[LF_PRIEST].auras[UNIT_AURA_JOY] = (UnitAura){ 250.0f, 200, 0.6f, 0 };
    lf_fill(&defs[LF_PATIENT], "TESTPATIENT", 1.2f, 1000);
    defs[LF_PATIENT].buildtime = 1000.0f;
    defs[LF_PATIENT].build_cost = 100;
    lf_fill(&defs[LF_SHAMAN], "TESTSHAMAN", 1.2f, 1000);
    defs[LF_SHAMAN].auras[UNIT_AURA_ARMOR] = (UnitAura){ 1.2f, 200, 0.1f, 0 };
    defs[LF_SHAMAN].auras[UNIT_AURA_ATTACK] = (UnitAura){ 1.2f, 200, 0.1f, 0 };
    /* A Sacred Fire: onoffable, no gate. */
    lf_fill(&defs[LF_FIRE], "TESTFIRE", 0.0f, 1000);
    defs[LF_FIRE].onoffable = 1;
    defs[LF_FIRE].auras[UNIT_AURA_JOY] = (UnitAura){ 45.0f, 90, 1.0f, 0 };

    FeatureDef fdefs[FD_COUNT];
    memset(fdefs, 0, sizeof fdefs);
    lf_feature(&fdefs[FD_ROCK], "TESTROCK", 2, 60, 1, 3000, "");
    fdefs[FD_ROCK].indestructible = 1;
    strncpy(fdefs[FD_ROCK].category, "rocks", sizeof(fdefs[FD_ROCK].category) - 1);
    lf_feature(&fdefs[FD_TREE], "TESTTREE", 1, 100, 1, 1000, "TESTTREEDEAD");
    strncpy(fdefs[FD_TREE].feature_burnt, "TESTTREEBURNT", 39);
    fdefs[FD_TREE].flamable = 1;
    fdefs[FD_TREE].spread_chance = 100;
    fdefs[FD_TREE].spark_time = 150;
    lf_feature(&fdefs[FD_TREEDEAD], "TESTTREEDEAD", 1, 60, 1, 500, "TESTSMUDGE");
    lf_feature(&fdefs[FD_SMUDGE], "TESTSMUDGE", 1, 0, 0, 0, "");
    fdefs[FD_SMUDGE].indestructible = 1;
    lf_feature(&fdefs[FD_TREEBURNT], "TESTTREEBURNT", 1, 60, 1, 200, "TESTSMUDGE");
    lf_feature(&fdefs[FD_WALL], "TESTWALL", 2, 60, 1, 12000, "TESTWALLA");
    lf_feature(&fdefs[FD_WALLA], "TESTWALLA", 2, 30, 1, 9000, "TESTWALLB");
    lf_feature(&fdefs[FD_WALLB], "TESTWALLB", 2, 0, 0, 2000, "");
    fdefs[FD_WALLB].indestructible = 1;
    for (int k = FD_WALL; k <= FD_WALLB; k++)
        strncpy(fdefs[k].category, "walls", sizeof(fdefs[k].category) - 1);
    /* A tree whose burn outlasts its spark, as a mod could author. */
    fdefs[FD_LONGTREE] = fdefs[FD_TREE];
    strncpy(fdefs[FD_LONGTREE].name, "TESTLONGTREE", 39);
    lf_feature(&fdefs[FD_ICE], "TESTICE", 1, 30, 1, 10, "");
    if (Features_DebugSetDefs(fdefs, FD_COUNT) != FD_COUNT) return NULL;
    /* The original's tree: a death of 10 pictures and a burn of 37, two
     * frames each, its flames 30 and 31 (AraTree01, mediflame, megaflame). */
    Features_DebugSetSequence(FD_TREE, 0, 10, 2);
    Features_DebugSetSequence(FD_TREE, 1, 37, 2);
    Features_DebugSetSequence(FD_TREE, 2, 30, 2);
    Features_DebugSetSequence(FD_TREE, 3, 31, 2);
    Features_DebugSetSequence(FD_TREEDEAD, 0, 10, 2);
    Features_DebugSetSequence(FD_WALL, 0, 10, 2);
    Features_DebugSetSequence(FD_WALLA, 0, 10, 2);
    Features_DebugSetSequence(FD_LONGTREE, 1, 200, 2);
    /* Sight reads the same model top the span gives. */
    for (int i = 0; i < LF_DEF_COUNT; i++) defs[i].model_top16 = defs[i].body_top_px * 65536;
    if (Units_DebugSetDefs(defs, LF_DEF_COUNT) != LF_DEF_COUNT) return NULL;
    if (Units_DebugSetYardmap(LF_WALL, "oooo") != 0) return NULL;
    if (Units_DebugSetYardmap(LF_KEEP,
            "ooooooooooooooooooooooooooooooooooooooooooooooooo") != 0) return NULL;
    if (Units_DebugSetYardmap(LF_TOWER, "oooo") != 0) return NULL;
    if (Units_DebugSetYardmap(LF_POST, "o") != 0) return NULL;
    Units_SetLocalPlayer(1);
    Fog_SetViewer(1);
    return w;
}

static void lf_end(void) {
    Units_ClearInstances();
    Features_FreeAll();
    World_End(NULL);
    TAK_PathCacheReset();
}

static const Unit *lf_unit(int handle) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    return (handle >= 0 && handle < count) ? &units[handle] : NULL;
}

static int lf_spawn(int def, int player, int32_t x, int32_t y) {
    int h = Units_Spawn(def, player, player - 1, x, y);
    if (h >= 0) Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    return h;
}

/* A ridge across the row, two cells wide at x 992..1024, `rise` px
 * above the plain. */
static void lf_ridge(GameWorld *w, int rise) {
    lf_heights(w, 62, 64, 0, LF_TILES, LF_GROUND + rise);
}

/* Where a shot ended. */
typedef struct LfShot {
    int     fired;
    int     alive_ticks;
    int32_t x, y;
    float   height;
} LfShot;

/* Fire weapon 0 of `shooter` at `target` and follow the shot until it
 * is gone or `ticks` pass. */
static LfShot lf_fire(int shooter, int target, int ticks) {
    LfShot r;
    memset(&r, 0, sizeof r);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    int before = 0;
    Units_GetProjectiles(&before);
    if (!Units_DebugFireAt(shooter, 0, target)) return r;
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int slot = -1;
    for (int i = 0; i < count; i++)
        if (ps[i].alive && ps[i].shooter == shooter) slot = i;
    if (slot < 0) return r;
    r.fired = 1;
    for (int t = 0; t < ticks && ps[slot].alive; t++) {
        Units_TickEngines();
        ps = Units_GetProjectiles(&count);
        r.alive_ticks++;
    }
    r.x = ps[slot].world_x;
    r.y = ps[slot].world_y;
    r.height = ps[slot].height;
    return r;
}

/* ── the cell test ─────────────────────────────────────────────────── */

static int g_lf_ground_unit = -1;
static int lf_ground_cb(void *user, int handle, int owner, int h) {
    (void)user; (void)owner;
    return handle == g_lf_ground_unit && h < 100;
}
static int lf_air_cb(void *user, int32_t x, int32_t y, int h, int owner) {
    (void)user; (void)x; (void)y; (void)h; (void)owner;
    return -1;
}

TEST(the_cell_test_meets_a_unit_then_a_feature_then_the_ground) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    /* A rock 60 tall on cells (70..71, 100..101), a unit on (70, 100). */
    ASSERT(Features_AddInstance(w, 0, 70, 100, 70 * 16 + 16, 100 * 16 + 16, 0, -1) >= 0);
    w->occ[100 * w->occ_w + 70].unit_plus1 = 8;
    w->occ[100 * w->occ_w + 70].owner = 2;
    g_lf_ground_unit = 7;
    TAK_ShotBodies bodies = { lf_ground_cb, lf_air_cb, NULL };
    int u = -1;
    int32_t x = 70 * 16 + 4, y = 100 * 16 + 4;
    ASSERT_EQ_INT(TAK_SHOT_UNIT, ShotPath_Test(w, x, y, 90, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(7, u);
    /* Above the unit's body, under the rock's top. */
    ASSERT_EQ_INT(TAK_SHOT_FEATURE, ShotPath_Test(w, x, y, 110, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(-1, u);
    ASSERT_EQ_INT(TAK_SHOT_FLY, ShotPath_Test(w, x, y, LF_GROUND + 61, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_FEATURE, ShotPath_Test(w, x, y, LF_GROUND + 60, 1, 0, &bodies, &u));
    /* unitsonly passes the rock but not the unit. */
    ASSERT_EQ_INT(TAK_SHOT_FLY,
                  ShotPath_Test(w, x, y, 110, 1, TAK_SHOT_UNITS_ONLY, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_UNIT,
                  ShotPath_Test(w, x, y, 90, 1, TAK_SHOT_UNITS_ONLY, &bodies, &u));
    /* Open ground: flies above its cell's floor, bursts at it. */
    int32_t ox = 40 * 16 + 8, oy = 40 * 16 + 8;
    ASSERT_EQ_INT(TAK_SHOT_FLY, ShotPath_Test(w, ox, oy, LF_GROUND + 1, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_GROUND, ShotPath_Test(w, ox, oy, LF_GROUND, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_BOUNCE,
                  ShotPath_Test(w, ox, oy, LF_GROUND, 1, TAK_SHOT_GROUND_BOUNCE, &bodies, &u));
    /* The floor is the cell's lowest corner. */
    lf_heights(w, 41, 41, 41, 41, LF_GROUND + 20);
    ASSERT_EQ_INT(TAK_SHOT_FLY, ShotPath_Test(w, ox, oy, LF_GROUND + 1, 1, 0, &bodies, &u));
    /* The sea stops a shot above the ground, a water weapon flies on. */
    w->water_height = LF_GROUND + 10;
    ASSERT_EQ_INT(TAK_SHOT_WATER, ShotPath_Test(w, ox, oy, LF_GROUND + 5, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_FLY,
                  ShotPath_Test(w, ox, oy, LF_GROUND + 5, 1, TAK_SHOT_WATER_WEAPON, &bodies, &u));
    w->no_sea_level_trigger = 1;
    ASSERT_EQ_INT(TAK_SHOT_FLY, ShotPath_Test(w, ox, oy, LF_GROUND + 5, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_OFFMAP, ShotPath_Test(w, -1, oy, 200, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(TAK_SHOT_OFFMAP,
                  ShotPath_Test(w, LF_TILES * 16 + 4, oy, 200, 1, 0, &bodies, &u));
    ASSERT_EQ_INT(1, ShotPath_Substeps(0, 0));
    ASSERT_EQ_INT(1, ShotPath_Substeps(16, -9));
    ASSERT_EQ_INT(2, ShotPath_Substeps(-17, 3));
    w->occ[100 * w->occ_w + 70].unit_plus1 = 0;
    lf_end();
}

TEST(a_feature_leaves_its_cells_when_it_goes) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int f = Features_AddInstance(w, 0, 70, 100, 70 * 16 + 16, 100 * 16 + 16, 0, -1);
    ASSERT(f >= 0);
    ASSERT_EQ_INT(61, Features_TopAt(w, 71, 101));
    ASSERT_EQ_INT(0, Features_TopAt(w, 72, 101));
    ASSERT_EQ_INT(0, Features_RemoveInstance(w, f));
    ASSERT_EQ_INT(0, Features_TopAt(w, 71, 101));
    lf_end();
}

/* A feature that goes leaves the cells of its neighbour and of one far
 * off as they were. */
TEST(a_feature_that_goes_leaves_the_others_their_cells) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int a = Features_AddInstance(w, 0, 68, 100, 68 * 16 + 16, 100 * 16 + 16, 0, -1);
    int far = Features_AddInstance(w, 0, 20, 20, 20 * 16 + 16, 20 * 16 + 16, 0, -1);
    int b = Features_AddInstance(w, 0, 70, 101, 70 * 16 + 16, 101 * 16 + 16, 0, -1);
    ASSERT(a >= 0 && far >= 0 && b >= 0);
    ASSERT_EQ_INT(61, Features_TopAt(w, 71, 102));
    ASSERT_EQ_INT(0, Features_RemoveInstance(w, b));
    ASSERT_EQ_INT(61, Features_TopAt(w, 69, 101));
    ASSERT_EQ_INT(0, Features_TopAt(w, 70, 101));
    ASSERT_EQ_INT(0, Features_TopAt(w, 71, 102));
    ASSERT_EQ_INT(61, Features_TopAt(w, 21, 21));
    lf_end();
}

/* ── shots across a hill ───────────────────────────────────────────── */

TEST(an_arrow_over_open_ground_hits) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(t)->health < 1000);
    lf_end();
}

TEST(an_arrow_bursts_on_a_ridge_taller_than_its_arc) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 40);
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    printf("(burst at x %d) ", (int)r.x);
    ASSERT(r.x >= 976 && r.x <= 1024);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

TEST(a_straight_bolt_bursts_on_a_ridge_and_hits_over_flat_ground) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(t)->health < 1000);
    int hurt = lf_unit(t)->health;
    lf_ridge(w, 20);
    r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    printf("(burst at x %d h %d) ", (int)r.x, (int)r.height);
    ASSERT(r.x >= 976 && r.x <= 1024);
    ASSERT_EQ_INT(hurt, lf_unit(t)->health);
    lf_end();
}

TEST(a_fireball_bursts_on_a_ridge) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 20);
    int s = lf_spawn(LF_FIREBALL, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(r.x >= 976 && r.x <= 1024);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

/* A unit right behind a one cell crest is not struck through it: the
 * cell a shot would land in has its say first. Lightning walks in 16 px
 * steps, and every phase of those steps against the crest is tried. */
TEST(a_unit_right_behind_a_one_cell_crest_is_not_struck_through_it) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    /* Cell 62, x 992 to 1008, stands 40 px up, and the post holds
     * cell 63 behind it, 8 to 24 px from every point of the crest. */
    lf_heights(w, 62, 63, 0, LF_TILES, LF_GROUND + 40);
    int t = lf_spawn(LF_POST, 2, 1016, LF_ROW);
    int zap = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW);
    int bolt = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW + 32);
    ASSERT(t >= 0 && zap >= 0 && bolt >= 0);
    ASSERT_EQ_INT(1016, lf_unit(t)->world_x);
    LfShot r = lf_fire(zap, t, 30);
    ASSERT(r.fired);
    printf("(lightning ends at x %d, ", (int)r.x);
    ASSERT(r.x >= 992 && r.x < 1008);
    r = lf_fire(bolt, t, 300);
    ASSERT(r.fired);
    printf("the bolt at x %d) ", (int)r.x);
    ASSERT(r.x >= 976 && r.x < 1008);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

/* A rock thrown high at a unit that walks in under its arc passes over
 * its head: the shot has to reach the target in height too. */
TEST(a_lobbed_rock_passes_over_a_unit_that_walked_under_it) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_SIEGE, 1, LF_SX - 150, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    ASSERT(Units_OrderMove(t, LF_SX, LF_ROW));
    LfShot r = lf_fire(s, t, 400);
    ASSERT(r.fired);
    printf("(landed at x %d, target at x %d) ", (int)r.x,
           (int)lf_unit(t)->world_x);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

TEST(lightning_ends_at_a_rock_in_its_way) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    ASSERT(Features_AddInstance(w, 0, 62, 99, 1008, 1600, 0, -1) >= 0);
    int s = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int beam = -1;
    for (int i = 0; i < count; i++) if (ps[i].alive && ps[i].is_beam) beam = i;
    ASSERT(beam >= 0);
    printf("(ray ends at x %d h %d) ", (int)ps[beam].world_x, (int)ps[beam].height);
    ASSERT(ps[beam].world_x >= 976 && ps[beam].world_x <= 1024);
    /* It stops at the height it reached, not on the ground. */
    ASSERT(ps[beam].height > (float)LF_GROUND);
    ASSERT(ps[beam].height <= (float)(LF_GROUND + 60 + 1));
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

/* The beam a flame just let go, or -1. */
static int lf_beam(void) {
    int count = 0, beam = -1;
    const Projectile *ps = Units_GetProjectiles(&count);
    for (int i = 0; i < count; i++) if (ps[i].alive && ps[i].is_beam) beam = i;
    return beam;
}

/* Ticks until `unit` is first hurt, or -1 within `ticks`. */
static int lf_ticks_to_harm(int unit, int ticks) {
    int hp = lf_unit(unit)->health;
    for (int i = 1; i <= ticks; i++) {
        Units_TickEngines();
        if (lf_unit(unit)->health < hp) return i;
    }
    return -1;
}

/* Ticks a front at 300 px a second takes from the beam's muzzle to
 * (x, y, h), 5 px a tick in 3D. */
static int lf_front_ticks(int beam, int32_t x, int32_t y, float h) {
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    double dx = x - ps[beam].src_x, dy = y - ps[beam].src_y;
    double dz = h - ps[beam].height;
    return (int)ceil(sqrt(dx * dx + dy * dy + dz * dz) / 5.0);
}

/* A flame's harm is a front at weaponvelocity, 300, that lands when it
 * reaches the target's body, and a ridge in its way stops it. */
TEST(a_flame_stops_at_a_ridge_and_reaches_over_open_ground) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_FLAME, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    int beam = lf_beam();
    ASSERT(beam >= 0);
    int front = lf_front_ticks(beam, LF_SX + 300, LF_ROW, (float)LF_GROUND);
    int hit = lf_ticks_to_harm(t, 200);
    printf("(front %d ticks, harm at %d) ", front, hit);
    ASSERT(hit >= front - 8 && hit <= front + 1);
    ASSERT_EQ_INT(950, lf_unit(t)->health);
    for (int i = 0; i < 120; i++) Units_TickEngines();
    lf_ridge(w, 20);
    ASSERT(Units_DebugFireAt(s, 0, t));
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(950, lf_unit(t)->health);
    lf_end();
}

/* A flame at the ground bursts at its aim after its flight at
 * weaponvelocity, a flyer's when its front gets down there, and none past
 * the front's life. */
TEST(a_flame_at_the_ground_bursts_when_it_gets_there) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *fd = (UnitDef *)Units_GetDef(LF_HAWK);
    fd->weapons[0] = Units_GetDef(LF_FLAME)->weapons[0];
    fd->weapons[0].area_of_effect = 96;
    fd->num_weapons = 1;
    int s = lf_spawn(LF_FLAME, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW + 24);
    int far = lf_spawn(LF_TARGET, 2, LF_SX + 500, LF_ROW + 400);
    int h = lf_spawn(LF_HAWK, 1, LF_SX, LF_ROW + 700);
    int under = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW + 724);
    ASSERT(s >= 0 && near >= 0 && far >= 0 && h >= 0 && under >= 0);
    UnitWeapon *fw = (UnitWeapon *)&Units_GetDef(lf_unit(s)->def_idx)->weapons[0];
    fw->area_of_effect = 96;
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireGround(s, 0, LF_SX + 300, LF_ROW));
    int beam = lf_beam();
    ASSERT(beam >= 0);
    int front = lf_front_ticks(beam, LF_SX + 300, LF_ROW, (float)LF_GROUND);
    int hit = lf_ticks_to_harm(near, 200);
    printf("(front %d ticks, burst at %d) ", front, hit);
    ASSERT(hit >= front - 8 && hit <= front + 1);
    ASSERT(Units_DebugFireGround(s, 0, LF_SX + 500, LF_ROW + 400));
    for (int i = 0; i < 200; i++) Units_TickEngines();
    ASSERT_EQ_INT(1000, lf_unit(far)->health);
    ((Unit *)lf_unit(h))->flight_alt = 100.0f;   /* test-only */
    ASSERT(Units_DebugFireGround(h, 0, LF_SX + 200, LF_ROW + 700));
    beam = lf_beam();
    ASSERT(beam >= 0);
    front = lf_front_ticks(beam, LF_SX + 200, LF_ROW + 700, (float)LF_GROUND);
    hit = lf_ticks_to_harm(under, 200);
    printf("(flyer's front %d ticks, burst at %d) ", front, hit);
    ASSERT(front > 44);
    ASSERT(hit >= front - 8 && hit <= front + 1);
    fw->area_of_effect = 0;
    lf_end();
}

/* A front lives emittime less a frame, 440 px at 300, and counts its
 * flight in 3D: past that it dies in the air and harms nothing. */
TEST(a_flame_does_no_harm_past_its_reach) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *fd = (UnitDef *)Units_GetDef(LF_HAWK);
    fd->weapons[0] = Units_GetDef(LF_FLAME)->weapons[0];
    fd->num_weapons = 1;
    int s = lf_spawn(LF_FLAME, 1, LF_SX, LF_ROW);
    int far = lf_spawn(LF_TARGET, 2, LF_SX + 500, LF_ROW);
    int near = lf_spawn(LF_TARGET, 2, LF_SX, LF_ROW + 330);
    int h = lf_spawn(LF_HAWK, 1, LF_SX + 600, LF_ROW + 600);
    int under = lf_spawn(LF_TARGET, 2, LF_SX + 1000, LF_ROW + 600);
    ASSERT(s >= 0 && far >= 0 && near >= 0 && h >= 0 && under >= 0);
    UnitWeapon *fw = (UnitWeapon *)&Units_GetDef(lf_unit(s)->def_idx)->weapons[0];
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, far));
    int beam = lf_beam();
    ASSERT(beam >= 0);
    for (int i = 0; i < 91; i++) Units_TickEngines();
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    ASSERT(ps[beam].alive && ps[beam].is_beam);
    ASSERT(ps[beam].speed_ppt == 0.0f && ps[beam].vel_up_ppt == 0.0f);
    printf("(front died at %d px) ", (int)(ps[beam].world_x - LF_SX));
    ASSERT(ps[beam].world_x >= LF_SX + 425 && ps[beam].world_x <= LF_SX + 470);
    ((Unit *)lf_unit(h))->flight_alt = 380.0f;   /* test-only: 550 px off */
    ASSERT(Units_DebugFireAt(h, 0, under));
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(1000, lf_unit(far)->health);
    ASSERT_EQ_INT(1000, lf_unit(under)->health);
    /* The life follows emittime: 330 px is reached with 45 frames, not 30. */
    ASSERT(Units_DebugFireAt(s, 0, near));
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(950, lf_unit(near)->health);
    fw->emit_ticks = 60;   /* test-only */
    ASSERT(Units_DebugFireAt(s, 0, near));
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(950, lf_unit(near)->health);
    fw->emit_ticks = 90;
    lf_end();
}

/* The front flies at the point it was aimed at: a target that steps off
 * the line is missed, a unit that steps into it takes the harm, and a
 * front whose caster dies goes no further. */
TEST(a_flame_meets_what_is_on_its_line_when_it_gets_there) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_FLAME, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
    int wk = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW + 200);
    ASSERT(s >= 0 && t >= 0 && wk >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    int beam = lf_beam();
    ASSERT(beam >= 0);
    ((Unit *)lf_unit(t))->world_y += 64;   /* test-only: it stepped aside */
    for (int i = 0; i < 15; i++) Units_TickEngines();
    ((Unit *)lf_unit(wk))->world_y = LF_ROW;   /* test-only: it walked in */
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(950, lf_unit(wk)->health);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    ASSERT(ps[beam].world_x >= LF_SX + 160 && ps[beam].world_x <= LF_SX + 224);
    ((Unit *)lf_unit(wk))->world_y = LF_ROW + 400;   /* test-only */
    ASSERT(Units_DebugFireAt(s, 0, t));
    for (int i = 0; i < 10; i++) Units_TickEngines();
    ASSERT(Units_ScriptKill(s));
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

/* ── shots through a wall ──────────────────────────────────────────── */

TEST(an_enemy_wall_takes_the_arrow) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int wl = lf_spawn(LF_WALL, 2, 1008, LF_ROW);
    ASSERT(s >= 0 && t >= 0 && wl >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(r.x >= 976 && r.x <= 1024);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    ASSERT(lf_unit(wl)->health < 500);
    lf_end();
}

TEST(the_shooters_own_wall_lets_its_arrow_through) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int wl = lf_spawn(LF_WALL, 1, 1008, LF_ROW);
    ASSERT(s >= 0 && t >= 0 && wl >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(t)->health < 1000);
    ASSERT_EQ_INT(500, lf_unit(wl)->health);
    lf_end();
}

/* An ally's wall stops the arrow and takes it, as in the original
 * (legacy:245419, legacy:245029-245031). With friends spared it takes
 * nothing from an arrow, which has no areaofeffect, however aimed. A shot
 * with any areaofeffect spares it only when aimed at a foe (D-024). */
TEST(an_allied_wall_stops_the_arrow_and_takes_it_unless_friends_are_spared) {
    for (int spared = 0; spared < 2; spared++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_FRIENDS_SPARED, spared);
        int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
        int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
        int wl = lf_spawn(LF_WALL, 3, 1008, LF_ROW);
        int s2 = lf_spawn(LF_SPLASH, 1, LF_SX, LF_ROW + 200);
        int wl2 = lf_spawn(LF_WALL, 3, 1008, LF_ROW + 200);
        int s3 = lf_spawn(LF_SWIRL, 1, LF_SX, LF_ROW + 400);
        int wl3 = lf_spawn(LF_WALL, 3, 1008, LF_ROW + 400);
        int t3 = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 400);
        ASSERT(s >= 0 && t >= 0 && wl >= 0 && s2 >= 0 && wl2 >= 0);
        ASSERT(s3 >= 0 && wl3 >= 0 && t3 >= 0);
        LfShot r = lf_fire(s, t, 300);
        ASSERT(r.fired);
        ASSERT(r.x >= 976 && r.x <= 1024);
        ASSERT_EQ_INT(1000, lf_unit(t)->health);
        ASSERT_EQ_INT(spared ? 500 : 460, lf_unit(wl)->health);
        /* The Fire Swirl's areaofeffect of 10 deals a whole hit, but it is
         * an areaofeffect all the same. */
        ASSERT(lf_fire(s3, t3, 300).fired);
        ASSERT_EQ_INT(spared ? 500 : 460, lf_unit(wl3)->health);
        ASSERT(Units_DebugFireGround(s3, 0, LF_TX, LF_ROW + 400));
        ASSERT(Units_DebugFireGround(s, 0, LF_TX, LF_ROW));
        ASSERT(Units_DebugFireGround(s2, 0, LF_TX, LF_ROW + 200));
        for (int i = 0; i < 300; i++) Units_TickEngines();
        printf("(%s: wall %d after a ground arrow, wall %d after a ground blast, "
               "wall %d after a ground swirl) ", spared ? "spared" : "classic",
               (int)lf_unit(wl)->health, (int)lf_unit(wl2)->health,
               (int)lf_unit(wl3)->health);
        ASSERT_EQ_INT(spared ? 500 : 420, lf_unit(wl)->health);
        ASSERT_EQ_INT(460, lf_unit(wl2)->health);
        ASSERT_EQ_INT(spared ? 460 : 420, lf_unit(wl3)->health);
        ASSERT_EQ_INT(1000, lf_unit(t)->health);
        ASSERT_EQ_INT(1000, lf_unit(t3)->health);
        lf_end();
    }
}

TEST(a_bolt_and_a_fireball_through_an_enemy_wall_hit_the_wall) {
    static const int shooters[2] = { LF_BOLT, LF_FIREBALL };
    for (int k = 0; k < 2; k++) {
        ASSERT_NOT_NULL(lf_world(0, 0));
        int s = lf_spawn(shooters[k], 1, LF_SX, LF_ROW);
        int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
        int wl = lf_spawn(LF_WALL, 2, 1008, LF_ROW);
        ASSERT(s >= 0 && t >= 0 && wl >= 0);
        LfShot r = lf_fire(s, t, 300);
        ASSERT(r.fired);
        ASSERT(r.x >= 976 && r.x <= 1024);
        ASSERT_EQ_INT(1000, lf_unit(t)->health);
        ASSERT(lf_unit(wl)->health < 500);
        lf_end();
    }
}

TEST(lightning_through_an_enemy_wall_strikes_the_wall) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int wl = lf_spawn(LF_WALL, 2, 1008, LF_ROW);
    ASSERT(s >= 0 && t >= 0 && wl >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    ASSERT(lf_unit(wl)->health < 500);
    lf_end();
}

TEST(a_catapult_throws_over_a_wall) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_SIEGE, 1, LF_SX - 200, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int wl = lf_spawn(LF_WALL, 2, LF_TX - 48, LF_ROW);
    ASSERT(s >= 0 && t >= 0 && wl >= 0);
    LfShot r = lf_fire(s, t, 600);
    ASSERT(r.fired);
    printf("(landed at x %d) ", (int)r.x);
    ASSERT(lf_unit(t)->health < 1000);
    ASSERT_EQ_INT(500, lf_unit(wl)->health);
    lf_end();
}

/* ── what passes ───────────────────────────────────────────────────── */

TEST(a_units_only_shot_passes_a_ridge) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 20);
    int s = lf_spawn(LF_THROUGH, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(t)->health < 1000);
    lf_end();
}

TEST(a_water_weapon_passes_under_the_sea_and_a_bolt_does_not) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    /* The target wades a channel, sea at 60 over a bed at 40. */
    lf_heights(w, 58, 90, 0, LF_TILES, 40);
    w->water_height = 60;
    int b = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW);
    int h = lf_spawn(LF_SEABOLT, 1, LF_SX, LF_ROW + 64);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int t2 = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 64);
    ASSERT(b >= 0 && h >= 0 && t >= 0 && t2 >= 0);
    LfShot r = lf_fire(b, t, 300);
    ASSERT(r.fired);
    printf("(bolt into the sea at x %d) ", (int)r.x);
    ASSERT(r.x < LF_TX - 24);
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    r = lf_fire(h, t2, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(t2)->health < 1000);
    lf_end();
}

TEST(a_shot_whose_target_dies_flies_on_and_lands) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int slot = -1;
    for (int i = 0; i < count; i++) if (ps[i].alive) slot = i;
    ASSERT(slot >= 0);
    for (int i = 0; i < 10; i++) Units_TickEngines();
    ASSERT_EQ_INT(0, Units_DebugRemove(t));
    Units_TickEngines();
    ps = Units_GetProjectiles(&count);
    ASSERT(ps[slot].alive);
    int ticks = 0;
    while (ps[slot].alive && ticks < 300) {
        Units_TickEngines();
        ps = Units_GetProjectiles(&count);
        ticks++;
    }
    printf("(landed at x %d after %d more ticks) ", (int)ps[slot].world_x, ticks);
    /* Past where its target stood, on the ground. */
    ASSERT(ticks > 10);
    ASSERT(ps[slot].world_x > LF_TX - 24 && ps[slot].world_x < LF_TX + 200);
    ASSERT(ps[slot].height < (float)(LF_GROUND + 1));
    lf_end();
}

/* A guided shot whose target steps aside turns onto it at its weapon's
 * turnrate in degrees a second, and flies at its weaponvelocity. */
typedef struct { float turned, fastest, dir_y, speed; int health; } LfGuided;

static LfGuided lf_guided_run(int def) {
    LfGuided g = { -1.0f, 0.0f, 0.0f, 0.0f, -1 };
    if (!lf_world(0, 0)) return g;
    int s = lf_spawn(def, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 600, LF_ROW);
    if (s < 0 || t < 0) return g;
    for (int i = 0; i < 4; i++) Units_TickEngines();
    if (!Units_DebugFireAt(s, 0, t)) return g;
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int slot = -1;
    for (int i = 0; i < count; i++) if (ps[i].alive && ps[i].shooter == s) slot = i;
    if (slot < 0 || Units_DebugPlace(t, LF_SX + 600, LF_ROW + 240) != 0) return g;
    g.speed = ps[slot].speed_ppt;
    float start = atan2f(ps[slot].dir_x, -ps[slot].dir_y), was = start;
    for (int i = 0; i < 200 && ps[slot].alive; i++) {
        Units_TickEngines();
        ps = Units_GetProjectiles(&count);
        if (!ps[slot].alive) break;
        float now = atan2f(ps[slot].dir_x, -ps[slot].dir_y);
        if (fabsf(now - was) > g.fastest) g.fastest = fabsf(now - was);
        was = now;
        g.dir_y = ps[slot].dir_y;
    }
    g.turned = was - start;
    g.health = lf_unit(t)->health;
    lf_end();
    return g;
}

/* A guided shot whose target moves after it leaves, up a 120 px rise
 * ahead or 300 px behind, or at a hawk 250 px straight over the muzzle. */
enum { LF_CLIMB_RISE, LF_CLIMB_BEHIND, LF_CLIMB_ABOVE };
typedef struct { float climbed, fastest, speed_off, max_up; int hurt, ticks; } LfClimb;

static LfClimb lf_guided_climb(int mode) {
    LfClimb c = { 0.0f, 0.0f, 0.0f, 0.0f, 0, 0 };
    GameWorld *w = lf_world(0, 0);
    if (!w) return c;
    lf_heights(w, 91, 97, 98, 103, LF_GROUND + 120);
    int hawk = mode == LF_CLIMB_ABOVE;
    int s = lf_spawn(LF_GUIDED, 1, LF_SX, LF_ROW);
    int t = hawk ? lf_spawn(LF_HAWK, 2, LF_SX, LF_ROW)
                 : lf_spawn(LF_TARGET, 2, LF_SX + 600, LF_ROW);
    Unit *tu = (Unit *)lf_unit(t);   /* test-only */
    for (int i = 0; i < 4; i++) {
        if (hawk) tu->flight_alt = 250.0f;
        Units_TickEngines();
    }
    if (hawk) tu->flight_alt = 250.0f;
    int full = tu->health;
    if (!Units_DebugFireAt(s, 0, t)) return c;
    int count = 0, slot = -1;
    const Projectile *ps = Units_GetProjectiles(&count);
    for (int i = 0; i < count; i++) if (ps[i].alive && ps[i].shooter == s) slot = i;
    if (slot < 0) return c;
    float v = 350.0f / 60.0f;
    for (int i = 0; mode == LF_CLIMB_BEHIND && i < 20; i++) Units_TickEngines();
    ps = Units_GetProjectiles(&count);
    int32_t to = mode == LF_CLIMB_BEHIND ? ps[slot].world_x - 300 : LF_SX + 700;
    if (!hawk && Units_DebugPlace(t, to, LF_ROW) != 0) return c;
    float was = atan2f(ps[slot].vel_up_ppt, ps[slot].speed_ppt), start = was;
    for (int i = 0; i < 400; i++) {
        if (hawk) tu->flight_alt = 250.0f;
        Units_TickEngines();
        ps = Units_GetProjectiles(&count);
        if (!ps[slot].alive) break;
        c.ticks = i + 1;
        const Projectile *p = &ps[slot];
        float now = atan2f(p->vel_up_ppt, p->speed_ppt);
        if (fabsf(now - was) > c.fastest) c.fastest = fabsf(now - was);
        if (now - start > c.climbed) c.climbed = now - start;
        was = now;
        float v3 = sqrtf(p->speed_ppt * p->speed_ppt + p->vel_up_ppt * p->vel_up_ppt);
        if (fabsf(v3 - v) > c.speed_off) c.speed_off = fabsf(v3 - v);
        if (fabsf(p->vel_up_ppt) > c.max_up) c.max_up = fabsf(p->vel_up_ppt);
    }
    c.hurt = lf_unit(t)->health < full;
    lf_end();
    return c;
}

TEST(a_guided_shot_turns_onto_its_target_at_its_weapons_turnrate) {
    LfGuided g = lf_guided_run(LF_GUIDED);
    float step = 200.0f * (3.14159265f / 180.0f) / 60.0f;
    printf("(turned %.4f rad, fastest %.5f a tick, turnrate step %.5f, %.3f px a tick) ",
           g.turned, g.fastest, step, g.speed);
    /* A full step a tick at most, toward +y, and it strikes. */
    ASSERT(g.fastest >= step * 0.99f && g.fastest <= step * 1.01f);
    ASSERT(g.turned > 0.3f && g.dir_y > 0.0f);
    ASSERT(g.health >= 0 && g.health < 1000);
    ASSERT(fabsf(g.speed - 350.0f / 60.0f) < 0.01f);
    g = lf_guided_run(LF_UNGUIDED);
    ASSERT(g.turned == 0.0f && g.dir_y == 0.0f && g.health == 1000);

    /* Its target steps up a rise ahead: the climb turns a step a tick
     * and no more, its speed kept along its line. */
    LfClimb c = lf_guided_climb(LF_CLIMB_RISE);
    printf("(climb turned %.4f rad, fastest %.5f a tick, speed off by %.5f) ",
           c.climbed, c.fastest, c.speed_off);
    ASSERT(c.fastest >= step * 0.99f && c.fastest <= step * 1.01f);
    ASSERT(c.climbed > 0.1f && c.speed_off < 0.01f && c.hurt);
    /* Its target steps 300 px behind it: it loops over, its climb never
     * faster than its speed, and comes down on it. */
    c = lf_guided_climb(LF_CLIMB_BEHIND);
    printf("(climb at most %.3f a tick, speed off by %.5f) ", c.max_up, c.speed_off);
    ASSERT(c.speed_off < 0.01f && c.max_up <= 350.0f / 60.0f + 0.01f && c.hurt);
    /* At a hawk right overhead it leaves straight up at weaponvelocity. */
    c = lf_guided_climb(LF_CLIMB_ABOVE);
    printf("(overhead: speed off by %.5f, %s after %d) ", c.speed_off,
           c.hurt ? "struck" : "missed", c.ticks);
    ASSERT(c.speed_off < 0.01f && c.hurt);
}

/* Only a shot fired at the ground has a fuse at its aim point. A bolt
 * whose target dies flies on past where it was aimed, and its splash
 * does not go off over a bystander standing there. */
TEST(a_bolt_whose_target_dies_flies_past_its_aim) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_SPLASH, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int by = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 40);
    ASSERT(s >= 0 && t >= 0 && by >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int slot = -1;
    for (int i = 0; i < count; i++) if (ps[i].alive && ps[i].shooter == s) slot = i;
    ASSERT(slot >= 0);
    for (int i = 0; i < 10; i++) Units_TickEngines();
    ASSERT_EQ_INT(0, Units_DebugRemove(t));
    int passed = 0;
    for (int i = 0; i < 300; i++) {
        Units_TickEngines();
        ps = Units_GetProjectiles(&count);
        if (!ps[slot].alive) break;
        if (ps[slot].world_x > LF_TX + 48) { passed = 1; break; }
    }
    ASSERT(passed);
    ASSERT_EQ_INT(1000, lf_unit(by)->health);
    lf_end();
}

/* A beam that finds the shot pool full draws nothing, and its ray still
 * has to reach the target: a clear line hits, a rock in the way stops it. */
TEST(lightning_with_the_pool_full_still_meets_the_rock) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    ASSERT(Features_AddInstance(w, 0, 62, 99, 1008, 1600, 0, -1) >= 0);
    int s = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int clear = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 200);
    int filler = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW + 600);
    ASSERT(s >= 0 && t >= 0 && clear >= 0 && filler >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    for (int i = 0; i < 5000; i++)
        Units_DebugFireGround(filler, 0, LF_SX + 300, LF_ROW + 600);
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int alive = 0;
    for (int i = 0; i < count; i++) alive += ps[i].alive ? 1 : 0;
    printf("(%d shots in the air) ", alive);
    ASSERT(count >= 4096);
    ASSERT_EQ_INT(count, alive);
    ASSERT(Units_DebugFireAt(s, 0, clear));
    ASSERT(lf_unit(clear)->health < 1000);
    ASSERT(Units_DebugFireAt(s, 0, t));
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    lf_end();
}

/* With the pool full a beam still stops on the first thing in its way:
 * an enemy wall there takes the hit, an ally there takes it unless friends
 * are spared (D-024), and a rock there counts as a shot stopped short. */
TEST(a_beam_with_the_pool_full_strikes_what_is_in_its_way) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->cfg.players[0].kind = TAK_SLOT_AI;
    ASSERT(Features_AddInstance(w, 0, 62, 99, 1008, 1600, 0, -1) >= 0);
    int s = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int s2 = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW + 200);
    int wall = lf_spawn(LF_WALL, 2, 1104, LF_ROW + 200);
    int t2 = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 200);
    int s3 = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW + 400);
    int ally = lf_spawn(LF_TARGET, 3, 1104, LF_ROW + 400);
    int t3 = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 400);
    int filler = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW + 600);
    ASSERT(s >= 0 && t >= 0 && s2 >= 0 && wall >= 0 && t2 >= 0 && filler >= 0);
    ASSERT(s3 >= 0 && ally >= 0 && t3 >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    for (int i = 0; i < 5000; i++)
        Units_DebugFireGround(filler, 0, LF_SX + 300, LF_ROW + 600);
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    int alive = 0;
    for (int i = 0; i < count; i++) alive += ps[i].alive ? 1 : 0;
    ASSERT_EQ_INT(count, alive);
    ASSERT(Units_DebugFireAt(s2, 0, t2));
    ASSERT(lf_unit(wall)->health < 500);
    ASSERT_EQ_INT(1000, lf_unit(t2)->health);
    for (int spared = 0; spared < 2; spared++) {
        TAK_Rules_Set(&w->cfg, TAK_ENH_FRIENDS_SPARED, spared);
        ASSERT(Units_DebugFireAt(s3, 0, t3));
        ASSERT_EQ_INT(950, lf_unit(ally)->health);
        ASSERT_EQ_INT(1000, lf_unit(t3)->health);
    }
    Units_CommandAttackUnit(s, t);
    ASSERT_EQ_INT(t, lf_unit(s)->target);
    ASSERT(Units_DebugFireAt(s, 0, t));
    ASSERT_EQ_INT(1000, lf_unit(t)->health);
    ASSERT(lf_unit(s)->blocked_shots != 0);
    lf_end();
}

/* A shot never strikes the unit that fired it: a splash at its feet
 * passes it by (legacy:245150) and so does a burst on the ground there.
 * One with no areaofeffect lands harmless on its own side's unit, and the
 * next unit there of another player takes it (legacy:245419). */
TEST(a_shot_at_the_shooters_feet_leaves_the_shooter_whole) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_SPLASH, 1, LF_SX, LF_ROW);
    int own = lf_spawn(LF_TARGET, 1, LF_SX + 40, LF_ROW);
    int b = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW + 200);
    int a = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW + 400);
    int own2 = lf_spawn(LF_TARGET, 1, LF_TX, LF_ROW + 400);
    int ally = lf_spawn(LF_TARGET, 3, LF_TX + 10, LF_ROW + 400);
    ASSERT(s >= 0 && own >= 0 && b >= 0 && a >= 0 && own2 >= 0 && ally >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireGround(s, 0, LF_SX + 30, LF_ROW));
    ASSERT(Units_DebugFireGround(b, 0, LF_SX + 8, LF_ROW + 200));
    ASSERT(Units_DebugBlastAt(a, 0, LF_TX, LF_ROW + 400));
    for (int t = 0; t < 60; t++) Units_TickEngines();
    ASSERT_EQ_INT(300, lf_unit(s)->health);
    ASSERT(lf_unit(own)->health < 1000);
    ASSERT_EQ_INT(300, lf_unit(b)->health);
    ASSERT_EQ_INT(1000, lf_unit(own2)->health);
    ASSERT_EQ_INT(960, lf_unit(ally)->health);
    lf_end();
}

TEST(a_remote_spell_behind_a_ridge_still_lands) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 60);
    int s = lf_spawn(LF_SPELL, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(t)->health < 1000);
    lf_end();
}

/* ── blasts ────────────────────────────────────────────────────────── */

/* A blast hurts every unit in its reach but the one that fired, whether
 * the shot was aimed at a foe or at the ground, as in the original
 * (legacy:245150). With friends spared, one aimed at a foe leaves the
 * shooter's own unit and an ally's whole (D-024). */
TEST(a_blast_hurts_friends_however_it_is_aimed_unless_friends_are_spared) {
    for (int k = 0; k < 4; k++) {
        int spared = k >> 1, ground = k & 1;
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_FRIENDS_SPARED, spared);
        int s = lf_spawn(LF_SPLASH, 1, LF_SX, LF_ROW);
        int foe = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
        int own = lf_spawn(LF_TARGET, 1, LF_TX, LF_ROW + 12);
        int ally = lf_spawn(LF_TARGET, 3, LF_TX + 8, LF_ROW);
        ASSERT(s >= 0 && foe >= 0 && own >= 0 && ally >= 0);
        for (int i = 0; i < 4; i++) Units_TickEngines();
        if (ground) {
            /* Aimed just past the foe, whose body stops it. */
            ASSERT(Units_DebugFireGround(s, 0, LF_TX + 24, LF_ROW));
        } else {
            ASSERT(Units_DebugFireAt(s, 0, foe));
        }
        for (int i = 0; i < 150; i++) Units_TickEngines();
        printf("(%s at %s: foe %d, own %d, ally %d) ", spared ? "spared" : "classic",
               ground ? "the ground" : "a foe", (int)lf_unit(foe)->health,
               (int)lf_unit(own)->health, (int)lf_unit(ally)->health);
        int friends = spared && !ground ? 1000 : 960;
        ASSERT_EQ_INT(960, lf_unit(foe)->health);
        ASSERT_EQ_INT(friends, lf_unit(own)->health);
        ASSERT_EQ_INT(friends, lf_unit(ally)->health);
        ASSERT_EQ_INT(300, lf_unit(s)->health);
        lf_end();
    }
}

/* The original's falloff: half the areaofeffect, all of it at the
 * centre, edge + (1 - edge) * (d / r - 1)^2 out to the radius
 * (legacy:245089, 245213-245217). A catapult's ball and a cannon's. */
TEST(a_blast_falls_off_like_the_originals) {
    ASSERT_EQ_INT(1250, Units_ComputeSplashDamage(1250, 100, 0.1f, 0));
    ASSERT_EQ_INT(845, Units_ComputeSplashDamage(1250, 100, 0.1f, 10));
    ASSERT_EQ_INT(406, Units_ComputeSplashDamage(1250, 100, 0.1f, 25));
    ASSERT_EQ_INT(125, Units_ComputeSplashDamage(1250, 100, 0.1f, 49));
    ASSERT_EQ_INT(0, Units_ComputeSplashDamage(1250, 100, 0.1f, 50));
    ASSERT_EQ_INT(1209, Units_ComputeSplashDamage(2000, 90, 0.0f, 10));
    ASSERT_EQ_INT(0, Units_ComputeSplashDamage(2000, 90, 0.0f, 45));
}

/* A blast with an areaofeffect of 48 reaches 24 px, measured to the
 * side of each model (legacy:245089, 245164-245209). */
TEST(a_blast_reaches_half_its_area_to_the_side_of_a_unit) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_SPLASH, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 16);
    int far = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW - 32);
    int broad = lf_spawn(LF_BROAD, 2, LF_TX + 44, LF_ROW);
    ASSERT(s >= 0 && near >= 0 && far >= 0 && broad >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugBlastAt(s, 0, LF_TX, LF_ROW));
    ASSERT_EQ_INT(960, lf_unit(near)->health);
    ASSERT_EQ_INT(1000, lf_unit(far)->health);
    ASSERT_EQ_INT(960, lf_unit(broad)->health);
    lf_end();
}

/* A shot whose areaofeffect is under 17 that strikes a unit hits that
 * unit alone (legacy:245029). */
TEST(a_small_blast_on_a_unit_hits_it_alone) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_SWIRL, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    int by = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 6);
    ASSERT(s >= 0 && t >= 0 && by >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireAt(s, 0, t));
    for (int i = 0; i < 150; i++) Units_TickEngines();
    ASSERT_EQ_INT(960, lf_unit(t)->health);
    ASSERT_EQ_INT(1000, lf_unit(by)->health);
    lf_end();
}

/* A splash shot that strikes its target bursts on the target's body, as
 * one struck inside a unit's quad does in the original, so the target
 * takes the whole hit (legacy:245414-245424, 245164-245217). A lit shot
 * on a flyer flashes there in the air, not on the ground under it. */
TEST(a_splash_shot_that_strikes_its_target_bursts_on_it) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    LfShot r = lf_fire(s, t, 300);
    ASSERT(r.fired);
    printf("(took %d, burst at x %d) ", 100000 - lf_unit(t)->health, (int)r.x);
    ASSERT_EQ_INT(100000 - 2000, lf_unit(t)->health);
    ASSERT_EQ_INT(LF_TX, r.x);
    lf_end();

    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitWeapon *bw = (UnitWeapon *)&Units_GetDef(LF_BOLT)->weapons[0];
    bw->lightmap = UNIT_GLOW_MEDIUM;   /* test-only */
    s = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW);
    int h = lf_spawn(LF_HAWK, 2, LF_SX + 160, LF_ROW);
    ASSERT(s >= 0 && h >= 0);
    ((Unit *)lf_unit(h))->flight_alt = 100.0f;   /* test-only */
    r = lf_fire(s, h, 120);
    ASSERT(r.fired);
    ASSERT(lf_unit(h)->health < 500);
    int n = 0, glow = -1;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++)
        if (fx[i].alive && fx[i].glow_w) glow = i;
    ASSERT(glow >= 0);
    printf("(shot at %d, flash at %d) ", (int)r.height, (int)fx[glow].height);
    ASSERT(r.height > LF_GROUND + 50);
    const int off = (int)fx[glow].height - (int)r.height;
    ASSERT(off >= -1 && off <= 1);
    ASSERT(fx[glow].under);
    lf_end();
}

/* ── scenery ───────────────────────────────────────────────────────── */

static int lf_place(GameWorld *w, int def, int cx, int cz) {
    const FeatureDef *fd = Features_GetByIndex(def);
    int fp = fd && fd->footprint_x > 0 ? fd->footprint_x : 1;
    return Features_AddInstance(w, def, cx, cz, cx * 16 + fp * 8, cz * 16 + fp * 8, 0, -1);
}

static void lf_ticks(int n) {
    for (int i = 0; i < n; i++) Units_TickEngines();
}

/* A cannoneer's 2000 fells a tree of 1000. Its death plays ten pictures
 * of two of the original's frames, then the dead tree that still blocks
 * takes its cell, and a second ball leaves the smudge that does not
 * (legacy:128781-128789, 127838-127955). */
TEST(a_cannon_fells_a_tree_to_its_stump) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int t = lf_place(w, FD_TREE, 90, 90);
    ASSERT(s >= 0 && t >= 0);
    int32_t x = 90 * 16 + 8, y = 90 * 16 + 8;
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, x, y, 255));
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(s, 0, x, y));
    ASSERT_EQ_INT(FEATURE_FX_DYING, w->features[t].fx);
    lf_ticks(38);
    ASSERT_EQ_INT(FD_TREE, w->features[t].global_idx);
    lf_ticks(2);
    ASSERT_EQ_INT(FD_TREEDEAD, w->features[t].global_idx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[t].fx);
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, x, y, 255));
    ASSERT(Units_DebugBlastAt(s, 0, x, y));
    lf_ticks(40);
    ASSERT_EQ_INT(FD_SMUDGE, w->features[t].global_idx);
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, x, y, 255));
    lf_end();

    /* A swept tree only fades: a ball and a torch pass it by, a death
     * under way stops, and it goes when its whiteout ends, leaving no stump. */
    w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int c = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int f = lf_spawn(LF_TORCH, 1, LF_SX + 64, LF_ROW);
    t = lf_place(w, FD_TREE, 90, 90);
    int d = lf_place(w, FD_TREE, 96, 90);
    ASSERT(c >= 0 && f >= 0 && t >= 0 && d >= 0);
    const int count = w->feature_count;
    int32_t dx = 96 * 16 + 8;
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(c, 0, dx, y));
    ASSERT_EQ_INT(FEATURE_FX_DYING, w->features[d].fx);
    ASSERT_EQ_INT(0, Features_BeginSweep(w, t));
    ASSERT_EQ_INT(0, Features_BeginSweep(w, d));
    ASSERT(Units_DebugBlastAt(c, 0, x, y));
    ASSERT(Units_DebugBlastAt(f, 0, x, y));
    for (int k = 0; k < FEATURE_SWEPT_TICKS - 1; k++) {
        lf_ticks(1);
        ASSERT_EQ_INT(count, w->feature_count);
        ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[t].fx);
        ASSERT_EQ_INT(FD_TREE, w->features[d].global_idx);
    }
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, x, y, 255));
    lf_ticks(1);
    ASSERT_EQ_INT(count - 2, w->feature_count);
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, x, y, 255));
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, dx, y, 255));
    lf_end();
}


/* A wall of 12000 takes six balls to drop to its lower stage, which
 * still blocks, and five more to fall to rubble that does not. The
 * route planner's cached layers are patched to match each stage. */
TEST(a_wall_drops_a_stage_then_to_rubble_that_stops_blocking) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int wl = lf_place(w, FD_WALL, 90, 90);
    ASSERT(s >= 0 && wl >= 0);
    TAK_PathCacheWarm(w, &w->moveinfo.classes[0], 255, 0, 0);
    int32_t x = 90 * 16 + 16, y = 90 * 16 + 16;
    lf_ticks(4);
    for (int i = 0; i < 5; i++) ASSERT(Units_DebugBlastAt(s, 0, x, y));
    ASSERT_EQ_INT(10000, w->features[wl].damage_taken);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[wl].fx);
    ASSERT(Units_DebugBlastAt(s, 0, x, y));
    ASSERT_EQ_INT(FEATURE_FX_DYING, w->features[wl].fx);
    lf_ticks(40);
    ASSERT_EQ_INT(FD_WALLA, w->features[wl].global_idx);
    ASSERT_EQ_INT(0, w->features[wl].damage_taken);
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, x, y, 255));
    ASSERT_EQ_INT(31, Features_TopAt(w, 90, 90));
    for (int i = 0; i < 5; i++) ASSERT(Units_DebugBlastAt(s, 0, x, y));
    lf_ticks(40);
    ASSERT_EQ_INT(FD_WALLB, w->features[wl].global_idx);
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, x, y, 255));
    ASSERT_EQ_INT(0, TAK_PathDebugCheckCache(w));
    lf_end();
}

/* A forest of trees whose burn outlasts its spark, the wind east at
 * three cells a step. The flame lights the middle tree, whose one spark
 * comes 75 to 149 frames later and walks downwind, so the trees six and
 * nine cells east catch and the ones west never do
 * (legacy:127801, 128021-128088). */
static int32_t lf_forest(GameWorld *w, int *mid, int *east6, int *east9,
                         int *west6, int *west9) {
    *mid = lf_place(w, FD_LONGTREE, 100, 100);
    *east6 = lf_place(w, FD_LONGTREE, 106, 100);
    *east9 = lf_place(w, FD_LONGTREE, 109, 100);
    *west6 = lf_place(w, FD_LONGTREE, 94, 100);
    *west9 = lf_place(w, FD_LONGTREE, 91, 100);
    Features_DebugSetWind(w, 98304, 0x4000);
    w->wind_next_frame = 0xFFFFFF00u;
    return w->wind_x;
}

TEST(a_firestarter_lights_a_forest_that_spreads_downwind_not_upwind) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    int mid, e6, e9, w6, w9;
    ASSERT_EQ_INT(98304, lf_forest(w, &mid, &e6, &e9, &w6, &w9));
    ASSERT_EQ_INT(0, w->wind_z);
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[mid].fx);
    ASSERT_EQ_INT(0, w->features[mid].damage_taken);
    int spark = w->features[mid].spark;
    ASSERT(spark >= 75 && spark <= 149);
    lf_ticks(2 * (spark - 1));
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[e6].fx);
    lf_ticks(2);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[e6].fx);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[e9].fx);
    lf_ticks(1200);
    ASSERT_EQ_INT(FD_LONGTREE, w->features[w6].global_idx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[w6].fx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[w9].fx);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[mid].global_idx);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[e6].global_idx);
    lf_end();
}

/* The shipped trees burn for as long as their flames, 62 frames, and
 * their spark is 75 frames away at the soonest, so a fire stops at the
 * trees the flame itself reached, as the original's does. */
TEST(a_shipped_tree_burns_out_before_its_spark) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    int t = lf_place(w, FD_TREE, 100, 100);
    int n = lf_place(w, FD_TREE, 102, 100);
    ASSERT(s >= 0 && t >= 0 && n >= 0);
    ASSERT_EQ_INT(74, Features_SequenceFrames(FD_TREE, 1));
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[t].fx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[n].fx);
    lf_ticks(122);
    ASSERT_EQ_INT(FD_TREE, w->features[t].global_idx);
    lf_ticks(2);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[t].global_idx);
    lf_ticks(400);
    ASSERT_EQ_INT(FD_TREE, w->features[n].global_idx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[n].fx);
    lf_end();
}

/* Under the remastered rules the shipped tree's fire burns on past its
 * 62 frames until its spark, 93 to 186 frames in, and the spark lights
 * the tree beside it, which the original's never reaches (D-036). */
TEST(a_remastered_fire_burns_until_its_spark_and_spreads) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    int t = lf_place(w, FD_TREE, 100, 100);
    int n = lf_place(w, FD_TREE, 102, 100);
    ASSERT(s >= 0 && t >= 0 && n >= 0);
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[t].fx);
    int spark = w->features[t].spark;
    ASSERT(spark >= 93 && spark <= 186);
    lf_ticks(126);
    ASSERT_EQ_INT(FD_TREE, w->features[t].global_idx);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[t].fx);
    ASSERT(w->features[t].front_on || w->features[t].back_on);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[n].fx);
    lf_ticks(2 * spark + 2 - 126);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[n].fx);
    lf_ticks(2000);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[t].global_idx);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[n].global_idx);
    lf_end();
}

/* A remastered forest fire saved while it spreads runs on the same
 * after the load. */
TEST(a_remastered_forest_fire_saved_and_loaded_runs_on_the_same) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    int lit = -1;
    for (int z = 0; z < 6; z++)
        for (int x = 0; x < 12; x++) {
            int f = lf_place(w, FD_TREE, 100 + 2 * x, 100 + 2 * z);
            ASSERT(f >= 0);
            if (x == 0 && z == 0) lit = f;
        }
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
    lf_ticks(400);
    /* The fire has spread past the tree the flame lit. */
    int spread = 0;
    for (int i = 0; i < w->feature_count; i++)
        spread += i != lit && w->features[i].fx == FEATURE_FX_BURNING;
    ASSERT(spread >= 1);
    char err[256] = { 0 };
    const char *path = "lf_remaster_fire.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t at_save = TAK_SimHash();
    lf_ticks(600);
    uint32_t want = TAK_SimHash();
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    ASSERT_EQ_INT((int)at_save, (int)TAK_SimHash());
    lf_ticks(600);
    ASSERT_EQ_INT((int)want, (int)TAK_SimHash());
    remove(path);
    lf_end();
}

/* ── remastered fire spread (D-036) ───────────────────────────────── */

static void lf_frames(GameWorld *w, int n) {
    for (int i = 0; i < n; i++) Features_TickFrame(w);
}

static int lf_alight(const GameWorld *w, int i) {
    return w->features[i].fx == FEATURE_FX_BURNING || w->features[i].global_idx == FD_TREEBURNT;
}

/* With nothing within three cells a remastered spark reaches a tree six
 * cells off on its first spark, and never one seven off. */
TEST(a_remastered_spark_reaches_a_tree_six_cells_off) {
    for (int rules = 0; rules < 2; rules++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, rules);
        int a = lf_place(w, FD_TREE, 100, 100);
        int six = lf_place(w, FD_TREE, 106, 103);
        int seven = lf_place(w, FD_TREE, 93, 100);
        ASSERT(a >= 0 && six >= 0 && seven >= 0);
        Features_DebugHit(w, a, 50, 1);
        int spark = w->features[a].spark;
        ASSERT(rules ? spark >= 93 && spark <= 186 : spark >= 75 && spark <= 149);
        lf_frames(w, spark - 1);
        ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[six].fx);
        lf_frames(w, 1);
        ASSERT_EQ_INT(rules ? FEATURE_FX_BURNING : FEATURE_FX_NONE, w->features[six].fx);
        lf_frames(w, 1500);
        ASSERT_EQ_INT(rules ? FD_TREEBURNT : FD_TREE, w->features[six].global_idx);
        ASSERT_EQ_INT(FD_TREE, w->features[seven].global_idx);
        ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[seven].fx);
        lf_end();
    }
}

/* A remastered fire throws four sparks, each 93 to 186 frames after the
 * last, and burns until the last. The first lights the tree two cells
 * off, and the second, with nothing left within three, the one five off. */
TEST(a_remastered_fire_throws_four_sparks_and_burns_until_the_last) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int a = lf_place(w, FD_TREE, 100, 100);
    int near = lf_place(w, FD_TREE, 102, 100);
    int far = lf_place(w, FD_TREE, 95, 100);
    ASSERT(a >= 0 && near >= 0 && far >= 0);
    Features_DebugHit(w, a, 50, 1);
    int first = w->features[a].spark;
    ASSERT(first >= 93 && first <= 186);
    lf_frames(w, first);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[near].fx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[far].fx);
    int second = w->features[a].spark;
    ASSERT(second >= 93 && second <= 186);
    lf_frames(w, second - 1);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[far].fx);
    lf_frames(w, 1);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[far].fx);
    for (int k = 0; k < 2; k++) {
        int next = w->features[a].spark;
        ASSERT(next >= 93 && next <= 186);
        lf_frames(w, next);
        ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[a].fx);
    }
    ASSERT_EQ_INT(0, w->features[a].spark);
    lf_frames(w, 80);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[a].global_idx);
    lf_end();
}

/* Under the remastered rules a wind of 2000 carries a spark two cells,
 * so the fire reaches trees seven and eight cells downwind. Upwind or
 * calm it reaches neither. */
TEST(a_remastered_wind_carries_the_spark_downwind) {
    static const uint16_t heading[3] = { 0, 0x4000, 0xC000 };
    for (int k = 0; k < 3; k++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
        int a = lf_place(w, FD_TREE, 100, 100);
        int east8 = lf_place(w, FD_TREE, 108, 100);
        int west7 = lf_place(w, FD_TREE, 93, 100);
        int east7 = lf_place(w, FD_TREE, 107, 110);
        int west8 = lf_place(w, FD_TREE, 92, 110);
        int b = lf_place(w, FD_TREE, 100, 110);
        ASSERT(a >= 0 && east8 >= 0 && west7 >= 0 && east7 >= 0 && west8 >= 0 && b >= 0);
        if (k) {
            Features_DebugSetWind(w, 2000, heading[k]);
            w->wind_next_frame = 0xFFFFFF00u;
            ASSERT_EQ_INT(k == 1 ? 2000 : -2000, w->wind_x);
            ASSERT_EQ_INT(0, w->wind_z);
        }
        Features_DebugHit(w, a, 50, 1);
        Features_DebugHit(w, b, 50, 1);
        lf_frames(w, 2000);
        ASSERT_EQ_INT(k == 1, lf_alight(w, east7));
        ASSERT_EQ_INT(k == 1, lf_alight(w, east8));
        ASSERT_EQ_INT(k == 2, lf_alight(w, west7));
        ASSERT_EQ_INT(k == 2, lf_alight(w, west8));
        lf_end();
    }
}

/* A remastered spark lights a tree upwind at a quarter of the chance,
 * a half for the test tree, which catches at twice 100. Thirty-two
 * fires, each with a tree five cells east and five west: under a wind
 * east every first spark lights the east tree and about half light the
 * west one, and calm every one lights both. */
TEST(a_remastered_wind_favours_the_trees_downwind) {
    for (int windy = 0; windy < 2; windy++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
        if (windy) {
            Features_DebugSetWind(w, 2000, 0x4000);
            w->wind_next_frame = 0xFFFFFF00u;
        }
        int src[32], east[32], west[32], done[32] = { 0 };
        for (int k = 0; k < 32; k++) {
            int cx = 20 + 20 * (k % 8), cz = 30 + 20 * (k / 8);
            src[k] = lf_place(w, FD_TREE, cx, cz);
            east[k] = lf_place(w, FD_TREE, cx + 5, cz);
            west[k] = lf_place(w, FD_TREE, cx - 5, cz);
            ASSERT(src[k] >= 0 && east[k] >= 0 && west[k] >= 0);
        }
        int lit_east = 0, lit_west = 0, seen = 0;
        for (int f = 0; f < 600 && seen < 32; f++) {
            /* Lit four frames apart, so few first sparks share a frame. */
            if (f % 4 == 0 && f / 4 < 32) Features_DebugHit(w, src[f / 4], 50, 1);
            lf_frames(w, 1);
            for (int k = 0; k < 32; k++) {
                const struct MapFeature *mf = &w->features[src[k]];
                if (done[k] || mf->fx != FEATURE_FX_BURNING || mf->sparks == FEATURE_SPARKS - 1)
                    continue;
                done[k] = 1;
                seen++;
                lit_east += w->features[east[k]].fx == FEATURE_FX_BURNING;
                lit_west += w->features[west[k]].fx == FEATURE_FX_BURNING;
            }
        }
        lf_end();
        printf("[%s: %d east and %d west of 32] ", windy ? "wind east" : "calm", lit_east,
               lit_west);
        ASSERT_EQ_INT(32, seen);
        ASSERT_EQ_INT(32, lit_east);
        if (windy) ASSERT(lit_west >= 6 && lit_west <= 26);
        else ASSERT_EQ_INT(32, lit_west);
    }
}

/* A calm remastered fire in a wood with a tree on every cell spreads
 * alike every way. Each spark starts its cells from another corner, so
 * the frame's cap favours no side. Frames to 15 cells east, west, north
 * and south, summed over four fires. */
TEST(a_remastered_calm_fire_spreads_alike_every_way) {
    int sum[4] = { 0, 0, 0, 0 };
    for (int s = 0; s < 4; s++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
        World_SeedRand(500u + 31u * (uint32_t)s);
        int mid = -1;
        for (int z = -20; z <= 20; z++)
            for (int x = -20; x <= 20; x++) {
                int f = lf_place(w, FD_TREE, 96 + x, 96 + z);
                if (x == 0 && z == 0) mid = f;
            }
        ASSERT(mid >= 0);
        Features_DebugHit(w, mid, 50, 1);
        int got[4] = { 0, 0, 0, 0 }, left = 4;
        for (int f = 1; f <= 3000 && left; f++) {
            lf_frames(w, 1);
            for (int i = 0; i < w->feature_count; i++) {
                if (w->features[i].fx != FEATURE_FX_BURNING) continue;
                int dx = w->features[i].tile_x - 96, dz = w->features[i].tile_z - 96;
                int far[4] = { dx, -dx, -dz, dz };
                for (int k = 0; k < 4; k++)
                    if (!got[k] && far[k] >= 15) { got[k] = f; left--; }
            }
        }
        lf_end();
        for (int k = 0; k < 4; k++) {
            ASSERT(got[k] > 0);
            sum[k] += got[k];
        }
    }
    int lo = sum[0], hi = sum[0];
    for (int k = 1; k < 4; k++) {
        if (sum[k] < lo) lo = sum[k];
        if (sum[k] > hi) hi = sum[k];
    }
    printf("[15 cells east %d, west %d, north %d, south %d frames] ", sum[0], sum[1], sum[2],
           sum[3]);
    ASSERT(hi * 100 <= lo * 135);
}

/* No more than four features catch from remastered sparks in one frame.
 * Ten sparks due together light four, four the next frame and two the
 * frame after, the ones held waiting their turn. */
TEST(remastered_sparks_light_no_more_than_four_a_frame) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int src[10], dst[10];
    for (int k = 0; k < 10; k++) {
        src[k] = lf_place(w, FD_TREE, 40 + 10 * k, 100);
        dst[k] = lf_place(w, FD_TREE, 40 + 10 * k, 102);
        ASSERT(src[k] >= 0 && dst[k] >= 0);
    }
    for (int k = 0; k < 10; k++) {
        Features_DebugHit(w, src[k], 50, 1);
        w->features[src[k]].spark = 1;
    }
    int want[3] = { 4, 8, 10 };
    for (int f = 0; f < 3; f++) {
        lf_frames(w, 1);
        int lit = 0;
        for (int k = 0; k < 10; k++) lit += w->features[dst[k]].fx == FEATURE_FX_BURNING;
        ASSERT_EQ_INT(want[f], lit);
    }
    lf_end();
}

/* A remastered spark with nothing in its reach never waits for the
 * frame's cap. A lone tree throws its spark in a frame where ten fires
 * lit after it fill the cap, and burns out after its fourth. */
TEST(a_remastered_spark_with_nothing_to_light_never_waits) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int alone = lf_place(w, FD_TREE, 20, 20);
    int src[10], dst[10];
    for (int k = 0; k < 10; k++) {
        src[k] = lf_place(w, FD_TREE, 40 + 10 * k, 100);
        dst[k] = lf_place(w, FD_TREE, 40 + 10 * k, 102);
        ASSERT(src[k] >= 0 && dst[k] >= 0);
    }
    ASSERT(alone >= 0);
    Features_DebugHit(w, alone, 50, 1);
    w->features[alone].spark = 1;
    for (int k = 0; k < 10; k++) {
        Features_DebugHit(w, src[k], 50, 1);
        w->features[src[k]].spark = 1;
    }
    lf_frames(w, 1);
    int lit = 0;
    for (int k = 0; k < 10; k++) lit += w->features[dst[k]].fx == FEATURE_FX_BURNING;
    ASSERT_EQ_INT(4, lit);
    ASSERT_EQ_INT(FEATURE_SPARKS - 2, w->features[alone].sparks);
    ASSERT(w->features[alone].spark >= 93 && w->features[alone].spark <= 186);
    lf_frames(w, 3 * 186 + 80);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[alone].global_idx);
    lf_end();
}

/* A remastered fire crosses a wood with a tree every five cells under a
 * changing wind, which the original's never can. Two runs hash the
 * same, and one saved and loaded part way runs on to the same. */
static GameWorld *lf_sparse_wood(void) {
    GameWorld *w = lf_world(0, 0);
    if (!w) return NULL;
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    Features_WindBegin(w, 100, 2000);
    int first = -1;
    for (int z = 0; z < 8; z++)
        for (int x = 0; x < 12; x++) {
            int f = lf_place(w, FD_TREE, 60 + 5 * x, 60 + 5 * z);
            if (first < 0) first = f;
        }
    lf_ticks(4);
    if (first >= 0) Features_DebugHit(w, first, 50, 1);
    return w;
}

static int lf_sparse_wood_lit(const GameWorld *w) {
    int lit = 0;
    for (int i = 0; i < w->feature_count; i++) lit += lf_alight(w, i);
    return lit;
}

TEST(a_remastered_sparse_wood_fire_saved_and_loaded_runs_on_the_same) {
    GameWorld *w = lf_sparse_wood();
    ASSERT_NOT_NULL(w);
    lf_ticks(1200);
    uint32_t first = TAK_SimHash();
    int lit_first = lf_sparse_wood_lit(w);
    lf_end();
    w = lf_sparse_wood();
    ASSERT_NOT_NULL(w);
    lf_ticks(1200);
    ASSERT_EQ_INT((int)first, (int)TAK_SimHash());
    ASSERT(lit_first >= 4);
    char err[256] = { 0 };
    const char *path = "lf_remaster_sparse.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t at_save = TAK_SimHash();
    lf_ticks(2400);
    uint32_t want = TAK_SimHash();
    int lit = lf_sparse_wood_lit(w);
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    ASSERT_EQ_INT((int)at_save, (int)TAK_SimHash());
    lf_ticks(2400);
    ASSERT_EQ_INT((int)want, (int)TAK_SimHash());
    ASSERT_EQ_INT(lit, lf_sparse_wood_lit(w));
    ASSERT(lit >= 40);
    remove(path);
    lf_end();
}

/* A remastered fire runs the same without the sparks' grid of features
 * by cell, as when it cannot be allocated, so a machine short of memory
 * stays in step. */
TEST(a_remastered_fire_runs_the_same_without_the_spark_grid) {
    uint32_t hash[2] = { 0, 0 };
    int lit[2] = { 0, 0 };
    for (int k = 0; k < 2; k++) {
        Features_DebugSparkGrid(k == 0);
        GameWorld *w = lf_sparse_wood();
        if (!w) break;
        lf_ticks(2400);
        hash[k] = TAK_SimHash();
        lit[k] = lf_sparse_wood_lit(w);
        lf_end();
    }
    Features_DebugSparkGrid(1);
    ASSERT(lit[0] >= 40);
    ASSERT_EQ_INT(lit[0], lit[1]);
    ASSERT_EQ_INT((int)hash[0], (int)hash[1]);
}

/* With the rules off a spark still reaches three cells and no further,
 * and a wind of 2000 carries it nowhere. */
TEST(the_classic_spark_still_reaches_three_cells) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int a = lf_place(w, FD_LONGTREE, 100, 100);
    int three = lf_place(w, FD_LONGTREE, 103, 100);
    int four = lf_place(w, FD_LONGTREE, 96, 100);
    int east5 = lf_place(w, FD_LONGTREE, 108, 100);
    ASSERT(a >= 0 && three >= 0 && four >= 0 && east5 >= 0);
    Features_DebugSetWind(w, 2000, 0x4000);
    w->wind_next_frame = 0xFFFFFF00u;
    Features_DebugHit(w, a, 50, 1);
    lf_frames(w, w->features[a].spark);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[three].fx);
    lf_frames(w, 2000);
    ASSERT_EQ_INT(FD_TREEBURNT, w->features[three].global_idx);
    ASSERT_EQ_INT(FD_LONGTREE, w->features[four].global_idx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[four].fx);
    ASSERT_EQ_INT(FD_LONGTREE, w->features[east5].global_idx);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[east5].fx);
    lf_end();
}

/* A unitsonly weapon leaves scenery alone and still hurts units
 * (legacy:245240), and a bolt with no areaofeffect that lands on the
 * ground hits the feature on that cell (legacy:245281-245297). */
TEST(a_units_only_blast_leaves_scenery_alone) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int sw = lf_spawn(LF_SWEEPER, 1, LF_SX, LF_ROW);
    int ar = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW + 40);
    int near = lf_spawn(LF_TARGET, 2, 90 * 16 + 8, 90 * 16 + 40);
    int t = lf_place(w, FD_TREE, 90, 90);
    int u = lf_place(w, FD_TREE, 80, 90);
    ASSERT(sw >= 0 && ar >= 0 && near >= 0 && t >= 0 && u >= 0);
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(sw, 0, 90 * 16 + 8, 90 * 16 + 8));
    ASSERT_EQ_INT(0, w->features[t].damage_taken);
    ASSERT_EQ_INT(FEATURE_FX_NONE, w->features[t].fx);
    ASSERT(lf_unit(near)->health < 1000);
    ASSERT(Units_DebugBlastAt(ar, 0, 80 * 16 + 8, 90 * 16 + 8));
    ASSERT_EQ_INT(40, w->features[u].damage_taken);
    lf_end();
}

/* Saved part way through the fire and loaded back, the battle runs on
 * to the same state as if it had never stopped. */
TEST(a_fire_saved_and_loaded_runs_on_the_same) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    int mid, e6, e9, w6, w9;
    lf_forest(w, &mid, &e6, &e9, &w6, &w9);
    lf_ticks(4);
    ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
    lf_ticks(2 * w->features[mid].spark + 40);
    ASSERT_EQ_INT(FEATURE_FX_BURNING, w->features[e6].fx);
    char err[256] = { 0 };
    const char *path = "lf_fire_save.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t at_save = TAK_SimHash();
    lf_ticks(300);
    uint32_t want = TAK_SimHash();
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    ASSERT_EQ_INT((int)at_save, (int)TAK_SimHash());
    lf_ticks(300);
    ASSERT_EQ_INT((int)want, (int)TAK_SimHash());
    remove(path);
    lf_end();
}

/* Two runs of the same fire and the same wall hash the same. */
static uint32_t lf_fire_hash(int ticks) {
    GameWorld *w = lf_world(0, 0);
    if (!w) return 0;
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    int c = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW + 40);
    int mid, e6, e9, w6, w9;
    lf_forest(w, &mid, &e6, &e9, &w6, &w9);
    lf_place(w, FD_WALL, 120, 120);
    lf_ticks(4);
    Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8);
    for (int i = 0; i < 7; i++) Units_DebugBlastAt(c, 0, 120 * 16 + 16, 120 * 16 + 16);
    lf_ticks(ticks);
    uint32_t h = TAK_SimHash();
    lf_end();
    return h;
}

TEST(two_fires_hash_the_same) {
    uint32_t a = lf_fire_hash(500);
    uint32_t b = lf_fire_hash(500);
    ASSERT(a != 0);
    ASSERT_EQ_INT((int)a, (int)b);
    ASSERT(lf_fire_hash(502) != a);
}

/* ── death blasts ─────────────────────────────────────────────────── */

#define LF_BLASTS 64
static UnitsBlast g_lf_blast[LF_BLASTS];
static int g_lf_blasts;

static void lf_note_blast(const UnitsBlast *b) {
    if (g_lf_blasts < LF_BLASTS) g_lf_blast[g_lf_blasts] = *b;
    g_lf_blasts++;
}

static void lf_listen(void) {
    g_lf_blasts = 0;
    Units_SetBlastHook(lf_note_blast);
}

/* A unit struck down bursts its death weapon where it fell, a blast on
 * the ground that spares nobody: its own side, an ally and the foe all
 * take the 2000, the tree beside it falls, and what it kills counts for
 * its side (legacy:227346-227349, 245709-245739). */
TEST(a_death_weapon_bursts_on_friend_and_foe_where_its_unit_falls) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    /* All but the foe behind it stand off the bolt's line. */
    int bomber = lf_spawn(LF_BOMBER, 1, LF_TX, LF_ROW);
    int foe = lf_spawn(LF_STURDY, 2, LF_TX + 32, LF_ROW);
    int own = lf_spawn(LF_STURDY, 1, LF_TX - 16, LF_ROW - 32);
    int ally = lf_spawn(LF_STURDY, 3, LF_TX, LF_ROW + 32);
    int weak = lf_spawn(LF_SPOTTER, 2, LF_TX - 24, LF_ROW + 24);
    int far = lf_spawn(LF_STURDY, 2, LF_TX + 200, LF_ROW);
    int shooter = lf_spawn(LF_BOLT, 2, LF_SX, LF_ROW);
    int t = lf_place(w, FD_TREE, LF_TX / 16 + 1, LF_ROW / 16 - 2);
    ASSERT(bomber >= 0 && foe >= 0 && own >= 0 && ally >= 0 && weak >= 0);
    ASSERT(far >= 0 && shooter >= 0 && t >= 0);
    int32_t bx = lf_unit(bomber)->world_x, by = lf_unit(bomber)->world_y;
    lf_listen();
    LfShot r = lf_fire(shooter, bomber, 300);
    Units_SetBlastHook(NULL);
    ASSERT(r.fired);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, lf_unit(bomber)->alive);
    ASSERT_EQ_INT(98000, lf_unit(foe)->health);
    ASSERT_EQ_INT(98000, lf_unit(own)->health);
    ASSERT_EQ_INT(98000, lf_unit(ally)->health);
    ASSERT_EQ_INT(100000, lf_unit(far)->health);
    ASSERT(lf_unit(weak)->alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(1, (int)w->stats[1].kills);
    ASSERT_EQ_INT(1, (int)w->stats[2].kills);
    ASSERT_EQ_INT(FEATURE_FX_DYING, w->features[t].fx);
    /* The bolt, then the death: the owner's, from no weapon slot. */
    ASSERT_EQ_INT(2, g_lf_blasts);
    const UnitsBlast *b = &g_lf_blast[1];
    ASSERT_EQ_INT(UNITS_BLAST_SLOT_DEATH, b->slot);
    ASSERT_EQ_INT(LF_BOMBER, b->def);
    ASSERT_EQ_INT(bomber, b->shooter);
    ASSERT_EQ_INT(-1, b->struck);
    ASSERT_EQ_INT(1, b->player);
    ASSERT_EQ_INT(96, b->area_of_effect);
    ASSERT_EQ_INT(2000, b->damage);
    ASSERT_EQ_INT(bx, b->x);
    ASSERT_EQ_INT(by, b->y);
    lf_end();
}

/* A frame still being built and a side taken off the map go without a
 * blast: the original bursts only a finished unit that was struck down
 * (legacy:227346, 227119-227144). */
TEST(a_frame_or_a_side_taken_off_never_bursts) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int frame = lf_spawn(LF_BOMBER, 1, LF_TX, LF_ROW);
    int near_frame = lf_spawn(LF_STURDY, 2, LF_TX + 32, LF_ROW);
    int gone = lf_spawn(LF_BOMBER, 3, LF_TX, LF_ROW + 400);
    int near_gone = lf_spawn(LF_STURDY, 2, LF_TX + 32, LF_ROW + 400);
    int shooter = lf_spawn(LF_BOLT, 2, LF_SX, LF_ROW);
    ASSERT(frame >= 0 && near_frame >= 0 && gone >= 0 && near_gone >= 0 && shooter >= 0);
    ((Unit *)lf_unit(frame))->under_construction = 1;
    lf_listen();
    LfShot r = lf_fire(shooter, frame, 300);
    Units_KillAllOf(3);
    lf_ticks(4);
    Units_SetBlastHook(NULL);
    ASSERT(r.fired);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, lf_unit(frame)->alive);
    ASSERT(lf_unit(gone)->alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(100000, lf_unit(near_frame)->health);
    ASSERT_EQ_INT(100000, lf_unit(near_gone)->health);
    ASSERT_EQ_INT(1, g_lf_blasts);
    lf_end();
}

/* A Killed that sleeps half a second and returns, so a unit dies under
 * its script and owes its blast for that long. */
static uint32_t  g_lf_die_code[] = { 0x10021001u, 500u, 0x10013000u, 0x10065000u };
static uint32_t  g_lf_die_offsets[1];
static char      g_lf_killed[] = "Killed";
static char      g_lf_base[] = "base";
static char     *g_lf_die_names[1] = { g_lf_killed };
static char     *g_lf_die_pieces[1] = { g_lf_base };
static CobScript g_lf_die_script;
/* A one piece model, which a script needs to be bound again on a load. */
static float    g_lf_pos[9] = { 0, 0, 0, 8, 0, 0, 0, 0, 8 };
static float    g_lf_uv[6];
static uint32_t g_lf_col[3] = { 0xff808080u, 0xff808080u, 0xff808080u };
static uint16_t g_lf_idx[3] = { 0, 1, 2 };
static uint16_t g_lf_node[3];
static uint32_t g_lf_seq[1];
static UnitMesh g_lf_mesh;

static void lf_dying_script(int def, int on) {
    memset(&g_lf_mesh, 0, sizeof g_lf_mesh);
    g_lf_mesh.positions = g_lf_pos;
    g_lf_mesh.uvs = g_lf_uv;
    g_lf_mesh.colors = g_lf_col;
    g_lf_mesh.indices = g_lf_idx;
    g_lf_mesh.vert_node_idx = g_lf_node;
    g_lf_mesh.tri_seq = g_lf_seq;
    g_lf_mesh.vert_count = 3;
    g_lf_mesh.tri_count = 1;
    g_lf_mesh.node_count = 1;
    g_lf_mesh.nodes[0].parent = -1;
    strncpy(g_lf_mesh.nodes[0].name, "base", sizeof g_lf_mesh.nodes[0].name - 1);
    memset(&g_lf_die_script, 0, sizeof g_lf_die_script);
    g_lf_die_script.version = 6;
    g_lf_die_script.code = g_lf_die_code;
    g_lf_die_script.num_code_words = 4;
    g_lf_die_script.script_names = g_lf_die_names;
    g_lf_die_script.script_offsets = g_lf_die_offsets;
    g_lf_die_script.num_scripts = 1;
    g_lf_die_script.num_pieces = 1;
    g_lf_die_script.piece_names = g_lf_die_pieces;
    UnitDef *d = (UnitDef *)Units_GetDef(def);
    d->cob_script = on ? &g_lf_die_script : NULL;
    for (int c = 0; c < 12; c++) d->mesh_per_color[c] = on ? &g_lf_mesh : NULL;
}

/* The defs own what they point at, so a case that failed with the
 * script still lent must not leave it for the next one to free. */
static void lf_release_script(void) {
    for (int k = 0; k < LF_DEF_COUNT; k++) {
        UnitDef *d = (UnitDef *)Units_GetDef(k);
        if (!d || d->cob_script != &g_lf_die_script) continue;
        d->cob_script = NULL;
        for (int c = 0; c < 12; c++) d->mesh_per_color[c] = NULL;
    }
}

/* A unit dying under its script bursts as its death ends, and one saved
 * while it dies still owes the blast after the load: both runs hurt the
 * foe the same and hash the same. */
TEST(a_death_blast_owed_comes_back_with_a_save) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_dying_script(LF_BOMBER, 1);
    int bomber = lf_spawn(LF_BOMBER, 1, LF_TX, LF_ROW);
    int foe = lf_spawn(LF_STURDY, 2, LF_TX + 32, LF_ROW);
    ASSERT(bomber >= 0 && foe >= 0);
    lf_ticks(4);
    ASSERT_EQ_INT(bomber, Units_DebugKillHandle(bomber));
    lf_ticks(2);
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, lf_unit(bomber)->alive);
    ASSERT_EQ_INT(100000, lf_unit(foe)->health);
    char err[256] = { 0 };
    const char *path = "lf_death_save.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t at_save = TAK_SimHash();
    lf_ticks(60);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, lf_unit(bomber)->alive);
    ASSERT_EQ_INT(98000, lf_unit(foe)->health);
    uint32_t want = TAK_SimHash();
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    int applied = Save_Apply(sg, err, sizeof err);
    Save_ReadClose(sg);
    if (applied != 0) printf("(%s) ", err);
    ASSERT_EQ_INT(0, applied);
    ASSERT_EQ_INT((int)at_save, (int)TAK_SimHash());
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, lf_unit(bomber)->alive);
    lf_ticks(60);
    ASSERT_EQ_INT(98000, lf_unit(foe)->health);
    ASSERT_EQ_INT((int)want, (int)TAK_SimHash());
    remove(path);
    lf_dying_script(LF_BOMBER, 0);
    lf_end();
}

/* A unit still dying when its monarch falls and its side is taken off
 * the map bursts then, as the original's removal of a dying unit does
 * (legacy:227574). */
TEST(a_unit_dying_as_its_side_is_taken_off_still_bursts) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_dying_script(LF_BOMBER, 1);
    lf_dying_script(LF_KING, 1);
    int bomber = lf_spawn(LF_BOMBER, 1, LF_TX, LF_ROW);
    int foe = lf_spawn(LF_STURDY, 2, LF_TX + 32, LF_ROW);
    int king = lf_spawn(LF_KING, 1, LF_SX, LF_ROW + 300);
    int rest = lf_spawn(LF_STURDY, 1, LF_SX, LF_ROW - 300);
    ASSERT(bomber >= 0 && foe >= 0 && king >= 0 && rest >= 0);
    lf_ticks(4);
    ASSERT_EQ_INT(bomber, Units_DebugKillHandle(bomber));
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, lf_unit(bomber)->alive);
    ASSERT_EQ_INT(100000, lf_unit(foe)->health);
    ASSERT_EQ_INT(king, Units_DebugKillHandle(king));
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, lf_unit(rest)->alive);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, lf_unit(bomber)->alive);
    ASSERT_EQ_INT(98000, lf_unit(foe)->health);
    lf_ticks(60);
    ASSERT_EQ_INT(98000, lf_unit(foe)->health);
    lf_dying_script(LF_BOMBER, 0);
    lf_dying_script(LF_KING, 0);
    lf_end();
}

/* A selected unit that dies leaves the selection, so the orders panel
 * reads the selected units still standing (legacy:153469-153474). */
TEST(a_unit_that_dies_leaves_the_selection_to_the_rest) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_dying_script(LF_BOMBER, 1);
    int bomber = lf_spawn(LF_BOMBER, 1, LF_TX, LF_ROW);
    int rest = lf_spawn(LF_STURDY, 1, LF_SX, LF_ROW + 300);
    ASSERT(bomber >= 0 && rest >= 0);
    lf_ticks(4);
    Units_SelectSingle(bomber);
    Units_SelectAdd(rest);
    ASSERT_EQ_INT(bomber, Units_DebugKillHandle(bomber));
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, lf_unit(bomber)->alive);
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(rest, sel[0]);
    ASSERT(Units_GetSelectedDef() == Units_GetDef(LF_STURDY));
    lf_ticks(60);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, lf_unit(bomber)->alive);
    ASSERT(Units_GetSelectedDef() == Units_GetDef(LF_STURDY));
    Units_SelectSingle(-1);
    lf_dying_script(LF_BOMBER, 0);
    lf_end();
}

/* ── remastered battlefield rules (D-036) ─────────────────────────── */

/* A rock is indestructible in the original (legacy:128756). Under the
 * remastered rules it takes its file's 3000 and is gone. */
TEST(a_remastered_battle_breaks_a_rock_the_original_cannot) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    int r = lf_place(w, FD_ROCK, 90, 90);
    ASSERT(r >= 0);
    int32_t x = 90 * 16 + 16, y = 90 * 16 + 16;
    lf_ticks(4);
    for (int i = 0; i < 3; i++) ASSERT(Units_DebugBlastAt(s, 0, x, y));
    ASSERT_EQ_INT(1, w->feature_count);
    ASSERT_EQ_INT(0, w->features[r].damage_taken);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    ASSERT(Units_DebugBlastAt(s, 0, x, y));
    ASSERT_EQ_INT(2000, w->features[r].damage_taken);
    ASSERT(Units_DebugBlastAt(s, 0, x, y));
    ASSERT_EQ_INT(0, w->feature_count);
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, x, y, 255));
    lf_end();
}

/* A unitsonly spell leaves scenery alone in the original (legacy:245240)
 * and fells it under the remastered rules. */
TEST(a_sweeping_spell_reaches_scenery_under_the_remastered_rules) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int sw = lf_spawn(LF_SWEEPER, 1, LF_SX, LF_ROW);
    int t = lf_place(w, FD_TREE, 90, 90);
    ASSERT(sw >= 0 && t >= 0);
    lf_ticks(4);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    ASSERT(Units_DebugBlastAt(sw, 0, 90 * 16 + 8, 90 * 16 + 8));
    ASSERT_EQ_INT(FEATURE_FX_DYING, w->features[t].fx);
    lf_end();
}

/* Burning scenery hurts nobody in the original: no feature has the
 * BurnWeapon its loader reads (legacy:127389-127401). Under the
 * remastered rules a unit beside a burning tree takes 25 every 15
 * frames, from no one. */
TEST(fire_hurts_under_the_remastered_rules) {
    int hurt[2] = { 0, 0 };
    for (int rules = 0; rules < 2; rules++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, rules);
        int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
        int by = lf_spawn(LF_TARGET, 2, 100 * 16 + 8, 100 * 16 + 30);
        int t = lf_place(w, FD_TREE, 100, 100);
        ASSERT(s >= 0 && by >= 0 && t >= 0);
        lf_ticks(4);
        ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
        int before = lf_unit(by)->health;
        lf_ticks(130);
        hurt[rules] = before - lf_unit(by)->health;
        lf_end();
    }
    ASSERT_EQ_INT(0, hurt[0]);
    ASSERT(hurt[1] >= 4 * FEATURE_BURN_DAMAGE);
    ASSERT_EQ_INT(0, hurt[1] % FEATURE_BURN_DAMAGE);
}

/* A wall's rubble lets units through in the original. Under the
 * remastered rules it blocks until it is swept, and the route planner's
 * layers follow it both ways. */
TEST(rubble_blocks_until_swept_under_the_remastered_rules) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int wl = lf_place(w, FD_WALL, 90, 90);
    ASSERT(s >= 0 && wl >= 0);
    TAK_PathCacheWarm(w, &w->moveinfo.classes[0], 255, 0, 0);
    int32_t x = 90 * 16 + 16, y = 90 * 16 + 16;
    lf_ticks(4);
    for (int i = 0; i < 6; i++) ASSERT(Units_DebugBlastAt(s, 0, x, y));
    lf_ticks(40);
    for (int i = 0; i < 5; i++) ASSERT(Units_DebugBlastAt(s, 0, x, y));
    lf_ticks(40);
    ASSERT_EQ_INT(FD_WALLB, w->features[wl].global_idx);
    ASSERT_EQ_INT(1, w->features[wl].rubble);
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, x, y, 255));
    ASSERT_EQ_INT(0, TAK_PathDebugCheckCache(w));
    ASSERT_EQ_INT(0, Features_RemoveInstance(w, wl));
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, x, y, 255));
    ASSERT_EQ_INT(0, TAK_PathDebugCheckCache(w));
    lf_end();
}

/* The rules ride in the save with the battle they were set up for. */
TEST(the_remastered_rules_come_back_with_a_save) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 1);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    lf_ticks(4);
    uint32_t on = TAK_SimHash();
    char err[256] = { 0 };
    const char *path = "lf_rules_save.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, 0);
    ASSERT(TAK_SimHash() != on);
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(1, TAK_Rules_On(&Save_Info(sg)->cfg, TAK_ENH_REMASTERED));
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    ASSERT_EQ_INT(1, TAK_Rules_On(&w->cfg, TAK_ENH_REMASTERED));
    ASSERT_EQ_INT((int)on, (int)TAK_SimHash());
    remove(path);
    lf_end();
}

/* ── determinism ───────────────────────────────────────────────────── */

static uint32_t lf_volley_hash(int *out_hurt) {
    GameWorld *w = lf_world(0, 0);
    if (!w) return 0;
    lf_ridge(w, 20);
    Features_AddInstance(w, 0, 62, 110, 1008, 1776, 0, -1);
    int shooters[5] = { LF_ARCHER, LF_BOLT, LF_FIREBALL, LF_LIGHTNING, LF_SIEGE };
    int targets[5];
    for (int i = 0; i < 5; i++) {
        int32_t y = 1400 + i * 96;
        int s = lf_spawn(shooters[i], 1, LF_SX - (i == 4 ? 150 : 0), y);
        targets[i] = lf_spawn(LF_TARGET, 2, LF_TX + (i & 1) * 40, y);
        if (!(i & 1)) lf_spawn(LF_WALL, 2, 1104, y);
        Units_DebugSetAggro(s, UNIT_AGGRO_OFFENSIVE);
        Units_OrderAttack(s, targets[i]);
    }
    for (int i = 0; i < 1200; i++) Units_TickEngines();
    int hurt = 0;
    for (int i = 0; i < 5; i++) if (lf_unit(targets[i])->health < 1000) hurt++;
    *out_hurt = hurt;
    uint32_t h = TAK_SimHash();
    lf_end();
    return h;
}

TEST(a_blocked_volley_hashes_the_same) {
    int hurt_a = 0, hurt_b = 0;
    uint32_t a = lf_volley_hash(&hurt_a);
    uint32_t b = lf_volley_hash(&hurt_b);
    printf("(%08x, %d targets hurt) ", a, hurt_a);
    ASSERT(a != 0);
    ASSERT(hurt_a >= 1);
    ASSERT_EQ_INT((int)a, (int)b);
    ASSERT_EQ_INT(hurt_a, hurt_b);
}

/* ── what a side can see ───────────────────────────────────────────── */

static void lf_fog(GameWorld *w) {
    for (int p = 1; p <= 3; p++) Fog_Update(w, p);
}

/* The volley again with Line of Sight on, a computer's shooters and
 * armed targets that see only 256: return fire answers what it cannot
 * see, the shooters find a place to shoot from past the ridge, and the
 * fog is state. Pinned, so every platform in CI has to
 * reach the same answer. Retaken when the heading each aim was asked
 * for joined the hash; the volley itself did not change. Retaken again
 * when height began to buy sight, since the ridge changes what each
 * side sees, when the lodestone upgrade joined the AI's hash, and when
 * sight came to run in the original's picture rows. */
#define LF_FOG_VOLLEY_HASH 0x8ea9526au

static uint32_t lf_fog_volley_hash(int *out_hurt) {
    GameWorld *w = lf_world(1, 1);
    if (!w) return 0;
    w->cfg.players[0].kind = TAK_SLOT_AI;
    lf_ridge(w, 20);
    Features_AddInstance(w, 0, 62, 110, 1008, 1776, 0, -1);
    int shooters[5] = { LF_ARCHER, LF_BOLT, LF_FIREBALL, LF_LIGHTNING, LF_SIEGE };
    int targets[5];
    for (int i = 0; i < 5; i++) {
        int32_t y = 1400 + i * 96;
        int s = lf_spawn(shooters[i], 1, LF_SX - (i == 4 ? 150 : 0), y);
        targets[i] = lf_spawn(LF_VICTIM, 2, LF_TX + (i & 1) * 40, y);
        if (!(i & 1)) lf_spawn(LF_WALL, 2, 1104, y);
        Units_DebugSetAggro(s, UNIT_AGGRO_OFFENSIVE);
        Units_DebugSetAggro(targets[i], UNIT_AGGRO_OFFENSIVE);
        Units_CommandAttackUnit(s, targets[i]);
    }
    for (int i = 0; i < 2400; i++) {
        if (i % 30 == 0) lf_fog(w);
        Units_TickEngines();
    }
    int hurt = 0;
    for (int i = 0; i < 5; i++) if (lf_unit(targets[i])->health < 1000) hurt++;
    *out_hurt = hurt;
    uint32_t h = TAK_SimHash();
    lf_end();
    return h;
}

TEST(a_volley_in_the_fog_hashes_to_its_pin) {
    int hurt_a = 0, hurt_b = 0;
    uint32_t a = lf_fog_volley_hash(&hurt_a);
    uint32_t b = lf_fog_volley_hash(&hurt_b);
    printf("(%08x, %d targets hurt) ", a, hurt_a);
    ASSERT(hurt_a >= 1);
    ASSERT_EQ_INT((int)a, (int)b);
    ASSERT_EQ_INT((int)LF_FOG_VOLLEY_HASH, (int)a);
}

TEST(a_ranged_unit_waits_to_see_before_it_acquires) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    /* Range 550 against sight 250. */
    int a = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int e = lf_spawn(LF_TARGET, 2, LF_SX + 420, LF_ROW);
    ASSERT(a >= 0 && e >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    lf_fog(w);
    for (int i = 0; i < 30; i++) Units_TickEngines();
    ASSERT_EQ_INT(-1, lf_unit(a)->target);
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(lf_unit(e)));
    int sp = lf_spawn(LF_SPOTTER, 1, LF_SX + 300, LF_ROW + 64);
    ASSERT(sp >= 0);
    lf_fog(w);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT_EQ_INT(1, Units_IsVisibleToLocalPlayer(lf_unit(e)));
    ASSERT_EQ_INT(e, lf_unit(a)->target);
    lf_end();
}

/* The original lights its sight round the viewer's map cell in picture
 * rows (legacy:167450-167453), and shows a unit by its box's two north
 * corners at the model's top and two south corners at its base, each on
 * its picture row (legacy:206797-206895). On level ground 64 high a
 * spotter's 250 shows a dummy 256 north, 334 south and 287 east, and
 * true 3D sight (D-061) 255 each way. The distances come from the
 * original's rule worked out apart from the engine. */
TEST(the_original_sees_further_south_than_north) {
    static const int32_t seen[2][3] = { { 256, 334, 287 }, { 255, 255, 255 } };
    for (int k = 0; k < 2; k++) {
        GameWorld *w = lf_world(1, 1);
        ASSERT_NOT_NULL(w);
        if (k) w->cfg.enhancements = 1u << TAK_ENH_TRUE_3D_SIGHT;
        int sp = lf_spawn(LF_SPOTTER, 1, 1616, 1616);
        int t = lf_spawn(LF_TARGET, 2, 2400, 2400);
        ASSERT(sp >= 0 && t >= 0);
        lf_fog(w);
        static const int32_t dir[3][2] = { { 0, -1 }, { 0, 1 }, { 1, 0 } };
        for (int d = 0; d < 3; d++) {
            int32_t far = seen[k][d];
            ASSERT_EQ_INT(0, Units_DebugPlace(t, 1616 + dir[d][0] * far, 1616 + dir[d][1] * far));
            ASSERT_EQ_INT(1, Units_SideSees(1, t));
            far++;
            ASSERT_EQ_INT(0, Units_DebugPlace(t, 1616 + dir[d][0] * far, 1616 + dir[d][1] * far));
            ASSERT_EQ_INT(0, Units_SideSees(1, t));
        }
        lf_end();
    }
}

/* Radar shows a unit beyond sight as a blip on the minimap and nowhere
 * else: its side neither sees nor targets it (legacy:208642-208655,
 * legacy:208580-208590). */
TEST(radar_shows_a_blip_beyond_sight_and_nothing_more) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    int r = lf_spawn(LF_RADAR, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    int far = lf_spawn(LF_TARGET, 2, LF_SX + 700, LF_ROW);
    ASSERT(r >= 0 && near >= 0 && far >= 0);
    lf_fog(w);
    Units_TickEngines();
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(lf_unit(near)));
    ASSERT_EQ_INT(0, Units_SideSees(1, near));
    ASSERT_EQ_INT(1, Units_RadarShowsToLocalPlayer(lf_unit(near)));
    ASSERT_EQ_INT(0, Units_RadarShowsToLocalPlayer(lf_unit(far)));
    ASSERT_EQ_INT(0, Units_RadarShowsToLocalPlayer(lf_unit(r)));
    lf_end();
}

/* radardistancejam, ours for mods: an enemy jammer hides what stands
 * within its radius from radar, an ally's hides nothing. */
TEST(an_enemy_radar_jammer_hides_blips_and_an_allys_does_not) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    int r = lf_spawn(LF_RADAR, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    int ally = lf_spawn(LF_JAMMER, 3, LF_SX + 450, LF_ROW + 64);
    ASSERT(r >= 0 && near >= 0 && ally >= 0);
    lf_fog(w);
    Units_TickEngines();
    ASSERT_EQ_INT(1, Units_RadarShowsToLocalPlayer(lf_unit(near)));
    int jam = lf_spawn(LF_JAMMER, 2, LF_SX + 450, LF_ROW - 64);
    ASSERT(jam >= 0);
    for (int i = 0; i < 12; i++) Units_TickEngines();   /* the next marking */
    ASSERT_EQ_INT(0, Units_RadarShowsToLocalPlayer(lf_unit(near)));
    /* With a switch it comes on when built and jams only while on, by the
     * call the Active and Inactive order lands on. */
    UnitDef *jd = (UnitDef *)Units_GetDef(LF_JAMMER);
    jd->onoffable = 1;
    jd->activate_when_built = 1;
    for (int i = 0; i < 12; i++) Units_TickEngines();
    ASSERT_EQ_INT(1, Units_OnOffState(jam));
    ASSERT_EQ_INT(0, Units_RadarShowsToLocalPlayer(lf_unit(near)));
    Units_SetOnOff(jam, 0);
    ASSERT_EQ_INT(0, Units_OnOffState(jam));
    for (int i = 0; i < 12; i++) Units_TickEngines();
    ASSERT_EQ_INT(1, Units_RadarShowsToLocalPlayer(lf_unit(near)));
    lf_end();
}

/* The original's return fire has no sight test and shows the side
 * nothing: the victim answers a shooter in its reach that its player
 * cannot see, and the shooter stays unseen. */
TEST(a_hit_is_answered_and_leaves_its_shooter_unseen) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    int v = lf_spawn(LF_VICTIM, 1, LF_SX, LF_ROW);
    int s = lf_spawn(LF_BOLT, 2, LF_SX + 450, LF_ROW);
    ASSERT(v >= 0 && s >= 0);
    Units_DebugSetAggro(v, UNIT_AGGRO_OFFENSIVE);
    lf_fog(w);
    ASSERT_EQ_INT(0, Units_SideSees(1, s));
    LfShot r = lf_fire(s, v, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(v)->health < 1000);
    ASSERT_EQ_INT(s, lf_unit(v)->target);
    ASSERT_EQ_INT(0, Units_SideSees(1, s));
    ASSERT_EQ_INT(0, Units_SideSees(3, s));
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(lf_unit(s)));
    lf_end();
}

TEST(return_fire_needs_the_shooter_in_reach) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    /* Reach 550 and no leash against a shooter 700 away. */
    int v = lf_spawn(LF_VICTIM, 1, LF_SX, LF_ROW);
    int s = lf_spawn(LF_LONGBOW, 2, LF_SX + 700, LF_ROW);
    int sp = lf_spawn(LF_SPOTTER, 1, LF_SX + 680, LF_ROW + 64);
    ASSERT(v >= 0 && s >= 0 && sp >= 0);
    Units_DebugSetAggro(v, UNIT_AGGRO_OFFENSIVE);
    lf_fog(w);
    ASSERT_EQ_INT(1, Units_SideSees(1, s));
    LfShot r = lf_fire(s, v, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(v)->health < 1000);
    ASSERT_EQ_INT(-1, lf_unit(v)->target);
    ASSERT_EQ_INT(UNIT_CMD_NONE, lf_unit(v)->cmd_kind);
    lf_end();
}

TEST(a_blade_answers_a_seen_shooter_inside_its_leash) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    /* Nine tenths of a 500 leash is 450. */
    int v = lf_spawn(LF_SWORD, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_BOLT, 2, LF_SX + 400, LF_ROW);
    int sp = lf_spawn(LF_SPOTTER, 1, LF_SX + 400, LF_ROW + 64);
    ASSERT(v >= 0 && near >= 0 && sp >= 0);
    Units_DebugSetAggro(v, UNIT_AGGRO_OFFENSIVE);
    lf_fog(w);
    LfShot r = lf_fire(near, v, 300);
    ASSERT(r.fired);
    ASSERT_EQ_INT(near, lf_unit(v)->target);
    lf_end();

    w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    v = lf_spawn(LF_SWORD, 1, LF_SX, LF_ROW);
    int far = lf_spawn(LF_BOLT, 2, LF_SX + 500, LF_ROW);
    sp = lf_spawn(LF_SPOTTER, 1, LF_SX + 500, LF_ROW + 64);
    ASSERT(v >= 0 && far >= 0 && sp >= 0);
    Units_DebugSetAggro(v, UNIT_AGGRO_OFFENSIVE);
    lf_fog(w);
    r = lf_fire(far, v, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(v)->health < 1000);
    ASSERT_EQ_INT(-1, lf_unit(v)->target);
    lf_end();
}

/* A building has no leash, so it answers only a shooter its weapon
 * reaches, past its minrange, and goes on firing at what it can hit.
 * The shooter on the diagonal stands 540 away, which the leash's
 * measure, the longer side plus a quarter of the shorter, reads as 477. */
TEST(a_tower_answers_only_what_it_can_reach) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int tw = Units_Spawn(LF_TOWER, 1, 0, 1600, 1600);
    int far = lf_spawn(LF_LONGBOW, 2, 1600 + 382, 1600 + 382);
    int near = lf_spawn(LF_BOLT, 2, 1600 + 150, 1600);
    ASSERT(tw >= 0 && far >= 0 && near >= 0);
    Units_DebugSetAggro(tw, UNIT_AGGRO_OFFENSIVE);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT_EQ_INT(-1, lf_unit(tw)->target);
    LfShot r = lf_fire(far, tw, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(tw)->health < 2000);
    ASSERT_EQ_INT(-1, lf_unit(tw)->target);
    int hurt = lf_unit(tw)->health;
    r = lf_fire(near, tw, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(tw)->health < hurt);
    ASSERT_EQ_INT(-1, lf_unit(tw)->target);
    int knight = lf_spawn(LF_TARGET, 2, 1600, 1600 + 300);
    ASSERT(knight >= 0);
    for (int i = 0; i < 120 && lf_unit(knight)->health == 1000; i++)
        Units_TickEngines();
    ASSERT_EQ_INT(knight, lf_unit(tw)->target);
    ASSERT(lf_unit(knight)->health < 1000);
    lf_end();
}

/* A computer's monarch hit at its work drops the build only to answer
 * the shooter, which its side need not see. One it cannot answer,
 * beyond its reach with no leash, it builds on through. */
TEST(an_ai_monarch_at_work_answers_a_shooter_or_builds_on) {
    for (int k = 0; k < 2; k++) {
        GameWorld *w = lf_world(1, 1);
        ASSERT_NOT_NULL(w);
        w->cfg.players[1].kind = TAK_SLOT_AI;
        int king = lf_spawn(LF_KING, 2, LF_SX, LF_ROW);
        int s = k == 0 ? lf_spawn(LF_BOLT, 1, LF_SX - 450, LF_ROW)
                       : lf_spawn(LF_LONGBOW, 1, LF_SX - 700, LF_ROW);
        ASSERT(king >= 0 && s >= 0);
        Units_DebugSetAggro(king, UNIT_AGGRO_OFFENSIVE);
        ASSERT(Units_BeginBuildingForUnit(king, LF_WALL, LF_SX + 64,
                                          LF_ROW + 64) >= 0);
        lf_fog(w);
        ASSERT_EQ_INT(0, Units_SideSees(2, s));
        LfShot r = lf_fire(s, king, 300);
        ASSERT(r.fired);
        ASSERT(lf_unit(king)->health < 3000);
        for (int i = 0; i < 10; i++) Units_TickEngines();
        const Unit *m = lf_unit(king);
        printf("(%s: order %d, target %d) ", k == 0 ? "in reach" : "beyond it",
               (int)m->cmd_kind, (int)m->target);
        if (k == 0) ASSERT_EQ_INT(s, m->target);
        else        ASSERT_EQ_INT(UNIT_CMD_BUILD, m->cmd_kind);
        lf_end();
    }
}

/* D-025: a unit lets go of a target it picked for itself once three
 * shots in a row stop short of it, and passes it over for a while, so
 * it takes one it can hit. A player's own attack order keeps firing,
 * and a computer's is let go like a target it picked. */
TEST(a_unit_lets_go_of_a_target_its_shots_cannot_reach) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 40);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_DEFENSIVE);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT_EQ_INT(hid, lf_unit(a)->target);
    int open = lf_spawn(LF_TARGET, 2, LF_SX - 450, LF_ROW);
    ASSERT(open >= 0);
    int ticks = 0;
    while (lf_unit(a)->target == hid && ticks < 600) {
        Units_TickEngines();
        ticks++;
    }
    printf("(let go after %d ticks) ", ticks);
    ASSERT(lf_unit(a)->target != hid);
    ASSERT_EQ_INT(1000, lf_unit(hid)->health);
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, hid));
    for (int i = 0; i < 240; i++) Units_TickEngines();
    ASSERT_EQ_INT(open, lf_unit(a)->target);
    ASSERT(lf_unit(open)->health < 1000);
    lf_end();

    /* A computer's order at a target a tower cannot hit is let go too. */
    w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->cfg.players[0].kind = TAK_SLOT_AI;
    lf_ridge(w, 40);
    a = lf_spawn(LF_TOWER, 1, LF_SX, LF_ROW);
    hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    Units_CommandAttackUnit(a, hid);
    ASSERT_EQ_INT(hid, lf_unit(a)->target);
    ticks = 0;
    while (lf_unit(a)->target == hid && ticks < 6000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT(lf_unit(a)->target != hid);
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, hid));
    lf_end();
}

/* A shot that stops short sends a walker up to its target and round it
 * until one lands (legacy:11103-11131, legacy:11198-11311). It stays on
 * an order, never goes further from the target than it stood, and stops
 * walking once a shot lands. */
static int lf_relocate_run(int order, int stance, int *out_hurt, int32_t *out_far,
                           int32_t *out_x, uint32_t *out_hash) {
    GameWorld *w = lf_world(0, 0);
    if (!w) return -1;
    /* A rock on the line, a cell wide and taller than any shot. */
    if (Features_AddInstance(w, 0, 62, 99, 1008, 1600, 0, -1) < 0) return -1;
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    if (a < 0 || t < 0) return -1;
    Units_DebugSetAggro(a, stance);
    if (order && !Units_OrderAttack(a, t)) return -1;
    int32_t far = 0;
    int kept = 1;
    for (int i = 0; i < 3000; i++) {
        Units_TickEngines();
        int64_t dx = (int64_t)lf_unit(a)->world_x - LF_SX - 400;
        int64_t dy = (int64_t)lf_unit(a)->world_y - LF_ROW;
        int32_t d = (int32_t)sqrt((double)(dx * dx + dy * dy));
        if (i > 4 && d > far) far = d;
        if (i > 4 && lf_unit(a)->target != t && lf_unit(t)->alive == UNIT_ALIVE_ACTIVE) kept = 0;
        if (lf_unit(t)->health < 1000) break;
    }
    *out_hurt = lf_unit(t)->alive == UNIT_ALIVE_ACTIVE ? 1000 - lf_unit(t)->health : 1000;
    *out_far = far;
    *out_x = lf_unit(a)->world_x;
    *out_hash = TAK_SimHash();
    lf_end();
    return kept;
}

TEST(a_walker_whose_shots_stop_short_finds_a_place_to_shoot_from) {
    int hurt = 0, hurt2 = 0;
    int32_t far = 0, x = 0, far2 = 0, x2 = 0;
    uint32_t h = 0, h2 = 0;
    int kept = lf_relocate_run(1, UNIT_AGGRO_DEFENSIVE, &hurt, &far, &x, &h);
    int kept2 = lf_relocate_run(1, UNIT_AGGRO_DEFENSIVE, &hurt2, &far2, &x2, &h2);
    printf("(hurt %d, standing at x %d, never further than %d) ", hurt, x, far);
    ASSERT_EQ_INT(1, kept);
    ASSERT(hurt > 0);
    /* It walks no further from the target than where it stood, give or
     * take the steps a route round the rock takes. */
    ASSERT(far <= 400 + 48);
    ASSERT_EQ_INT((int)h, (int)h2);
    ASSERT_EQ_INT(hurt, hurt2);
    ASSERT_EQ_INT(x, x2);
    ASSERT_EQ_INT(kept, kept2);

    /* One on maneuver that took the target for itself does the same. */
    kept = lf_relocate_run(0, UNIT_AGGRO_OFFENSIVE, &hurt, &far, &x, &h);
    printf("(on its own hurt %d) ", hurt);
    ASSERT(hurt > 0);

    /* One holding position stands, and lets go. */
    kept = lf_relocate_run(0, UNIT_AGGRO_DEFENSIVE, &hurt, &far, &x, &h);
    ASSERT_EQ_INT(0, hurt);
    ASSERT_EQ_INT(LF_SX, x);
    ASSERT_EQ_INT(0, kept);
}

/* A wall of a ridge no shot passes and no walker climbs, the whole way
 * across. A player's order and a mission script's hold on however long,
 * and a walker that took the target for itself gives up on it and does
 * not take it again on its way home (D-025). */
TEST(a_walker_that_can_find_no_place_gives_up_only_on_its_own_target) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->moveinfo.classes[0].max_slope = 30;
    lf_ridge(w, 150);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    ASSERT(Units_OrderAttack(a, hid));
    for (int i = 0; i < 3000; i++) Units_TickEngines();
    ASSERT_EQ_INT(hid, lf_unit(a)->target);
    ASSERT_EQ_INT(0, (int)lf_unit(a)->skip_id);
    ASSERT_EQ_INT(1000, lf_unit(hid)->health);
    lf_end();

    w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->moveinfo.classes[0].max_slope = 30;
    lf_ridge(w, 150);
    a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    int ticks = 0;
    while (lf_unit(a)->skip_id == 0 && ticks < 12000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT(lf_unit(a)->skip_id != 0);
    int again = 0;
    for (int i = 0; i < 590; i++) {
        Units_TickEngines();
        if (lf_unit(a)->target == hid) again = 1;
    }
    printf("(let go after %d ticks) ", ticks);
    lf_end();
    ASSERT_EQ_INT(0, again);
}

/* Saved on its way to a point round the target, a walker goes on as it
 * would have. */
TEST(a_walk_to_a_better_place_saved_and_loaded_runs_on_the_same) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->moveinfo.classes[0].max_slope = 30;
    lf_ridge(w, 150);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    ASSERT(Units_OrderAttack(a, hid));
    int ticks = 0;
    while (((lf_unit(a)->blocked_shots >> 3) & 7) != 5 && ticks < 6000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT_EQ_INT(5, (lf_unit(a)->blocked_shots >> 3) & 7);
    ASSERT(lf_unit(a)->blocked_shots & 0x40);
    char err[256] = { 0 };
    const char *path = "lf_walk_save.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t at_save = TAK_SimHash();
    lf_ticks(600);
    uint32_t want = TAK_SimHash();
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    ASSERT_EQ_INT((int)at_save, (int)TAK_SimHash());
    lf_ticks(600);
    ASSERT_EQ_INT((int)want, (int)TAK_SimHash());
    remove(path);
    lf_end();
}

/* A point its target has since left out of reach is given up, not walked
 * to and back from for good. */
TEST(a_point_its_target_has_left_is_given_up) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->moveinfo.classes[0].max_slope = 30;
    lf_ridge(w, 150);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    ASSERT(Units_OrderAttack(a, hid));
    int ticks = 0;
    while (((lf_unit(a)->blocked_shots >> 3) & 7) != 5 && ticks < 6000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT_EQ_INT(5, (lf_unit(a)->blocked_shots >> 3) & 7);
    ASSERT(lf_unit(a)->blocked_shots & 0x40);
    ((Unit *)lf_unit(a))->cmd_x = LF_SX - 1600;   /* test-only mutation */
    lf_ticks(2);
    ASSERT_EQ_INT(0, lf_unit(a)->blocked_shots & 0x40);
    lf_end();
}

/* A walker on an order stands once its shots land, and stays there
 * while they go on landing. */
TEST(a_walker_whose_shots_land_does_not_move) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && t >= 0);
    ASSERT(Units_OrderAttack(a, t));
    int moved = 0, hurt = 0;
    for (int i = 0; i < 1200; i++) {
        Units_TickEngines();
        if (lf_unit(a)->world_x != LF_SX || lf_unit(a)->world_y != LF_ROW) moved = 1;
    }
    hurt = lf_unit(t)->health < lf_unit(t)->max_health;
    lf_end();
    ASSERT_EQ_INT(0, moved);
    ASSERT(hurt);
}

/* A unit that cannot move stays off what it could not hit for a minute
 * unless that moves or hits back, rather than ten seconds (our addition
 * to D-025). */
TEST(a_fixed_unit_stays_off_what_it_cannot_hit) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 40);
    int a = lf_spawn(LF_TOWER, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    int ticks = 0;
    while (lf_unit(a)->skip_id == 0 && ticks < 12000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT(lf_unit(a)->skip_id != 0);
    ASSERT_EQ_INT(-1, lf_unit(a)->target);
    int taken = 0;
    for (int i = 0; i < 2400; i++) {
        Units_TickEngines();
        if (lf_unit(a)->target == hid) taken = 1;
    }
    printf("(let go after %d ticks) ", ticks);
    ASSERT_EQ_INT(0, taken);
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, hid));
    /* What stood in the way may have gone: it tries again in a minute. */
    for (int i = 0; i < 1300 && !taken; i++) {
        Units_TickEngines();
        if (lf_unit(a)->target == hid) taken = 1;
    }
    ASSERT_EQ_INT(1, taken);
    ticks = 0;
    while (lf_unit(a)->target == hid && ticks < 12000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, hid));
    ASSERT(Units_OrderMove(hid, LF_SX + 400, LF_ROW + 200));
    while (lf_unit(hid)->world_y < LF_ROW + 40 && ticks < 12000) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT_EQ_INT(1, Units_CanAttackTarget(a, hid));
    lf_end();
}

/* A search takes nothing its weapon cannot hurt (legacy:21165-21167), so
 * a lodestone next door does not keep a wolf from what walks past. */
TEST(a_search_passes_over_what_its_weapon_cannot_hurt) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_PICKY, 1, LF_SX, LF_ROW);
    int stone = lf_spawn(LF_STONE, 2, LF_SX + 60, LF_ROW);
    int walker = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW);
    ASSERT(a >= 0 && stone >= 0 && walker >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    int took = lf_unit(a)->target;
    lf_end();
    ASSERT_EQ_INT(walker, took);
}

/* The two bow tower against a stone beside it and a dummy further off
 * and clear of it, with or without weaponswitching. The harm done to each in 10 s. */
static int lf_twobow_run(int switching, int *stone_harm, int *dummy_harm) {
    if (!lf_world(0, 0)) return -1;
    UnitDef *d = (UnitDef *)Units_GetDef(LF_TWOBOW);
    if (switching) d->cap_flags |= UNIT_CAP_W_SWITCH;
    int a = lf_spawn(LF_TWOBOW, 1, LF_SX, LF_ROW);
    int stone = lf_spawn(LF_STONE, 2, LF_SX + 150, LF_ROW);
    int dummy = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW + 250);
    if (a < 0 || stone < 0 || dummy < 0) return -1;
    Units_DebugSetAggro(a, UNIT_AGGRO_DEFENSIVE);
    for (int i = 0; i < 600; i++) Units_TickEngines();
    *stone_harm = lf_unit(stone)->max_health - lf_unit(stone)->health;
    *dummy_harm = lf_unit(dummy)->max_health - lf_unit(dummy)->health;
    lf_end();
    return 0;
}

/* Without weaponswitching every weapon fires, each at a target of its
 * own, and with it only the weapon in hand (legacy:19247-19285,
 * legacy:233882-233896). */
TEST(a_tower_fires_both_its_bows_each_at_its_own_target) {
    int stone = 0, dummy = 0, sw_stone = 0, sw_dummy = 0;
    ASSERT_EQ_INT(0, lf_twobow_run(0, &stone, &dummy));
    ASSERT_EQ_INT(0, lf_twobow_run(1, &sw_stone, &sw_dummy));
    printf("(stone %d dummy %d, switching %d %d) ", stone, dummy, sw_stone, sw_dummy);
    ASSERT(stone > 0);
    ASSERT(dummy > 0);
    ASSERT(sw_stone > 0);
    ASSERT_EQ_INT(0, sw_dummy);
}

/* A tower on hold fire told to attack shoots with both bows, as a
 * structure's attack heeds no fire order (legacy:9092-9158), and one
 * standing by lets a bow's target go once it walks out of reach and
 * takes another in reach (legacy:9166-9213). */
TEST(a_tower_on_hold_fire_attacks_with_both_bows) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_TWOBOW, 1, LF_SX, LF_ROW);
    int dummy = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
    ASSERT(a >= 0 && dummy >= 0);
    ASSERT(Units_OrderAttack(a, dummy));
    for (int i = 0; i < 600; i++) Units_TickEngines();
    int harm = lf_unit(dummy)->max_health - lf_unit(dummy)->health;
    lf_end();
    printf("(harm %d) ", harm);
    ASSERT_EQ_INT(80, harm);
}

TEST(a_bow_lets_go_of_what_walks_out_of_reach) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_TWOBOW, 1, LF_SX, LF_ROW);
    int stone = lf_spawn(LF_STONE, 2, LF_SX + 150, LF_ROW);
    int away = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW + 250);
    ASSERT(a >= 0 && stone >= 0 && away >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_DEFENSIVE);
    for (int i = 0; i < 60; i++) Units_TickEngines();
    ASSERT_EQ_INT((int)lf_unit(away)->stable_id, (int)lf_unit(a)->slot_id[1]);
    ASSERT(Units_OrderMove(away, LF_SX + 1300, LF_ROW + 250));
    for (int i = 0; i < 2000; i++) Units_TickEngines();
    int near = lf_spawn(LF_TARGET, 2, LF_SX - 300, LF_ROW + 200);
    ASSERT(near >= 0);
    for (int i = 0; i < 900; i++) Units_TickEngines();
    int harm = lf_unit(near)->max_health - lf_unit(near)->health;
    lf_end();
    printf("(harm to the one in reach %d) ", harm);
    ASSERT(harm > 0);
}

/* An archer sent at a target far off is shot at by a tower beside its
 * way. Its weapon takes the tower while the target is out of reach and
 * fires as it walks, and the attack goes on (legacy:15187-15215). */
TEST(a_unit_walking_to_its_target_answers_what_shoots_it) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int far = lf_spawn(LF_STURDY, 2, LF_SX + 1600, LF_ROW);
    int tower = lf_spawn(LF_TOWER, 2, LF_SX + 200, LF_ROW - 300);
    ASSERT(a >= 0 && far >= 0 && tower >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    Units_DebugSetAggro(tower, UNIT_AGGRO_DEFENSIVE);
    ASSERT(Units_OrderAttack(a, far));
    for (int i = 0; i < 1800; i++) Units_TickEngines();
    int harm = lf_unit(tower)->max_health - lf_unit(tower)->health;
    int cmd = lf_unit(a)->cmd_kind, target = lf_unit(a)->target;
    lf_end();
    printf("(tower took %d) ", harm);
    ASSERT(harm > 0);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, cmd);
    ASSERT_EQ_INT(far, target);
}

/* Ours (#503): an archer in a fight it picked turns on a flyer that hits
 * a friend within its reach. */
TEST(an_archer_turns_on_a_flyer_hitting_a_friend) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *fd = (UnitDef *)Units_GetDef(LF_HAWK);
    fd->weapons[0] = Units_GetDef(LF_ARCHER)->weapons[0];
    fd->num_weapons = 1;
    int a = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int foe = lf_spawn(LF_STURDY, 2, LF_SX + 300, LF_ROW);
    int friend_ = lf_spawn(LF_STURDY, 1, LF_SX + 450, LF_ROW + 250);
    int hawk = lf_spawn(LF_HAWK, 2, LF_SX + 300, LF_ROW + 400);
    ASSERT(a >= 0 && foe >= 0 && friend_ >= 0 && hawk >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_DEFENSIVE);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT_EQ_INT(foe, lf_unit(a)->target);
    Units_DebugSetAggro(hawk, UNIT_AGGRO_OFFENSIVE);
    int hit = 0, turned = 0;
    for (int i = 0; i < 1800 && !turned; i++) {
        Units_TickEngines();
        if (lf_unit(friend_)->health < lf_unit(friend_)->max_health) hit = 1;
        turned = lf_unit(a)->target == hawk;
    }
    lf_end();
    printf("(friend hit %d, turned %d) ", hit, turned);
    ASSERT_EQ_INT(1, hit);
    ASSERT_EQ_INT(1, turned);
}

/* Tracking a walker is no turn to a script: under a degree a frame the
 * original sends no TurnDirection, and scripts walk the legs while one
 * is set (legacy:183163-183172). */
static int lf_tracking_signals(int gap, int *turned) {
    if (!lf_world(0, 0)) return -1;
    int a = lf_spawn(LF_TRACKER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + gap, LF_ROW - 260);
    if (a < 0 || t < 0) return -1;
    Units_DebugSetAggro(t, UNIT_AGGRO_PASSIVE);
    if (!Units_OrderAttack(a, t)) return -1;
    for (int i = 0; i < 60; i++) Units_TickEngines();
    if (!Units_OrderMove(t, LF_SX + gap, LF_ROW + 260)) return -1;
    int changes = 0, was = lf_unit(a)->turn_dir_sign;
    float h0 = lf_unit(a)->heading;
    for (int i = 0; i < 840; i++) {
        Units_TickEngines();
        int now = lf_unit(a)->turn_dir_sign;
        if (now != was) changes++;
        was = now;
    }
    *turned = lf_unit(a)->heading != h0;
    lf_end();
    return changes;
}

TEST(a_unit_tracking_a_walker_sends_no_turn_signal) {
    int turned = 0, close_turned = 0;
    int far = lf_tracking_signals(300, &turned);
    int close = lf_tracking_signals(90, &close_turned);
    printf("(%d turn signals at 300 px, %d at 90 px) ", far, close);
    ASSERT(turned);
    ASSERT(close_turned);
    ASSERT_EQ_INT(0, far);
    ASSERT_EQ_INT(0, close);
}

/* D-025 never keeps a unit from answering what it passed over: a hit
 * from the skipped unit ends the skip, and so does either one moving
 * more than 32 px from where it stood. */
TEST(a_skip_ends_when_the_skipped_unit_strikes_or_either_moves) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 40);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int mage = lf_spawn(LF_SPELL, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && mage >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_DEFENSIVE);
    for (int i = 0; i < 600 && lf_unit(a)->skip_id == 0; i++)
        Units_TickEngines();
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, mage));
    /* The spell passes the ridge. */
    LfShot r = lf_fire(mage, a, 300);
    ASSERT(r.fired);
    ASSERT(lf_unit(a)->health < 300);
    ASSERT_EQ_INT(mage, lf_unit(a)->target);
    ASSERT_EQ_INT(1, Units_CanAttackTarget(a, mage));
    lf_end();

    w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_ridge(w, 40);
    a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_DEFENSIVE);
    for (int i = 0; i < 600 && lf_unit(a)->skip_id == 0; i++)
        Units_TickEngines();
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, hid));
    ASSERT(Units_OrderMove(hid, LF_SX + 400, LF_ROW + 200));
    int ticks = 0;
    while (lf_unit(hid)->world_y < LF_ROW + 20 && ticks < 300) {
        Units_TickEngines();
        ticks++;
    }
    ASSERT_EQ_INT(0, Units_CanAttackTarget(a, hid));
    while (lf_unit(hid)->world_y < LF_ROW + 40 && ticks < 300) {
        Units_TickEngines();
        ticks++;
    }
    printf("(moved 40 px in %d ticks) ", ticks);
    ASSERT_EQ_INT(1, Units_CanAttackTarget(a, hid));
    lf_end();
}

/* A mission script's attack order holds like a player's whoever owns
 * the unit, so a computer's army sent at a unit keeps firing. */
TEST(a_mission_scripts_attack_order_is_never_let_go) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->cfg.players[0].kind = TAK_SLOT_AI;
    lf_ridge(w, 40);
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int hid = lf_spawn(LF_TARGET, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && hid >= 0);
    ASSERT(Units_OrderAttackHeld(a, hid));
    for (int i = 0; i < 600; i++) Units_TickEngines();
    ASSERT_EQ_INT(hid, lf_unit(a)->target);
    ASSERT_EQ_INT(0, (int)lf_unit(a)->skip_id);
    lf_end();
}

TEST(a_building_is_drawn_when_its_side_can_take_it) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    /* The spotter lights a west corner of the keep's box, 56 px from
     * its centre, and not the centre itself (legacy:206797-206895). */
    int k = lf_spawn(LF_KEEP, 2, 1560, LF_ROW);
    int sp = lf_spawn(LF_SPOTTER, 1, 1250, LF_ROW);
    ASSERT(k >= 0 && sp >= 0);
    lf_fog(w);
    ASSERT_EQ_INT(0, Fog_ShowsPoint(w, 1560, LF_ROW, LF_GROUND));
    ASSERT_EQ_INT(1, Units_SideSees(1, k));
    ASSERT_EQ_INT(1, Units_IsVisibleToLocalPlayer(lf_unit(k)));
    Units_DebugRemove(sp);
    sp = lf_spawn(LF_SPOTTER, 1, 1210, LF_ROW);
    ASSERT(sp >= 0);
    lf_fog(w);
    ASSERT_EQ_INT(0, Units_SideSees(1, k));
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(lf_unit(k)));
    lf_end();
}

/* An archer shut in a ring too steep to climb, its target far out of
 * range: the route search gives up, and the attack order is kept and
 * tried again, as the original's attack keeps closing
 * (legacy:246390-246428). */
TEST(an_attack_on_a_target_out_of_reach_is_kept) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    w->moveinfo.classes[0].max_slope = 30;
    lf_heights(w, 30, 50, 90, 91, 250);
    lf_heights(w, 30, 50, 109, 110, 250);
    lf_heights(w, 30, 31, 90, 110, 250);
    lf_heights(w, 49, 50, 90, 110, 250);
    TAK_PathCacheReset();
    int target = lf_spawn(LF_TARGET, 2, 150 * 16, 100 * 16);
    int archer = lf_spawn(LF_ARCHER, 1, 40 * 16, 100 * 16);
    ASSERT(target >= 0 && archer >= 0);
    ASSERT_EQ_INT(1, Units_OrderAttack(archer, target));
    int dropped = -1;
    for (int t = 0; t < 2400; t++) {
        Units_TickEngines();
        if (dropped < 0 && lf_unit(archer)->cmd_kind != UNIT_CMD_ATTACK) dropped = t;
    }
    printf("(dropped at %d) ", dropped);
    int kind = lf_unit(archer)->cmd_kind, held = lf_unit(archer)->target;
    int ax = lf_unit(archer)->world_x / 16, esc = lf_unit(archer)->stall_esc;
    lf_end();
    printf("(order %d, target %d, at cell %d, rung %d) ", kind, held, ax, esc);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, kind);
    ASSERT_EQ_INT(target, held);
}

/* ── combat rules ──────────────────────────────────────────────────── */

/* One blow from `striker` on `victim`, in hit points. */
static int lf_blow(int striker, int victim) {
    int before = lf_unit(victim)->health;
    if (!Units_DebugFireAt(striker, 0, victim)) return -1;
    return before - lf_unit(victim)->health;
}

/* Attack and armour each go up a tenth a level, to level 10
 * (legacy:232971-232984, legacy:235826-235862). */
TEST(a_veteran_hits_harder_and_takes_less) {
    ASSERT_EQ_INT(150, Units_ScaleDamageVeteran(100, 100, 5, 0, 100));
    ASSERT_EQ_INT(66, Units_ScaleDamageVeteran(100, 100, 0, 5, 100));
    ASSERT_EQ_INT(200, Units_ScaleDamageVeteran(100, 100, 12, 0, 100));
    ASSERT_EQ_INT(300, Units_ScaleDamageVeteran(200, 100, 5, 0, 100));
    ASSERT_EQ_INT(1, Units_ScaleDamageVeteran(100, 100, 0, 10, 1));

    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_VETERAN, 1, LF_SX, LF_ROW);
    int b = lf_spawn(LF_VETERAN, 2, LF_SX + 24, LF_ROW);
    ASSERT(a >= 0 && b >= 0);
    int plain = lf_blow(a, b);
    Units_DebugSetVeteranLevel(a, 5);
    int veteran = lf_blow(a, b);
    Units_DebugSetVeteranLevel(b, 5);
    int even = lf_blow(a, b);
    Units_DebugSetVeteranLevel(a, 0);
    int armoured = lf_blow(a, b);
    /* Past 10 counts as 10. */
    Units_DebugSetVeteranLevel(a, 15);
    Units_DebugSetVeteranLevel(b, 0);
    int capped = lf_blow(a, b);
    lf_end();
    printf("(%d %d %d %d %d) ", plain, veteran, even, armoured, capped);
    ASSERT_EQ_INT(100, plain);
    ASSERT_EQ_INT(150, veteran);
    ASSERT_EQ_INT(100, even);
    ASSERT_EQ_INT(66, armoured);
    ASSERT_EQ_INT(200, capped);
}

/* A weapon is melee by type = Melee (legacy:249726), not by its name or
 * its reach. */
TEST(a_weapon_is_melee_by_its_type) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    ASSERT_EQ_INT(1, Units_WeaponIsMelee(LF_BONE, 0));
    ASSERT_EQ_INT(1, Units_WeaponIsMelee(LF_SWORD, 0));
    ASSERT_EQ_INT(0, Units_WeaponIsMelee(LF_STAFF, 0));
    ASSERT_EQ_INT(0, Units_WeaponIsMelee(LF_BOWBLADE, 0));
    ASSERT_EQ_INT(0, Units_WeaponIsMelee(LF_ARCHER, 0));
    /* The bone strikes at once and throws nothing. */
    int g = lf_spawn(LF_BONE, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 30, LF_ROW);
    ASSERT(g >= 0 && t >= 0);
    int dealt = lf_blow(g, t);
    int count = 0, flying = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    for (int i = 0; i < count; i++) if (ps[i].alive) flying++;
    lf_end();
    ASSERT_EQ_INT(40, dealt);
    ASSERT_EQ_INT(0, flying);
}

/* The file's standingunitorder is the stance a unit is born with, and a
 * unit whose file says nothing starts offensive (legacy:162926-162947). */
TEST(a_unit_is_born_with_its_standing_order) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int h = Units_Spawn(LF_HOLDER, 1, 0, LF_SX, LF_ROW);
    int r = Units_Spawn(LF_ROVER, 1, 0, LF_SX, LF_ROW + 64);
    int n = Units_Spawn(LF_ARCHER, 1, 0, LF_SX, LF_ROW + 128);
    ASSERT(h >= 0 && r >= 0 && n >= 0);
    int hs = lf_unit(h)->aggro_mode, rs = lf_unit(r)->aggro_mode;
    int ns = lf_unit(n)->aggro_mode;
    lf_end();
    ASSERT_EQ_INT(UNIT_AGGRO_DEFENSIVE, hs);
    ASSERT_EQ_INT(UNIT_AGGRO_OFFENSIVE, rs);
    ASSERT_EQ_INT(UNIT_AGGRO_OFFENSIVE, ns);
}

#ifdef _WIN32
#include <direct.h>
#define lf_mkdir(p) _mkdir(p)
#define lf_rmdir(p) _rmdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define lf_mkdir(p) mkdir(p, 0755)
#define lf_rmdir(p) rmdir(p)
#endif

#define LF_FBI_DIR "lf_fbi_tmp"

static const char LF_FBI_HOLD[] =
    "[UNITINFO]\n{\n\tUnitName=FBIHOLD;\n\tstandingunitorder=1;\n}\n";
static const char LF_FBI_ROVE[] =
    "[UNITINFO]\n{\n\tUnitName=FBIROVE;\n\tstandingunitorder=2;\n"
    "\tdefaultmissiontype=Standby_wander;\n}\n";
static const char LF_FBI_NONE[] =
    "[UNITINFO]\n{\n\tUnitName=FBINONE;\n}\n";
static const char LF_FBI_STEADY[] =
    "[UNITINFO]\n{\n\tUnitName=FBISTEADY;\n\tstandingmoveorder=1;\n}\n";

TEST(the_unit_file_gives_the_standing_order) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = {
        { "units/fbihold.fbi", LF_FBI_HOLD, 100, 0 },
        { "units/fbirove.fbi", LF_FBI_ROVE, 100, 0 },
        { "units/fbinone.fbi", LF_FBI_NONE, 100, 0 },
        { "units/fbisteady.fbi", LF_FBI_STEADY, 100, 0 },
    };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 4));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    const UnitDef *hold = Units_GetDef(Units_FindDefByName("FBIHOLD"));
    const UnitDef *rove = Units_GetDef(Units_FindDefByName("FBIROVE"));
    const UnitDef *none = Units_GetDef(Units_FindDefByName("FBINONE"));
    int hold_has = hold ? hold->has_standing_order : -1;
    int hold_order = hold ? hold->standing_order : -1;
    int rove_order = rove ? rove->standing_order : -1;
    int none_has = none ? none->has_standing_order : -1;
    const UnitDef *steady = Units_GetDef(Units_FindDefByName("FBISTEADY"));
    /* Without a standing order the movement is standingmoveorder,
     * roam when the file does not say (legacy:162930-162934). */
    int hold_roams = hold ? hold->roams : -1;
    int none_roams = none ? none->roams : -1;
    int steady_roams = steady ? steady->roams : -1;
    /* Standby_wander walks about when idle, in any case. */
    int rove_wanders = rove ? rove->idle_wander : -1;
    int none_wanders = none ? none->idle_wander : -1;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(4, loaded);
    ASSERT_EQ_INT(1, hold_has);
    ASSERT_EQ_INT(UNIT_AGGRO_DEFENSIVE, hold_order);
    ASSERT_EQ_INT(UNIT_AGGRO_OFFENSIVE, rove_order);
    ASSERT_EQ_INT(0, none_has);
    ASSERT_EQ_INT(0, hold_roams);
    ASSERT_EQ_INT(1, none_roams);
    ASSERT_EQ_INT(0, steady_roams);
    ASSERT_EQ_INT(1, rove_wanders);
    ASSERT_EQ_INT(0, none_wanders);
}

/* canattack on a unit with no weapon, a weapon with no canattack, and
 * unitstandorders = 0. */
static const char LF_FBI_TAMER[] =
    "[UNITINFO]\n{\n\tUnitName=FBITAMER;\n\tcanattack=1;\n"
    "\tunitstandorders=0;\n}\n";
static const char LF_FBI_WHIP[] =
    "[UNITINFO]\n{\n\tUnitName=FBIWHIP;\n}\n"
    "[WEAPON1]\n{\n\tname=Whip;\n\ttype=Melee;\n\trange=100;\n"
    "\t[DAMAGE]\n\t{\n\t\tdefault=180;\n\t}\n}\n";

TEST(a_weapon_gives_the_attack_order_and_unitstandorders_the_stances) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = {
        { "units/fbitamer.fbi", LF_FBI_TAMER, 100, 0 },
        { "units/fbiwhip.fbi", LF_FBI_WHIP, 100, 0 },
    };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 2));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    const UnitDef *tamer = Units_GetDef(Units_FindDefByName("FBITAMER"));
    const UnitDef *whip = Units_GetDef(Units_FindDefByName("FBIWHIP"));
    int tamer_attack = Units_DefTakesAttack(tamer);
    int tamer_stances = Units_DefHasStances(tamer);
    int whip_attack = Units_DefTakesAttack(whip);
    int whip_stances = Units_DefHasStances(whip);
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(2, loaded);
    ASSERT_EQ_INT(0, tamer_attack);
    ASSERT_EQ_INT(0, tamer_stances);
    ASSERT_EQ_INT(1, whip_attack);
    ASSERT_EQ_INT(1, whip_stances);
}

/* A walker that names its statues and carries a freeze beam, a
 * structure, a monarch, and a walker that cannot be frozen. */
static const char LF_FBI_ICY[] =
    "[UNITINFO]\n{\n\tUnitName=FBIICY;\n\tbmcode=1;\n\tfrozen=ICYFROZEN;\n"
    "\tstone=ICYSTONE;\n\tturninplacerate=750;\n}\n"
    "[WEAPON1]\n{\n\tname=Freeze;\n\ttype=line of sight;\n"
    "\tsubtype=turntofrozen;\n\taimtolerance=1024;\n\tdontleadtargets=1;\n}\n";
static const char LF_FBI_FORT[] =
    "[UNITINFO]\n{\n\tUnitName=FBIFORT;\n\tbmcode=0;\n\tfrozen=FORTICE;\n}\n";
static const char LF_FBI_LORD[] =
    "[UNITINFO]\n{\n\tUnitName=FBILORD;\n\tbmcode=1;\n\tcommander=1;\n}\n";
static const char LF_FBI_WARM[] =
    "[UNITINFO]\n{\n\tUnitName=FBIWARM;\n\tbmcode=1;\n\tcantbefrozen=1;\n"
    "\tfrozen=WARMICE;\n}\n";

TEST(the_unit_file_names_its_statues_and_who_can_be_turned) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = {
        { "units/fbiicy.fbi", LF_FBI_ICY, 100, 0 },
        { "units/fbifort.fbi", LF_FBI_FORT, 100, 0 },
        { "units/fbilord.fbi", LF_FBI_LORD, 100, 0 },
        { "units/fbiwarm.fbi", LF_FBI_WARM, 100, 0 },
    };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 4));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    UnitDef icy, fort, lord, warm;
    memset(&icy, 0, sizeof icy);
    memset(&fort, 0, sizeof fort);
    memset(&lord, 0, sizeof lord);
    memset(&warm, 0, sizeof warm);
    const UnitDef *d;
    if ((d = Units_GetDef(Units_FindDefByName("FBIICY"))) != NULL) icy = *d;
    if ((d = Units_GetDef(Units_FindDefByName("FBIFORT"))) != NULL) fort = *d;
    if ((d = Units_GetDef(Units_FindDefByName("FBILORD"))) != NULL) lord = *d;
    if ((d = Units_GetDef(Units_FindDefByName("FBIWARM"))) != NULL) warm = *d;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(4, loaded);
    ASSERT_EQ_STR("ICYFROZEN", icy.frozen);
    ASSERT_EQ_STR("ICYSTONE", icy.stone);
    ASSERT_EQ_INT(0, icy.cant_be_frozen);
    ASSERT_EQ_INT(0, icy.cant_be_stoned);
    ASSERT_EQ_INT(UNIT_SPELL_FROZEN, icy.weapons[0].mind_control);
    ASSERT(icy.turn_in_place_rate == 750.0f);
    ASSERT_EQ_INT(1024, icy.weapons[0].aim_tolerance);
    ASSERT_EQ_INT(1, icy.weapons[0].dont_lead);
    ASSERT_EQ_INT(1, fort.cant_be_frozen);
    ASSERT_EQ_INT(1, fort.cant_be_stoned);
    ASSERT_EQ_INT(1, lord.cant_be_frozen);
    ASSERT_EQ_INT(1, lord.cant_be_stoned);
    ASSERT_EQ_INT(1, warm.cant_be_frozen);
    ASSERT_EQ_STR("", warm.frozen);
}

/* A freeze beam never wounds. Its roll turns a walker into the ice
 * statue its file names, the kill counted, and it passes over what
 * cannot be frozen (legacy:247963-247996, legacy:21149-21156). */
TEST(a_freeze_beam_turns_a_walker_to_ice_and_passes_over_the_rest) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int a = lf_spawn(LF_FREEZER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_ICEMAN, 2, LF_SX + 200, LF_ROW);
    int post = lf_spawn(LF_POST, 2, LF_SX, LF_ROW + 300);
    ASSERT(a >= 0 && t >= 0 && post >= 0);
    int takes_post = Units_CanAttackTarget(a, post);
    ASSERT(Units_OrderAttack(a, t));
    int hurt = 0;
    for (int i = 0; i < 900 && lf_unit(t)->alive == UNIT_ALIVE_ACTIVE; i++) {
        Units_TickEngines();
        if (lf_unit(t)->health < 1000) hurt = 1;
    }
    int statue = -1;
    for (int k = 0; k < w->feature_count; k++)
        if (w->features[k].global_idx == FD_ICE) statue = k;
    int alive = lf_unit(t)->alive;
    lf_end();
    ASSERT_EQ_INT(0, takes_post);
    ASSERT_EQ_INT(0, hurt);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, alive);
    ASSERT(statue >= 0);
}

/* How far north of a target walking north at 1 px a tick a shot of
 * `def` aims, its weapon with `dont_lead` as given. */
static int32_t lf_lead_north_of(int def, int dont_lead) {
    if (!lf_world(0, 0)) return -1000;
    ((UnitWeapon *)&Units_GetDef(def)->weapons[0])->dont_lead = (uint8_t)dont_lead;
    int a = lf_spawn(def, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_ICEMAN, 2, LF_SX + 200, LF_ROW);
    int32_t north = -1000;
    if (a >= 0 && t >= 0) {
        Unit *v = (Unit *)lf_unit(t);
        v->heading = 0.0f;
        v->cur_speed_ppt = 1.0f;
        int count = 0;
        if (Units_DebugFireAt(a, 0, t)) {
            const Projectile *ps = Units_GetProjectiles(&count);
            for (int i = 0; i < count; i++)
                if (ps[i].alive && ps[i].shooter == a) north = v->world_y - ps[i].dest_y;
        }
    }
    ((UnitWeapon *)&Units_GetDef(def)->weapons[0])->dont_lead = 0;
    lf_end();
    return north;
}

/* Every shot with a flight leads a moving target as the original does,
 * by four fifths of the flight, unless its weapon sets dontleadtargets.
 * The engine's lightning strikes the tick it fires, so it takes none. */
TEST(a_shot_leads_a_walking_target_unless_its_weapon_says_not) {
    static const struct { int def; const char *what; int32_t ahead; } k[] = {
        { LF_ARCHER, "arrow", 21 },    { LF_FREEZER, "freeze", 12 },
        { LF_GUIDED, "guided", 28 },   { LF_FLAME, "flame", 32 },
        { LF_SPELL, "remote", 24 },    { LF_TWISTER, "wander", 214 },
        { LF_LIGHTNING, "lightning", 0 },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        int32_t led = lf_lead_north_of(k[i].def, 0), held = lf_lead_north_of(k[i].def, 1);
        printf("(%s %d/%d) ", k[i].what, (int)led, (int)held);
        ASSERT_EQ_INT(k[i].ahead, led);
        ASSERT_EQ_INT(0, held);
    }
}

/* The heading error of unit a off the bearing to unit t, 65536 a turn. */
static int lf_facing_error(int a, int t) {
    const Unit *u = lf_unit(a), *v = lf_unit(t);
    float b = atan2f((float)(v->world_x - u->world_x), -(float)(v->world_y - u->world_y));
    int e = ((int)(u->heading * 65536.0f / 6.2831853f) -
             (int)(b * 65536.0f / 6.2831853f)) & 0xffff;
    return e > 0x8000 ? 0x10000 - e : e;
}

/* A breather with its back to its target turns in place at its
 * turninplacerate, 750 a frame, and breathes only once within its
 * AimTolerance of 1024 (legacy:249301-249306, legacy:249365-249377). */
TEST(a_breather_turns_onto_its_target_before_it_breathes) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_BREATHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX, LF_ROW + 150);
    ASSERT(a >= 0 && t >= 0);
    ((Unit *)lf_unit(a))->heading = 0.0f;
    ASSERT(Units_OrderAttack(a, t));
    /* The facing is read as the breath leaves, the harm as it lands. */
    int fired = -1, hit = -1, err_at_fire = -1, err_at_20 = -1;
    for (int i = 0; i < 300 && hit < 0; i++) {
        Units_TickEngines();
        if (i == 20) err_at_20 = lf_facing_error(a, t);
        if (fired < 0 && lf_beam() >= 0) {
            fired = i;
            err_at_fire = lf_facing_error(a, t);
        }
        if (lf_unit(t)->health < 1000) hit = i;
    }
    lf_end();
    printf("(breathed at tick %d, %d off it then, %d off at tick 20, hit at %d) ",
           fired, err_at_fire, err_at_20, hit);
    ASSERT(err_at_20 > 0x4000);
    ASSERT(fired >= 80);
    ASSERT(err_at_fire >= 0 && err_at_fire <= 1024);
    ASSERT(hit > fired);
}

/* A unit with no turninplacerate keeps its heading and lets its
 * pieces aim, so it shoots what stands behind it without turning
 * round (legacy:249301-249306). */
TEST(a_unit_that_cannot_turn_in_place_shoots_without_turning) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = lf_spawn(LF_TURRET, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX, LF_ROW + 200);
    ASSERT(a >= 0 && t >= 0);
    ((Unit *)lf_unit(a))->heading = 0.0f;
    ASSERT(Units_OrderAttack(a, t));
    float most = 0.0f;
    int hurt = 0;
    for (int i = 0; i < 200; i++) {
        Units_TickEngines();
        float h = lf_unit(a)->heading;
        if (fabsf(h) > most) most = fabsf(h);
        if (lf_unit(t)->health < 1000) hurt = 1;
    }
    lf_end();
    ASSERT(hurt);
    ASSERT(most < 0.001f);
}

/* A paralyzer holds what it hits for its damage in frames and never
 * wounds it. Held, a unit neither moves nor fires, and it takes up its
 * order again once free (legacy:233857-233878, legacy:9564-9599). */
TEST(a_paralyzer_holds_its_target_without_wounding_it) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_STUNNER, 1, LF_SX, LF_ROW);
    int v = lf_spawn(LF_QUICK, 2, LF_TX, LF_ROW);
    int d = lf_spawn(LF_TARGET, 1, LF_TX + 200, LF_ROW);
    ASSERT(s >= 0 && v >= 0 && d >= 0);
    int v_hp0 = lf_unit(v)->health;
    ASSERT(Units_OrderAttack(v, d));
    for (int i = 0; i < 60; i++) Units_TickEngines();
    int fired_before = lf_unit(d)->health < 1000;
    ASSERT(Units_DebugFireAt(s, 0, v));
    int held = 0, i = 0;
    for (; i < 120 && !held; i++) {
        Units_TickEngines();
        held = lf_unit(v)->paralyzed_ticks;
    }
    int32_t x_at_hold = lf_unit(v)->world_x;
    int v_hp = lf_unit(v)->health;
    /* A shot already in the air still lands. */
    int ticks = 0, hp_at_hold = 0;
    while (lf_unit(v)->paralyzed_ticks && ticks < 2000) {
        Units_TickEngines();
        if (++ticks == 60) hp_at_hold = lf_unit(d)->health;
    }
    int hp_after_hold = lf_unit(d)->health;
    int32_t x_after_hold = lf_unit(v)->world_x;
    for (int k = 0; k < 120; k++) Units_TickEngines();
    int hp_later = lf_unit(d)->health;
    lf_end();
    printf("(held %d ticks, then %d) ", held, ticks);
    ASSERT(fired_before);
    ASSERT_EQ_INT(v_hp0, v_hp);
    ASSERT(held >= 590 && held <= 600);
    ASSERT_EQ_INT(hp_at_hold, hp_after_hold);
    ASSERT_EQ_INT(x_at_hold, x_after_hold);
    ASSERT(hp_later < hp_after_hold);
}

/* Hits add to the hold, never past 1800 frames (legacy:233871-233873,
 * legacy:9575-9577), and a paralyzer looking for a target passes over a
 * unit already held (legacy:21156-21160). */
TEST(a_paralyzer_hold_adds_up_to_a_minute_and_is_passed_over) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_STUNNER, 1, LF_SX, LF_ROW);
    int v = lf_spawn(LF_TARGET, 2, LF_SX + 150, LF_ROW);
    int w = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
    ASSERT(s >= 0 && v >= 0 && w >= 0);
    for (int k = 0; k < 8; k++) ASSERT(Units_DebugFireAt(s, 0, v));
    int most = 0;
    for (int i = 0; i < 60; i++) {
        Units_TickEngines();
        if (lf_unit(v)->paralyzed_ticks > most) most = lf_unit(v)->paralyzed_ticks;
    }
    Units_DebugSetAggro(s, UNIT_AGGRO_OFFENSIVE);
    for (int i = 0; i < 10; i++) Units_TickEngines();
    int picked = lf_unit(s)->target;
    lf_end();
    printf("(held at most %d ticks, picked %d) ", most, picked);
    ASSERT_EQ_INT(3600, most);
    ASSERT_EQ_INT(w, picked);
}

/* A unit standing by lets go of the target it picked once a paralyzer
 * holds it (legacy:19262-19284), so a Lighthouse spends its next beam
 * on a free enemy, not the held one. */
static void lf_beacon_lets_go_of_its_own_pick(void) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_BEACON, 1, LF_SX, LF_ROW);
    int v = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW);
    /* The free one stands off the line to the held one, so no beam
     * meant for it lands on the held one in the way. */
    int w = lf_spawn(LF_TARGET, 2, LF_SX + 250, LF_ROW + 200);
    ASSERT(s >= 0 && v >= 0 && w >= 0);
    Units_DebugSetAggro(s, UNIT_AGGRO_OFFENSIVE);
    /* The beacon picks the nearer one and holds it. */
    int i = 0;
    for (; i < 600 && !lf_unit(v)->paralyzed_ticks; i++) Units_TickEngines();
    int first_hold = lf_unit(v)->paralyzed_ticks;
    /* Through that hold, count beams that land on it again, and see
     * whether the free one is taken. */
    int rehits = 0, w_held_at = -1, target_v_ticks = 0, k = 0;
    int last = lf_unit(v)->paralyzed_ticks;
    for (; k < 3000 && lf_unit(v)->paralyzed_ticks; k++) {
        Units_TickEngines();
        int now = lf_unit(v)->paralyzed_ticks;
        if (now > last) rehits++;
        last = now;
        if (lf_unit(s)->target == v) target_v_ticks++;
        if (w_held_at < 0 && lf_unit(w)->paralyzed_ticks) w_held_at = k;
    }
    lf_end();
    printf("(first hold %d at tick %d, held %d ticks, %d more beams on it, "
           "beacon on it %d ticks, free one held at %d) ",
           first_hold, i, k, rehits, target_v_ticks, w_held_at);
    ASSERT(first_hold >= 240 && first_hold <= 250);
    ASSERT_EQ_INT(0, rehits);
    ASSERT_EQ_INT(0, target_v_ticks);
    ASSERT(w_held_at >= 0);
}

/* A player's own attack order is kept on a held target, and every beam
 * adds to the hold, as in the original. */
static void lf_beacon_order_keeps_its_target(void) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_BEACON, 1, LF_SX, LF_ROW);
    int v = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW);
    int w = lf_spawn(LF_TARGET, 2, LF_SX + 250, LF_ROW + 200);
    ASSERT(s >= 0 && v >= 0 && w >= 0);
    Units_DebugSetAggro(s, UNIT_AGGRO_OFFENSIVE);
    ASSERT(Units_OrderAttack(s, v));
    int i = 0;
    for (; i < 600 && !lf_unit(v)->paralyzed_ticks; i++) Units_TickEngines();
    int rehits = 0, off_v = 0, w_held = 0;
    int last = lf_unit(v)->paralyzed_ticks;
    for (int k = 0; k < 1200; k++) {
        Units_TickEngines();
        int now = lf_unit(v)->paralyzed_ticks;
        if (now > last) rehits++;
        last = now;
        if (lf_unit(s)->target != v) off_v++;
        if (lf_unit(w)->paralyzed_ticks) w_held = 1;
    }
    lf_end();
    printf("(first hold at tick %d, %d more beams on it, off it %d ticks) ",
           i, rehits, off_v);
    ASSERT(i < 600);
    ASSERT(rehits >= 7);
    ASSERT_EQ_INT(0, off_v);
    ASSERT_EQ_INT(0, w_held);
}

extern double g_path_plan_calls;

/* A switcher with its stun in hand searches by that stun too: it passes
 * over a held unit out of its reach, takes a free one in reach, and lets
 * go of that once it is held, planning no walk on the way. */
static void lf_switcher_stun_in_hand(void) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int stun = lf_spawn(LF_STUNNER, 1, LF_SX, LF_ROW + 400);
    int v = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW + 400);
    int a = lf_spawn(LF_SWITCHSTUN, 1, LF_SX + 200, LF_ROW - 200);
    int w = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW - 200);
    ASSERT(stun >= 0 && v >= 0 && a >= 0 && w >= 0);
    for (int k = 0; k < 8; k++) ASSERT(Units_DebugFireAt(stun, 0, v));
    for (int k = 0; k < 30 && !lf_unit(v)->paralyzed_ticks; k++) Units_TickEngines();
    ASSERT(lf_unit(v)->paralyzed_ticks > 0);
    ASSERT(Units_OrderSetWeaponSlot(a, 1));
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    double plans0 = g_path_plan_calls;
    int on_held = 0, w_held_at = -1, rehits = 0;
    int last = 0;
    for (int k = 0; k < 900; k++) {
        Units_TickEngines();
        int t = lf_unit(a)->target;
        if (t >= 0 && lf_unit(t)->paralyzed_ticks) on_held++;
        int now = lf_unit(w)->paralyzed_ticks;
        if (now && w_held_at < 0) w_held_at = k;
        if (last && now > last) rehits++;
        last = now;
    }
    int plans = (int)(g_path_plan_calls - plans0);
    int held = lf_unit(v)->paralyzed_ticks;
    lf_end();
    printf("(on a held one %d ticks, the free one held at %d, %d more beams "
           "on it, %d path plans, the first still held %d) ",
           on_held, w_held_at, rehits, plans, held);
    ASSERT(held > 0);
    ASSERT(on_held <= 5);
    ASSERT(w_held_at >= 0);
    ASSERT_EQ_INT(0, rehits);
    ASSERT(plans <= 10);
}

/* A switcher with a bolt in hand takes a held unit, though its first
 * weapon is a stun that would pass over it. */
static void lf_switcher_bolt_in_hand(void) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int stun = lf_spawn(LF_STUNNER, 1, LF_SX + 300, LF_ROW - 400);
    int v = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW - 200);
    int a = lf_spawn(LF_STUNFIRST, 1, LF_SX + 200, LF_ROW - 200);
    ASSERT(stun >= 0 && v >= 0 && a >= 0);
    for (int k = 0; k < 8; k++) ASSERT(Units_DebugFireAt(stun, 0, v));
    for (int k = 0; k < 30 && !lf_unit(v)->paralyzed_ticks; k++) Units_TickEngines();
    ASSERT(lf_unit(v)->paralyzed_ticks > 0);
    ASSERT(Units_OrderSetWeaponSlot(a, 1));
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    int hp0 = lf_unit(v)->health, on_v = 0;
    for (int k = 0; k < 300; k++) {
        Units_TickEngines();
        if (lf_unit(a)->target == v) on_v++;
    }
    int lost = hp0 - lf_unit(v)->health;
    int held = lf_unit(v)->paralyzed_ticks;
    lf_end();
    printf("(on it %d ticks, %d health off it, still held %d) ", on_v, lost, held);
    ASSERT(held > 0);
    ASSERT(on_v > 250);
    ASSERT(lost > 0);
}

/* A unit that does not switch judges a held target by its first weapon,
 * as its search does, whatever slot it was set to. So it keeps one out
 * of reach it took and walks to it, planning its way once. */
static void lf_non_switcher_keeps_by_first_weapon(void) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int stun = lf_spawn(LF_STUNNER, 1, LF_SX, LF_ROW + 400);
    int v = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW + 400);
    int a = lf_spawn(LF_TRISTUN, 1, LF_SX + 200, LF_ROW - 200);
    ASSERT(stun >= 0 && v >= 0 && a >= 0);
    for (int k = 0; k < 8; k++) ASSERT(Units_DebugFireAt(stun, 0, v));
    for (int k = 0; k < 30 && !lf_unit(v)->paralyzed_ticks; k++) Units_TickEngines();
    ASSERT(lf_unit(v)->paralyzed_ticks > 0);
    ASSERT(Units_OrderSetWeaponSlot(a, 2));
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    double plans0 = g_path_plan_calls;
    int on_v = 0;
    for (int k = 0; k < 900; k++) {
        Units_TickEngines();
        if (lf_unit(a)->target == v) on_v++;
    }
    int plans = (int)(g_path_plan_calls - plans0);
    int held = lf_unit(v)->paralyzed_ticks;
    lf_end();
    printf("(on it %d ticks, %d path plans, still held %d) ", on_v, plans, held);
    ASSERT(held > 0);
    ASSERT(on_v > 800);
    ASSERT(plans <= 10);
}

/* A paralyzer lets go of a held target it took for itself and keeps
 * one the player ordered (legacy:19262-19284). */
TEST(a_paralyzer_lets_go_of_a_held_target_unless_ordered) {
    lf_beacon_lets_go_of_its_own_pick();
    if (!_tf_current_failed) lf_beacon_order_keeps_its_target();
}

/* A switcher judges a held unit by the weapon in hand, any other unit by
 * its first weapon. */
TEST(a_held_unit_is_judged_by_the_weapon_that_fires) {
    lf_switcher_stun_in_hand();
    if (!_tf_current_failed) lf_switcher_bolt_in_hand();
    if (!_tf_current_failed) lf_non_switcher_keeps_by_first_weapon();
}

/* An AimWeapon that takes a quarter second, says the weapon is aimed
 * on port 22 and returns 0, as the shipped scripts' does. */
static const uint32_t LF_AIM_SCRIPT[] = {
    0x10021001u, 250u, 0x10013000u,             /* sleep 250 */
    0x10021001u, 22u, 0x10021001u, 0u, 0x10082000u, /* port 22 = 0 */
    0x10021001u, 0u, 0x10065000u                /* return 0 */
};

/* The shot waits for port 22, not for what AimWeapon returns, and the
 * script aims again while the weapon reloads, so a quarter second aim
 * behind a half second reload costs nothing (legacy:223392-223395,
 * legacy:249255-249310, legacy:249457). */
TEST(a_weapon_fires_once_its_script_says_aimed_and_aims_while_it_reloads) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    static const char *const names[] = { "AimWeapon" };
    static const uint32_t offsets[] = { 0 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(LF_QUICK, LF_AIM_SCRIPT,
                                             (int)(sizeof LF_AIM_SCRIPT / 4),
                                             names, offsets, 1));
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_SX + 200, LF_ROW);
    ASSERT(a >= 0 && t >= 0);
    ASSERT(Units_OrderAttack(a, t));
    int shots = 0, first = -1, last = -1;
    for (int i = 0; i < 600; i++) {
        Units_TickEngines();
        if (lf_unit(a)->weapon_state[0].cooldown_ticks == 30) {
            shots++;
            if (first < 0) first = i;
            last = i;
        }
    }
    lf_end();
    printf("(%d shots, the first at %d, the last at %d) ", shots, first, last);
    ASSERT(first >= 12 && first <= 25);
    ASSERT(shots >= 19);
}

/* An AimWeapon held on a gate the script never opens, as a caster's
 * aim waits on its own can-aim flag. */
static const uint32_t LF_AIM_HELD_SCRIPT[] = {
    0x10021001u, 100u, 0x10013000u,             /* sleep 100 */
    0x10064000u, 0u                             /* and again */
};

/* A weapon whose aim the script never answers fires once it has aimed
 * for 120 ticks with its unit stopped in reach (D-042). */
TEST(a_weapon_its_script_never_says_aimed_fires_after_two_seconds_stopped_in_reach) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    static const char *const names[] = { "AimWeapon" };
    static const uint32_t offsets[] = { 0 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(LF_QUICK, LF_AIM_HELD_SCRIPT,
                                             (int)(sizeof LF_AIM_HELD_SCRIPT / 4),
                                             names, offsets, 1));
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_SX + 200, LF_ROW);
    ASSERT(a >= 0 && t >= 0);
    ASSERT(Units_OrderAttack(a, t));
    int shots = 0, first = -1;
    for (int i = 0; i < 600; i++) {
        Units_TickEngines();
        if (lf_unit(a)->weapon_state[0].cooldown_ticks == 30) {
            shots++;
            if (first < 0) first = i;
        }
    }
    lf_end();
    printf("(%d shots, the first at %d) ", shots, first);
    ASSERT(first >= 120 && first <= 130);
    ASSERT(shots >= 4);
}

/* An AimWeapon that turns a turret onto the target at 3640 a second,
 * as the shipped towers' do, waits for the turn, then says the weapon
 * is aimed on port 22. */
static const uint32_t LF_AIM_TURN_SCRIPT[] = {
    0x10021002u, 0u, 0x10021001u, 32768u, 0x10032000u, /* heading - 0x8000 */
    0x10023002u, 0u,                                   /* into local 0 */
    0x10021001u, 3640u, 0x10021002u, 0u,               /* speed, angle */
    0x10002000u, 0u, 1u,                               /* turn turret y */
    0x10011000u, 0u, 1u,                               /* wait for it */
    0x10021001u, 22u, 0x10021002u, 2u, 0x10082000u,    /* port 22 = slot */
    0x10021001u, 0u, 0x10065000u                       /* return 0 */
};

/* A turret still turning onto its target is aiming, not stuck: the shot
 * waits for the turn however long it takes, and the two second fallback
 * of D-042 never fires it half way round. A quarter turn at 3640 a
 * second takes 270 ticks. */
TEST(a_turret_fires_only_once_it_has_turned_onto_its_target) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    static const char *const names[] = { "AimWeapon" };
    static const uint32_t offsets[] = { 0 };
    static const char *const pieces[] = { "turret" };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(LF_QUICK, LF_AIM_TURN_SCRIPT,
                                             (int)(sizeof LF_AIM_TURN_SCRIPT / 4),
                                             names, offsets, 1));
    ASSERT_EQ_INT(0, Units_DebugSetDefScriptPieces(LF_QUICK, pieces, 1));
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_SX + 200, LF_ROW);
    ASSERT(a >= 0 && t >= 0);
    ASSERT_NOT_NULL(lf_unit(a)->cob);
    ASSERT_EQ_INT(1, lf_unit(a)->cob->piece_count);
    ASSERT(Units_OrderAttack(a, t));
    int first = -1;
    int32_t turned = 0;
    for (int i = 0; i < 600 && first < 0; i++) {
        Units_TickEngines();
        if (lf_unit(a)->weapon_state[0].cooldown_ticks > 0) {
            first = i;
            turned = lf_unit(a)->cob->pieces[0].rot[1];
        }
    }
    lf_end();
    /* The target stands a quarter turn round from the turret's rest. */
    int32_t got = (int16_t)(uint16_t)(turned & 0xffff);
    int32_t off = (got < 0 ? -got : got) - 16384;
    printf("(the first shot at %d, the turret %d off the target) ", first,
           off < 0 ? -off : off);
    ASSERT(first >= 265 && first <= 300);
    ASSERT((off < 0 ? -off : off) <= 182);
}

/* A turret on a target that walks round it fires only when it points
 * at where the target is. An aim the target has moved more than the
 * weapon's AimTolerance off is asked again, so no shot leaves at where
 * the target was when the aim began (legacy:249328-249338). */
TEST(a_turret_on_a_moving_target_fires_only_when_it_points_at_it) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    static const char *const names[] = { "AimWeapon" };
    static const uint32_t offsets[] = { 0 };
    static const char *const pieces[] = { "turret" };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(LF_QUICK, LF_AIM_TURN_SCRIPT,
                                             (int)(sizeof LF_AIM_TURN_SCRIPT / 4),
                                             names, offsets, 1));
    ASSERT_EQ_INT(0, Units_DebugSetDefScriptPieces(LF_QUICK, pieces, 1));
    ((UnitDef *)Units_GetDef(LF_QUICK))->weapons[0].aim_tolerance = 512;
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_SX + 200, LF_ROW);
    ASSERT(a >= 0 && t >= 0);
    ASSERT(Units_OrderAttack(a, t));
    /* Turned onto it, then it walks a quarter of the way round. */
    for (int i = 0; i < 300; i++) Units_TickEngines();
    ASSERT(Units_OrderMove(t, LF_SX, LF_ROW - 200));
    int shots = 0, worst = 0;
    for (int i = 0; i < 900; i++) {
        int before = lf_unit(a)->weapon_state[0].cooldown_ticks;
        Units_TickEngines();
        const Unit *s = lf_unit(a), *v = lf_unit(t);
        if (s->weapon_state[0].cooldown_ticks <= before) continue;
        shots++;
        /* The turret points at heading minus bearing, as the script
         * turns it. */
        float dx = (float)(v->world_x - s->world_x), dy = (float)(v->world_y - s->world_y);
        int32_t bearing = (int32_t)(atan2f(dx, -dy) * 65536.0f / 6.2831853f);
        int32_t hdg = (int32_t)(s->heading * 65536.0f / 6.2831853f);
        int32_t err = (int16_t)(uint16_t)((s->cob->pieces[0].rot[1] - (hdg - bearing)) & 0xffff);
        if (err < 0) err = -err;
        if (err > worst) worst = err;
    }
    lf_end();
    printf("(%d shots, the worst %d off the target) ", shots, worst);
    ASSERT(shots >= 2);
    ASSERT(worst <= 640);
}

/* Firing at the ground, then sent at another point a quarter turn round
 * while it reloads: the next shot waits for the turret to turn there.
 * Every ground point is one aim key, so the aim it held for the first
 * point would have let the shot leave with the turret still on it. */
TEST(a_turret_sent_at_another_ground_point_turns_before_it_fires) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    static const char *const names[] = { "AimWeapon" };
    static const uint32_t offsets[] = { 0 };
    static const char *const pieces[] = { "turret" };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(LF_QUICK, LF_AIM_TURN_SCRIPT,
                                             (int)(sizeof LF_AIM_TURN_SCRIPT / 4),
                                             names, offsets, 1));
    ASSERT_EQ_INT(0, Units_DebugSetDefScriptPieces(LF_QUICK, pieces, 1));
    ((UnitDef *)Units_GetDef(LF_QUICK))->weapons[0].aim_tolerance = 512;
    int a = lf_spawn(LF_QUICK, 1, LF_SX, LF_ROW);
    ASSERT(a >= 0);
    ASSERT(Units_OrderAttackGround(a, LF_SX + 200, LF_ROW));
    int first = -1;
    for (int i = 0; i < 400 && first < 0; i++) {
        int before = lf_unit(a)->weapon_state[0].cooldown_ticks;
        Units_TickEngines();
        if (lf_unit(a)->weapon_state[0].cooldown_ticks > before) first = i;
    }
    ASSERT(first > 0);
    lf_ticks(5);
    ASSERT(Units_OrderAttackGround(a, LF_SX, LF_ROW - 200));
    int second = -1;
    int32_t at = 0;
    for (int i = 0; i < 600 && second < 0; i++) {
        int before = lf_unit(a)->weapon_state[0].cooldown_ticks;
        Units_TickEngines();
        if (lf_unit(a)->weapon_state[0].cooldown_ticks > before) {
            second = i;
            /* The turret points at heading minus bearing, as the script
             * turns it, and the second point bears due north. */
            int32_t hdg = (int32_t)(lf_unit(a)->heading * 65536.0f / 6.2831853f);
            at = lf_unit(a)->cob->pieces[0].rot[1] - hdg;
        }
    }
    lf_end();
    int32_t off = (int16_t)(uint16_t)(at & 0xffff);
    if (off < 0) off = -off;
    printf("(the first shot at %d, the second %d ticks after the new point, "
           "the turret %d off it) ", first, second, off);
    ASSERT(second >= 265);
    ASSERT(off <= 182);
}

/* An AimWeapon that answers at once, and a FireWeapon that lets the
 * shot go on port 23 half a second in, as an archer's draw does. */
static const uint32_t LF_DRAW_SCRIPT[] = {
    0x10021001u, 22u, 0x10021001u, 0u, 0x10082000u, /* port 22 = 0 */
    0x10021001u, 0u, 0x10065000u,                   /* return 0 */
    0x10021001u, 500u, 0x10013000u,                 /* sleep 500 */
    0x10021001u, 23u, 0x10021001u, 0u, 0x10082000u, /* port 23 = 0 */
    0x10021001u, 0u, 0x10065000u                    /* return 0 */
};

/* Ticks from the draw, FireWeapon and the reload, to the shot. With
 * `away`, the ground order moves out of reach during the draw, and -1
 * means no shot left. */
static int lf_draw_to_shot_ex(int ground, int away) {
    if (!lf_world(0, 0)) return -100;
    static const char *const names[] = { "AimWeapon", "FireWeapon" };
    static const uint32_t offsets[] = { 0, 8 };
    if (Units_DebugSetDefScript(LF_ARCHER, LF_DRAW_SCRIPT,
                                (int)(sizeof LF_DRAW_SCRIPT / 4),
                                names, offsets, 2) != 0) return -100;
    int a = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_SX + 200, LF_ROW);
    if (a < 0 || t < 0) return -100;
    lf_ticks(4);
    if (!(ground ? Units_OrderAttackGround(a, LF_SX + 200, LF_ROW)
                 : Units_OrderAttack(a, t))) return -100;
    int drawn = -1, shot = -1;
    int moved = 0;
    for (int i = 0; i < 300 && shot < 0; i++) {
        Units_TickEngines();
        if (drawn < 0 && lf_unit(a)->weapon_state[0].cooldown_ticks > 0) drawn = i;
        if (away && drawn >= 0 && !moved && i > drawn + 5) {
            moved = Units_OrderAttackGround(a, LF_SX + 6000, LF_ROW);
            if (!moved) return -100;
        }
        int n = 0;
        const Projectile *p = Units_GetProjectiles(&n);
        for (int k = 0; k < n; k++)
            if (p[k].alive && p[k].shooter == a) shot = i;
    }
    lf_end();
    return drawn < 0 || shot < 0 ? -1 : shot - drawn;
}

static int lf_draw_to_shot(int ground) { return lf_draw_to_shot_ex(ground, 0); }

/* A shot at the ground leaves at the script's release, as one at a
 * unit does (legacy:245894-245906). */
TEST(a_shot_at_the_ground_leaves_at_the_scripts_release) {
    int at_unit = lf_draw_to_shot(0);
    int at_ground = lf_draw_to_shot(1);
    printf("(at a unit %d ticks, at the ground %d) ", at_unit, at_ground);
    ASSERT(at_unit >= 29 && at_unit <= 32);
    ASSERT_EQ_INT(at_unit, at_ground);
    /* A point moved out of reach during the draw takes no shot. */
    ASSERT_EQ_INT(-1, lf_draw_to_shot_ex(1, 1));
}

/* Ticks until the next of the original's every 30 frames. */
static void lf_to_joy_frame(void) {
    while ((Units_SimTick() + 1u) % 60u != 0u) Units_TickEngines();
}

/* An acolyte heals its AdjustJoy radius once a second, as build work
 * split over all it reaches and paid at each one's buildcost
 * (legacy:235862-235882, legacy:237192-237228, legacy:39540-39580). */
TEST(an_acolyte_heals_its_side_at_the_originals_rate) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    Economy_AdjustCaps(&w->economy, 1, 100000, 0.0f);
    int priest = lf_spawn(LF_PRIEST, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_PATIENT, 1, LF_SX + 100, LF_ROW);
    int far = lf_spawn(LF_PATIENT, 1, LF_SX + 300, LF_ROW);
    int foe = lf_spawn(LF_PATIENT, 2, LF_SX, LF_ROW + 100);
    ASSERT(priest >= 0 && near >= 0 && far >= 0 && foe >= 0);
    Units_SetHealthPercent(near, 10);
    Units_SetHealthPercent(far, 10);
    Units_SetHealthPercent(foe, 10);
    lf_to_joy_frame();
    int32_t mana = Economy_GetMana(&w->economy, 1);
    Units_TickEngines();
    /* 100 px of a 200 px radius reaches 0.6 + 0.4 x 0.5 = 0.8: 200 build
     * work, a fifth of a 1000 deep unit, 200 of its 1000 hp for 20 mana. */
    int healed = lf_unit(near)->health - 100;
    int spent = mana - Economy_GetMana(&w->economy, 1);
    printf("(one in reach: +%d hp for %d mana) ", healed, spent);
    ASSERT_EQ_INT(200, healed);
    ASSERT(spent >= 19 && spent <= 21);
    ASSERT_EQ_INT(100, lf_unit(far)->health);
    ASSERT_EQ_INT(100, lf_unit(foe)->health);
    /* A second in reach, at the edge, takes half of 250 at full reach
     * and the first half its 200: a healer's work is split. */
    Units_SetHealthPercent(near, 10);
    Unit *fu = (Unit *)lf_unit(far);
    fu->world_x = LF_SX - 200;
    lf_to_joy_frame();
    Units_TickEngines();
    int a = lf_unit(near)->health - 100, b = lf_unit(far)->health - 100;
    printf("(two in reach: +%d and +%d) ", a, b);
    ASSERT_EQ_INT(100, a);
    ASSERT_EQ_INT(125, b);
    /* Nothing between the beats. */
    int before = lf_unit(near)->health;
    for (int i = 0; i < 59; i++) Units_TickEngines();
    ASSERT_EQ_INT(before, lf_unit(near)->health);
    /* A tenth of a 400000 deep unit is a heal past 32767 hit points,
     * which must not overflow into a wound. */
    Unit *nu = (Unit *)lf_unit(near);
    nu->max_health = 400000;
    nu->health = 100;
    lf_to_joy_frame();
    Units_TickEngines();
    printf("(a deep unit: %d hp) ", lf_unit(near)->health);
    ASSERT(lf_unit(near)->health >= 40000);
    lf_end();
}

/* Any onoffable unit takes the activate and deactivate order, not a gate
 * alone (legacy:150430-150436, legacy:151449-151470). Its aura is no
 * part of it: the Sacred Fire heals on or off (legacy:235838-235882). */
TEST(a_sacred_fire_takes_the_onoff_order_and_heals_either_way) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    Economy_AdjustCaps(&w->economy, 1, 100000, 0.0f);
    int fire = lf_spawn(LF_FIRE, 1, LF_SX, LF_ROW);
    int near = lf_spawn(LF_PATIENT, 1, LF_SX + 60, LF_ROW);
    ASSERT(fire >= 0 && near >= 0);
    ASSERT_EQ_INT(0, Units_GateState(fire));
    Units_SetGateOpen(fire, 1);
    ASSERT_EQ_INT(1, Units_GateState(fire));
    Units_SetGateOpen(fire, 0);
    ASSERT_EQ_INT(0, Units_GateState(fire));
    Units_SetHealthPercent(near, 10);
    lf_to_joy_frame();
    Units_TickEngines();
    printf("(off, beside it: +%d hp) ", lf_unit(near)->health - 100);
    ASSERT_EQ_INT(45, lf_unit(near)->health - 100);
    lf_end();
}

/* A shaman's armour and attack scale what is in its radius by
 * (adjustment - 1) times its reach plus 1, each tick (legacy:235838-235860,
 * legacy:237112-237188), and leave everything else as it was. */
TEST(a_shamans_auras_scale_armour_and_attack) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int shaman = lf_spawn(LF_SHAMAN, 1, LF_SX, LF_ROW);
    int ally = lf_spawn(LF_BOLT, 1, LF_SX + 100, LF_ROW);
    int lone = lf_spawn(LF_BOLT, 1, LF_SX + 600, LF_ROW + 600);
    int foe = lf_spawn(LF_STURDY, 2, LF_SX + 100, LF_ROW + 20);
    ASSERT(shaman >= 0 && ally >= 0 && lone >= 0 && foe >= 0);
    Units_TickEngines();
    /* 0.1 + 0.9 x 0.5 = 0.55 reach, so 1 + 0.2 x 0.55 = 1.11. */
    float atk = lf_unit(ally)->aura_attack, arm = lf_unit(ally)->aura_armor;
    printf("(ally attack x%.3f armour x%.3f, foe x%.3f) ", atk, arm, lf_unit(foe)->aura_armor);
    ASSERT(atk > 1.109f && atk < 1.111f);
    ASSERT(arm > 1.109f && arm < 1.111f);
    ASSERT(lf_unit(lone)->aura_attack == 1.0f);
    ASSERT(lf_unit(foe)->aura_armor == 1.0f);
    ASSERT(lf_unit(shaman)->aura_armor == 1.0f);
    /* The ally's bolt of 40 hits for 44, the lone one's for 40, and an
     * enemy bolt on the ally for 36. */
    int32_t hp = lf_unit(foe)->health;
    ASSERT(lf_fire(ally, foe, 120).fired);
    int32_t by_ally = hp - lf_unit(foe)->health;
    hp = lf_unit(foe)->health;
    ASSERT(lf_fire(lone, foe, 120).fired);
    int32_t by_lone = hp - lf_unit(foe)->health;
    int shooter = lf_spawn(LF_BOLT, 2, LF_SX + 300, LF_ROW);
    ASSERT(shooter >= 0);
    hp = lf_unit(ally)->health;
    ASSERT(lf_fire(shooter, ally, 120).fired);
    int32_t on_ally = hp - lf_unit(ally)->health;
    printf("(hits: %d from the ally, %d from the lone one, %d on the ally) ",
           by_ally, by_lone, on_ally);
    ASSERT_EQ_INT(44, by_ally);
    ASSERT_EQ_INT(40, by_lone);
    ASSERT_EQ_INT(36, on_ally);
    lf_end();
}

/* A unit holding position shoots what comes into reach and lets it go
 * when it walks off. One that maneuvers goes after it. */
static int32_t lf_after_walk_off(int def, int *out_target) {
    if (!lf_world(0, 0)) return -1;
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 150, LF_ROW);
    if (a < 0 || t < 0) return -1;
    for (int i = 0; i < 10; i++) Units_TickEngines();
    if (lf_unit(a)->target != t) return -2;
    Units_CommandMoveUnit(t, LF_SX + 900, LF_ROW);
    for (int i = 0; i < 900; i++) Units_TickEngines();
    int32_t x = lf_unit(a)->world_x;
    *out_target = lf_unit(a)->target;
    lf_end();
    return x;
}

/* Hit from 400 px, past its reach of 200 and inside its leash. */
static int lf_answer_from_afar(int def, int32_t *out_x, int *out_can) {
    if (!lf_world(0, 0)) return -2;
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int s = lf_spawn(LF_BOLT, 2, LF_SX + 400, LF_ROW);
    if (a < 0 || s < 0) return -2;
    *out_can = Units_CanAnswer(a, s);
    LfShot r = lf_fire(s, a, 300);
    for (int i = 0; i < 120; i++) Units_TickEngines();
    int held = r.fired ? lf_unit(a)->target : -3;
    *out_x = lf_unit(a)->world_x;
    lf_end();
    return held;
}

TEST(a_unit_holding_position_does_not_chase) {
    int held = 0, chased = 0;
    int32_t hx = lf_after_walk_off(LF_HOLDER, &held);
    int32_t rx = lf_after_walk_off(LF_ROVER, &chased);
    printf("(held at %d target %d, rover at %d target %d) ", hx, held, rx, chased);
    ASSERT_EQ_INT(LF_SX, hx);
    ASSERT_EQ_INT(-1, held);
    ASSERT(rx > LF_SX + 300);
    /* It answers no shooter out of its reach, where a maneuvering unit
     * answers one inside its leash. */
    int32_t ax = 0, bx = 0;
    int can_held = -1, can_rover = -1;
    int answered_held = lf_answer_from_afar(LF_HOLDER, &ax, &can_held);
    int answered_rover = lf_answer_from_afar(LF_ROVER, &bx, &can_rover);
    printf("(holder takes %d at %d, rover takes %d at %d) ",
           answered_held, ax, answered_rover, bx);
    ASSERT_EQ_INT(0, can_held);
    ASSERT_EQ_INT(-1, answered_held);
    ASSERT_EQ_INT(LF_SX, ax);
    ASSERT_EQ_INT(1, can_rover);
    ASSERT(answered_rover >= 0);
}

/* A fight a unit took on for itself may run the target search again at
 * the end of each wait of the attack handler (legacy:11485-11520). Three
 * dummies 200 px from a `def`, with `stance` and, if `ordered`, an
 * attack order on the middle one, for `ticks`. Counts the switches and
 * the ends of waits, and fails with -2 when a switch lands off the end
 * of a wait or a wait is not 4 to 12 of the original's frames. */
static int lf_picker_run(int def, int stance, int ordered, int ticks,
                         int *out_first, uint32_t *out_trace, int *out_checks) {
    if (!lf_world(0, 0)) return -1;
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int t[3];
    for (int k = 0; k < 3; k++) {
        t[k] = lf_spawn(LF_TARGET, 2, LF_SX + 200, LF_ROW - 64 + k * 64);
        if (t[k] < 0) return -1;
    }
    if (a < 0) return -1;
    Units_DebugSetAggro(a, stance);
    if (ordered && !Units_OrderAttack(a, t[1])) return -1;
    for (int i = 0; i < 4; i++) Units_TickEngines();
    int held = lf_unit(a)->target;
    *out_first = held;
    int switches = 0, checks = 0, bad = 0;
    uint32_t trace = 0;
    int wait = lf_unit(a)->research_wait;
    for (int i = 0; i < ticks; i++) {
        Units_TickEngines();
        int now = lf_unit(a)->target;
        int next = lf_unit(a)->research_wait;
        if (wait == 1) {
            checks++;
            if (next < 6 || next > 24 || (next & 1)) bad = 1;
        } else if (next != 0 && wait != 0 && next != wait - 1) {
            bad = 1;
        }
        if (now != held) {
            if (wait != 1) bad = 1;
            switches++;
            trace = trace * 31u + (uint32_t)(i * 8 + now);
            held = now;
        }
        wait = next;
    }
    *out_trace = trace;
    *out_checks = checks;
    lf_end();
    return bad ? -2 : switches;
}

/* A blade on its way to its target: a draw of 2 before the search and
 * one of 10 after it (legacy:11517, legacy:11519), so about 1 check in
 * 20 takes what the search finds, and a random picker among three finds
 * another two times in three, so about 1 in 30 switches. */
TEST(a_fight_of_its_own_looks_again_once_a_wait) {
    int first = -1, first2 = -1, checks = 0, checks2 = 0;
    uint32_t trace = 0, trace2 = 0;
    int switches = lf_picker_run(LF_SLOWBLADE, UNIT_AGGRO_OFFENSIVE, 0, 36000,
                                 &first, &trace, &checks);
    int again = lf_picker_run(LF_SLOWBLADE, UNIT_AGGRO_OFFENSIVE, 0, 36000,
                              &first2, &trace2, &checks2);
    printf("(%d switches in %d checks, first %d) ", switches, checks, first);
    ASSERT(first >= 0);
    /* 36000 ticks of waits of 8 to 24 ticks. */
    ASSERT(checks >= 36000 / 24 && checks <= 36000 / 8 + 1);
    ASSERT(switches > 0);
    ASSERT(switches * 60 >= checks && switches * 15 <= checks);
    ASSERT_EQ_INT(switches, again);
    ASSERT_EQ_INT(checks, checks2);
    ASSERT_EQ_INT(first, first2);
    ASSERT_EQ_INT((int)trace, (int)trace2);
}

/* A ranged unit with its target in reach and its shots landing has no
 * reason to look (legacy:11103-11131). */
TEST(a_ranged_unit_with_its_target_in_reach_keeps_it) {
    int first = -1, checks = 0;
    uint32_t trace = 0;
    int switches = lf_picker_run(LF_PICKER, UNIT_AGGRO_OFFENSIVE, 0, 6000,
                                 &first, &trace, &checks);
    printf("(first %d, %d switches in %d checks) ", first, switches, checks);
    ASSERT(first >= 0);
    ASSERT(checks > 0);
    ASSERT_EQ_INT(0, switches);
}

/* Holding position, not on fire at will, or on an attack order, it
 * stays on its target. */
TEST(a_unit_holding_position_or_ordered_never_looks_again) {
    int first = -1, checks = 0;
    uint32_t trace = 0;
    int held = lf_picker_run(LF_PICKER, UNIT_AGGRO_DEFENSIVE, 0, 1200,
                             &first, &trace, &checks);
    ASSERT(first >= 0);
    ASSERT_EQ_INT(0, held);
    ASSERT_EQ_INT(0, checks);
    int ordered = lf_picker_run(LF_PICKER, UNIT_AGGRO_OFFENSIVE, 1, 1200,
                                &first, &trace, &checks);
    ASSERT(first >= 0);
    ASSERT_EQ_INT(0, ordered);
    ASSERT_EQ_INT(0, checks);
}

/* The handler returns at once for a unit with no mover or with canfly
 * (legacy:11351-11355), so a tower and a flyer on offensive never look
 * again this way. */
static int lf_never_looks_again(int def) {
    int first = -1, checks = -1;
    uint32_t trace = 0;
    int switches = lf_picker_run(def, UNIT_AGGRO_OFFENSIVE, 0, 6000,
                                 &first, &trace, &checks);
    printf("(first %d, %d switches in %d checks) ", first, switches, checks);
    return first >= 0 && switches == 0 && checks == 0;
}

TEST(a_tower_never_looks_again_this_way) {
    ASSERT(lf_never_looks_again(LF_TOWER));
}

TEST(a_flyer_never_looks_again_this_way) {
    ASSERT(lf_never_looks_again(LF_FLYPICK));
}

/* A blade with its target in reach looks at nothing else
 * (legacy:11512-11517). */
TEST(a_blade_with_its_target_in_reach_keeps_it) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = Units_Spawn(LF_BLADEROAM, 1, 0, LF_SX, LF_ROW);
    int near = lf_spawn(LF_STURDY, 2, LF_SX + 32, LF_ROW);
    ASSERT(a >= 0 && near >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    for (int i = 0; i < 10; i++) Units_TickEngines();
    ASSERT_EQ_INT(near, lf_unit(a)->target);
    int other = lf_spawn(LF_STURDY, 2, LF_SX + 150, LF_ROW);
    ASSERT(other >= 0);
    int kept = 1;
    for (int i = 0; i < 6000; i++) {
        Units_TickEngines();
        if (lf_unit(near)->alive == UNIT_ALIVE_ACTIVE && lf_unit(a)->target != near) kept = 0;
    }
    lf_end();
    ASSERT(kept);
}

/* The one a walker passes is taken before long, when it is out of reach
 * of what it was after. */
TEST(a_blade_on_its_way_takes_what_walks_past) {
    int kept = 0;
    for (int seed = 0; seed < 4; seed++) {
        ASSERT_NOT_NULL(lf_world(0, 0));
        for (int k = 0; k < seed * 3; k++) (void)World_Rand(7);
        int a = Units_Spawn(LF_SLOWBLADE, 1, 0, LF_SX, LF_ROW);
        int far = lf_spawn(LF_STURDY, 2, LF_SX + 240, LF_ROW);
        ASSERT(a >= 0 && far >= 0);
        Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
        for (int i = 0; i < 4; i++) Units_TickEngines();
        ASSERT_EQ_INT(far, lf_unit(a)->target);
        int past = lf_spawn(LF_STURDY, 2, LF_SX + 100, LF_ROW + 40);
        ASSERT(past >= 0);
        int took = 0;
        for (int i = 0; i < 3600 && !took; i++) {
            Units_TickEngines();
            took = lf_unit(a)->target == past;
        }
        kept += !took;
        lf_end();
    }
    printf("(%d of 4 still ignored it after a minute) ", kept);
    ASSERT_EQ_INT(0, kept);
}

/* A `def` of seat one walks 1400 px east between two dummies standing
 * `off` px either side of its way. Returns the harm done to them, and
 * whether the walker ever took one for its own target or strayed. */
static int lf_pass_run(int def, int aggro, int off, int *out_turned) {
    if (!lf_world(0, 0)) return -1;
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int n = lf_spawn(LF_TARGET, 2, LF_SX + 700, LF_ROW - off);
    int s = lf_spawn(LF_TARGET, 2, LF_SX + 700, LF_ROW + off);
    if (a < 0 || n < 0 || s < 0) return -1;
    Units_DebugSetAggro(a, aggro);
    Units_CommandMoveUnit(a, LF_SX + 1400, LF_ROW);
    int turned = 0;
    for (int i = 0; i < 4000 && lf_unit(a)->cmd_kind == UNIT_CMD_MOVE; i++) {
        Units_TickEngines();
        int32_t dy = lf_unit(a)->world_y - LF_ROW;
        if (lf_unit(a)->target >= 0 || dy > off || dy < -off) turned = 1;
    }
    if (lf_unit(a)->world_x < LF_SX + 1380) turned = 1;
    int harm = 2 * lf_unit(n)->max_health - lf_unit(n)->health - lf_unit(s)->health;
    *out_turned = turned;
    lf_end();
    return harm;
}

/* On a move order the walk goes on and the weapons take what comes in
 * reach, firing as it walks. Hold fire takes nothing
 * (legacy:10354-10356, legacy:19247-19285). */
TEST(a_walker_on_a_move_order_fires_at_what_it_passes) {
    int bow_turned = 0, held_turned = 0, blade_turned = 0;
    int bow = lf_pass_run(LF_ARCHER, UNIT_AGGRO_OFFENSIVE, 300, &bow_turned);
    int held = lf_pass_run(LF_ARCHER, UNIT_AGGRO_PASSIVE, 300, &held_turned);
    int blade = lf_pass_run(LF_SWORD, UNIT_AGGRO_DEFENSIVE, 30, &blade_turned);
    printf("(bow did %d, held fire %d, blade %d) ", bow, held, blade);
    ASSERT(bow > 0);
    ASSERT_EQ_INT(0, bow_turned);
    ASSERT_EQ_INT(0, held);
    ASSERT_EQ_INT(0, held_turned);
    ASSERT(blade > 0);
    ASSERT_EQ_INT(0, blade_turned);
}

/* Hold fire drops what a walker's weapons took at once, before the
 * next fire tick can loose at it (legacy:9820-9846). */
TEST(hold_fire_drops_what_a_walker_took) {
    ASSERT(lf_world(0, 0));
    int a = Units_Spawn(LF_ARCHER, 1, 0, LF_SX, LF_ROW);
    int n = lf_spawn(LF_TARGET, 2, LF_SX + 700, LF_ROW - 300);
    ASSERT(a >= 0 && n >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_OFFENSIVE);
    Units_CommandMoveUnit(a, LF_SX + 1400, LF_ROW);
    for (int i = 0; i < 4000 && lf_unit(a)->pass_id == 0; i++) Units_TickEngines();
    ASSERT(lf_unit(a)->pass_id != 0);
    ASSERT(Units_OrderSetAggro(a, UNIT_AGGRO_PASSIVE));
    ASSERT_EQ_INT(0, (int)lf_unit(a)->pass_id);
    lf_end();
}

/* A maneuvering unit that takes the nearest looks again too, not only a
 * random picker, and takes what it finds only inside its leash
 * (legacy:11520). One that roams has no leash (legacy:13733-13737).
 * It chases a dummy 500 px east, then one turns up 300 px west, nearer
 * but past a leash of nothing plus its reach of 200. Returns 1 when it
 * switches, at the end of a wait, and 0 when it keeps the first. */
static int lf_leash_run(int def, int *out_checks) {
    if (!lf_world(0, 0)) return -1;
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int far = lf_spawn(LF_TARGET, 2, LF_SX + 500, LF_ROW);
    if (a < 0 || far < 0) return -1;
    for (int i = 0; i < 4; i++) Units_TickEngines();
    if (lf_unit(a)->target != far) return -1;
    int near = lf_spawn(LF_TARGET, 2, LF_SX - 300, LF_ROW);
    if (near < 0) return -1;
    int checks = 0, result = 0;
    int wait = lf_unit(a)->research_wait;
    for (int i = 0; i < 3000 && result == 0; i++) {
        Units_TickEngines();
        int now = lf_unit(a)->target;
        if (wait == 1) checks++;
        if (now == near) result = wait == 1 ? 1 : -2;
        else if (now != far) result = -1;
        wait = lf_unit(a)->research_wait;
    }
    *out_checks = checks;
    lf_end();
    return result;
}

TEST(a_unit_looks_again_only_inside_its_leash) {
    int cs = 0, cl = 0, cr = 0;
    int short_leash = lf_leash_run(LF_SEEKER, &cs);
    int long_leash = lf_leash_run(LF_SEEKFAR, &cl);
    int roams = lf_leash_run(LF_ROAMER, &cr);
    printf("(short %d after %d, long %d after %d, roam %d after %d) ",
           short_leash, cs, long_leash, cl, roams, cr);
    /* Over 3000 ticks, well past the 20 or so checks a switch takes. */
    ASSERT_EQ_INT(0, short_leash);
    ASSERT(cs >= 3000 / 24);
    ASSERT_EQ_INT(1, long_leash);
    ASSERT_EQ_INT(1, roams);
}

/* A dummy 150 px east of a `def` walks 1400 px further on. Returns how
 * far east of its post the unit got, and where it stands and what it
 * holds after `ticks`. */
static int32_t lf_chase_run(int def, int ticks, int32_t *out_x, int *out_target) {
    if (!lf_world(0, 0)) return -1;
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 150, LF_ROW);
    if (a < 0 || t < 0) return -1;
    for (int i = 0; i < 10; i++) Units_TickEngines();
    if (lf_unit(a)->target != t) return -2;
    Units_CommandMoveUnit(t, LF_SX + 1550, LF_ROW);
    int32_t far = LF_SX;
    for (int i = 0; i < ticks; i++) {
        Units_TickEngines();
        if (lf_unit(a)->world_x > far) far = lf_unit(a)->world_x;
    }
    *out_x = lf_unit(a)->world_x;
    *out_target = lf_unit(a)->target;
    lf_end();
    return far - LF_SX;
}

/* A maneuvering unit follows a target it took on for itself no further
 * than maneuverleashlength from where it stood, then walks back there.
 * One that roams follows on (legacy:181879-181947, legacy:11020). */
TEST(a_unit_gives_up_a_chase_at_its_leash_and_walks_back) {
    int32_t rx = 0, ox = 0;
    int rt = 0, ot = 0;
    int32_t rover = lf_chase_run(LF_ROVER, 4000, &rx, &rt);
    int32_t roam = lf_chase_run(LF_ROVEROAM, 4000, &ox, &ot);
    printf("(rover out %d, back at %d holding %d, roamer out %d) ",
           rover, rx - LF_SX, rt, roam);
    ASSERT(rover >= 480 && rover <= 520);
    ASSERT(rx >= LF_SX - 8 && rx <= LF_SX + 8);
    ASSERT_EQ_INT(-1, rt);
    ASSERT(roam > 1000);
}

/* The computer's engage on a dummy that walks 1400 px off: as a fight it
 * follows no further than its leash and walks back, holding position or
 * roaming, where an attack order follows on (legacy:10843-10851, :11020).
 * ai is the seat's difficulty when the computer plays it, -1 for a player. */
static int32_t lf_engage_run(int def, int fight, int ai, int32_t *out_x, int *out_target) {
    GameWorld *w = lf_world(0, 0);
    if (!w) return -1;
    if (ai >= 0) {
        w->cfg.players[0].kind = TAK_SLOT_AI;
        w->cfg.players[0].ai_difficulty = ai;
    }
    int a = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 150, LF_ROW);
    if (a < 0 || t < 0) return -1;
    if (fight) {
        if (!Units_CommandFightUnit(a, t)) return -2;
    } else {
        Units_CommandAttackUnit(a, t);
    }
    Units_CommandMoveUnit(t, LF_SX + 1550, LF_ROW);
    int32_t far = LF_SX;
    for (int i = 0; i < 4000; i++) {
        Units_TickEngines();
        if (lf_unit(a)->world_x > far) far = lf_unit(a)->world_x;
    }
    *out_x = lf_unit(a)->world_x;
    *out_target = lf_unit(a)->target;
    lf_end();
    return far - LF_SX;
}

TEST(the_computers_engage_gives_up_at_the_leash) {
    int32_t hx = 0, rx = 0, ox = 0;
    int ht = 0, rt = 0, ot = 0;
    for (int ai = -1; ai <= 2; ai++) {
        int32_t hold = lf_engage_run(LF_HOLDER, 1, ai, &hx, &ht);
        int32_t roam = lf_engage_run(LF_ROVEROAM, 1, ai, &rx, &rt);
        printf("(seat %d: holder out %d back at %d on %d, roamer out %d back at %d) ",
               ai, hold, hx - LF_SX, ht, roam, rx - LF_SX);
        ASSERT(hold >= 480 && hold <= 520);
        ASSERT(hx >= LF_SX - 8 && hx <= LF_SX + 8);
        ASSERT_EQ_INT(-1, ht);
        ASSERT(roam >= 480 && roam <= 520);
        ASSERT(rx >= LF_SX - 8 && rx <= LF_SX + 8);
    }
    int32_t order = lf_engage_run(LF_HOLDER, 0, 1, &ox, &ot);
    printf("(ordered out %d) ", order);
    ASSERT(order > 1000);
}

/* A fight it could not reach from the end of its leash is not taken: a
 * dummy past its 500 px leash and 200 px range is passed over, one inside
 * them is taken. */
TEST(the_computers_engage_passes_over_what_its_leash_cannot_reach) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = Units_Spawn(LF_HOLDER, 1, 0, LF_SX, LF_ROW);
    int far = lf_spawn(LF_TARGET, 2, LF_SX + 1100, LF_ROW);
    int near = lf_spawn(LF_TARGET, 2, LF_SX + 650, LF_ROW);
    ASSERT(a >= 0 && far >= 0 && near >= 0);
    int took_far = Units_CommandFightUnit(a, far);
    int took_near = Units_CommandFightUnit(a, near);
    lf_end();
    printf("(1100 px: %d, 650 px: %d) ", took_far, took_near);
    ASSERT_EQ_INT(0, took_far);
    ASSERT_EQ_INT(1, took_near);
}

/* Return fire takes the same post: the shooter dead, it walks back. */
TEST(a_unit_that_answered_a_hit_walks_back_to_its_post) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int a = Units_Spawn(LF_ROVER, 1, 0, LF_SX, LF_ROW);
    int s = lf_spawn(LF_BOLT, 2, LF_SX + 400, LF_ROW);
    ASSERT(a >= 0 && s >= 0);
    LfShot r = lf_fire(s, a, 300);
    ASSERT(r.fired);
    int answered = lf_unit(a)->target == s;
    for (int i = 0; i < 600 && lf_unit(a)->world_x < LF_SX + 150; i++)
        Units_TickEngines();
    int32_t out = lf_unit(a)->world_x - LF_SX;
    Units_DebugRemove(s);
    for (int i = 0; i < 1200; i++) Units_TickEngines();
    int32_t back = lf_unit(a)->world_x - LF_SX;
    lf_end();
    printf("(answered %d, out %d, back at %d) ", answered, out, back);
    ASSERT(answered);
    ASSERT(out >= 150);
    ASSERT(back >= -8 && back <= 8);
}

/* A guard attacks what has just hit the unit it guards, and once that
 * is gone it guards again (legacy:14035-14052, legacy:181888-181915). */
TEST(a_guard_attacks_what_hits_the_unit_it_guards) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int c = lf_spawn(LF_TARGET, 1, LF_SX, LF_ROW);
    int g = Units_Spawn(LF_ROVER, 1, 0, LF_SX - 60, LF_ROW);
    int s = lf_spawn(LF_BOLT, 2, LF_SX + 400, LF_ROW);
    ASSERT(c >= 0 && g >= 0 && s >= 0);
    ASSERT_EQ_INT(1, Units_OrderGuard(g, c));
    LfShot r = lf_fire(s, c, 300);
    for (int i = 0; i < 2; i++) Units_TickEngines();
    int hit = lf_unit(c)->health < lf_unit(c)->max_health;
    int kind = lf_unit(g)->cmd_kind, target = lf_unit(g)->target;
    Units_DebugRemove(s);
    for (int i = 0; i < 30; i++) Units_TickEngines();
    int back_kind = lf_unit(g)->cmd_kind, back_target = lf_unit(g)->target;
    lf_end();
    printf("(hit %d, guard order %d on %d, then %d on %d) ", hit, kind, target,
           back_kind, back_target);
    ASSERT(r.fired && hit);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, kind);
    ASSERT_EQ_INT(s, target);
    ASSERT_EQ_INT(UNIT_CMD_GUARD, back_kind);
    ASSERT_EQ_INT(c, back_target);
}

/* A patrol from the post to 600 px east meets a dummy 150 px off its
 * route, which walks 1300 px further off once the fight starts. The
 * patroller follows it to its leash from where it left the route, walks
 * back there and goes on to the end of the route (legacy:10843-10851).
 * Returns 1 when it got there, with how far off the route it went and
 * how near it came back to where it left. With hunt it is given the
 * mission's attack move to the end of the route instead. */
static int lf_patrol_run(int def, int hunt, int32_t *out_off, int32_t *out_back) {
    if (!lf_world(0, 0)) return -1;
    int p = Units_Spawn(def, 1, 0, LF_SX, LF_ROW);
    int d = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW - 150);
    if (p < 0 || d < 0) return -1;
    if (!(hunt ? Units_OrderHunt : Units_OrderPatrol)(p, LF_SX + 600, LF_ROW)) return -1;
    int i = 0;
    for (; i < 1200 && lf_unit(p)->target != d; i++) Units_TickEngines();
    if (lf_unit(p)->target != d) return -2;
    int32_t lx = lf_unit(p)->world_x, ly = lf_unit(p)->world_y;
    Units_CommandMoveUnit(d, LF_SX + 300, LF_ROW - 1450);
    int32_t off = 0;
    int64_t back2 = INT64_MAX;
    int given_up = 0, reached = 0;
    for (i = 0; i < 6000 && !reached; i++) {
        Units_TickEngines();
        const Unit *u = lf_unit(p);
        int ended = hunt && u->cmd_kind == UNIT_CMD_NONE;
        if (u->cmd_kind != UNIT_CMD_PATROL && !ended) return -3;
        if (LF_ROW - u->world_y > off) off = LF_ROW - u->world_y;
        if (u->target < 0) given_up = 1;
        if (given_up) {
            int64_t dx = u->world_x - lx, dy = u->world_y - ly;
            if (dx * dx + dy * dy < back2) back2 = dx * dx + dy * dy;
        }
        int64_t bx = u->world_x - (LF_SX + 600), by = u->world_y - LF_ROW;
        int there = bx * bx + by * by <= 100;
        /* A hunt passes only once it has ended, and only at its point. */
        if (!hunt && given_up && there) reached = 1;
        if (ended) reached = !given_up ? -4 : there ? 1 : -5;
    }
    lf_end();
    *out_off = off;
    *out_back = back2 == INT64_MAX ? -1 : (int32_t)back2;
    return reached;
}

TEST(a_patroller_breaks_off_at_its_leash_and_resumes_its_route) {
    int32_t off = 0, back2 = 0, hoff = 0, hback2 = 0;
    int rover = lf_patrol_run(LF_ROVER, 0, &off, &back2);
    /* Holding position or not, a patrol closes in (legacy:181900-181911). */
    int holder = lf_patrol_run(LF_HOLDER, 0, &hoff, &hback2);
    /* A mission's `ma` keeps the leash and goes on with no walk back. */
    int32_t aoff = 0, aback2 = 0;
    int hunt = lf_patrol_run(LF_ROVER, 1, &aoff, &aback2);
    printf("(rover %d off %d back %d, holder %d off %d back %d, hunt %d off %d back %d) ",
           rover, off, back2, holder, hoff, hback2, hunt, aoff, aback2);
    ASSERT_EQ_INT(1, rover);
    ASSERT(off >= 400 && off <= 700);
    ASSERT(back2 >= 0 && back2 <= 100);
    ASSERT_EQ_INT(1, holder);
    ASSERT(hoff >= 400 && hoff <= 700);
    ASSERT(hback2 >= 0 && hback2 <= 100);
    ASSERT_EQ_INT(1, hunt);
    ASSERT(aoff >= 400 && aoff <= 700);
    ASSERT(aback2 > 100 * 100);
}

/* A builder on patrol mends a damaged building of its side it passes,
 * then goes on with the patrol, and leaves an enemy's alone
 * (legacy:10861-10930). */
TEST(a_patrolling_builder_mends_what_it_passes_and_goes_on) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int m = Units_Spawn(LF_MASON, 1, 0, LF_SX, LF_ROW);
    int own = Units_Spawn(LF_POST, 1, 0, LF_SX + 300, LF_ROW + 100);
    int foe = Units_Spawn(LF_POST, 2, 1, LF_SX + 300, LF_ROW - 100);
    ASSERT(m >= 0 && own >= 0 && foe >= 0);
    ((Unit *)lf_unit(own))->health = 500;
    ((Unit *)lf_unit(foe))->health = 500;
    ASSERT_EQ_INT(1, Units_OrderPatrol(m, LF_SX + 600, LF_ROW));
    int mended = 0, reached = 0, kind_after = -1;
    for (int i = 0; i < 4000 && !reached; i++) {
        Units_TickEngines();
        const Unit *u = lf_unit(m);
        if (!mended && lf_unit(own)->health >= 1000) mended = i + 1;
        int64_t bx = u->world_x - (LF_SX + 600), by = u->world_y - LF_ROW;
        if (mended && bx * bx + by * by <= 100) {
            reached = i + 1;
            kind_after = u->cmd_kind;
        }
    }
    int foe_hp = lf_unit(foe)->health;
    lf_end();
    printf("(mended at %d, reached the end at %d) ", mended, reached);
    ASSERT(mended > 0);
    ASSERT(reached > mended);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, kind_after);
    ASSERT_EQ_INT(500, foe_hp);
}

/* A blade never takes a flyer in the air, by its search or by an order,
 * where a bow does (legacy:21164, legacy:246390-246403, legacy:11383). */
TEST(a_blade_never_strikes_a_flyer_in_the_air) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int b = lf_spawn(LF_BLADEPICK, 1, LF_SX, LF_ROW);
    int bow = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW + 200);
    int h = lf_spawn(LF_HAWK, 2, LF_SX + 80, LF_ROW);
    ASSERT(b >= 0 && bow >= 0 && h >= 0);
    ASSERT(Units_OrderPatrol(h, LF_SX + 140, LF_ROW));
    for (int i = 0; i < 120; i++) Units_TickEngines();
    ASSERT_EQ_INT(1, lf_unit(h)->flying);
    Units_DebugSetAggro(b, UNIT_AGGRO_OFFENSIVE);
    int held = 0;
    for (int i = 0; i < 900; i++) {
        Units_TickEngines();
        if (lf_unit(b)->target == h) held++;
    }
    int hp = lf_unit(h)->health;
    int blade_can = Units_WeaponCanTake(b, h);
    int bow_can = Units_WeaponCanTake(bow, h);
    Units_OrderAttack(b, h);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    int ordered = lf_unit(b)->target;
    int kind = lf_unit(b)->cmd_kind;
    lf_end();
    printf("(held %d ticks, hawk at %d hp) ", held, hp);
    ASSERT_EQ_INT(0, held);
    ASSERT_EQ_INT(500, hp);
    ASSERT_EQ_INT(0, blade_can);
    ASSERT_EQ_INT(1, bow_can);
    ASSERT_EQ_INT(-1, ordered);
    ASSERT_EQ_INT(UNIT_CMD_NONE, kind);
}

/* A flyer on the ground holds its weapons, and one that takes a target
 * of its own lifts to attack it, so it fires only from the air
 * (legacy:24563-24600, legacy:186996-187028, legacy:25786-25797). */
TEST(a_flyer_on_the_ground_takes_off_before_it_shoots) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *fd = (UnitDef *)Units_GetDef(LF_HAWK);
    fd->weapons[0] = Units_GetDef(LF_ARCHER)->weapons[0];
    fd->num_weapons = 1;
    int h = lf_spawn(LF_HAWK, 1, LF_SX, LF_ROW);
    int foe = lf_spawn(LF_STURDY, 2, LF_SX + 300, LF_ROW);
    ASSERT(h >= 0 && foe >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    Units_DebugSetAggro(h, UNIT_AGGRO_OFFENSIVE);
    int shots = 0, ground_shots = 0, flew = 0;
    int prev = lf_unit(h)->weapon_state[0].cooldown_ticks;
    for (int i = 0; i < 900; i++) {
        Units_TickEngines();
        const Unit *u = lf_unit(h);
        int cd = u->weapon_state[0].cooldown_ticks;
        if (cd > prev) {
            shots++;
            if (!u->flying) ground_shots++;
        }
        prev = cd;
        flew |= u->flying;
    }
    lf_end();
    printf("(%d shots, %d from the ground, flew %d) ", shots, ground_shots, flew);
    ASSERT(shots > 0);
    ASSERT_EQ_INT(0, ground_shots);
    ASSERT_EQ_INT(1, flew);
}

/* A swordsman boarding a flying transport keeps walking to it once it
 * lifts: the board order names a friend, which carries no weapon test
 * (legacy:10505-10580). */
TEST(a_blade_boards_a_flying_transport) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *td = (UnitDef *)Units_GetDef(LF_HAWK);
    td->cap_flags |= UNIT_CAP_TRANSPORT;
    td->transport_capacity = 4;
    td->transport_distance = 150;
    int t = lf_spawn(LF_HAWK, 1, LF_SX, LF_ROW);
    int b = lf_spawn(LF_BLADEPICK, 1, LF_SX + 100, LF_ROW);
    ASSERT(t >= 0 && b >= 0);
    int one[1] = { t };
    ASSERT_EQ_INT(1, Units_OrderLoadGroup(one, 1, b, 0));
    int flew = 0, aboard = 0;
    for (int i = 0; i < 600 && !aboard; i++) {
        Units_TickEngines();
        flew |= lf_unit(t)->flying;
        aboard = lf_unit(b)->alive == UNIT_ALIVE_TRANSPORTED;
    }
    lf_end();
    printf("(flew %d, aboard %d) ", flew, aboard);
    ASSERT_EQ_INT(1, flew);
    ASSERT_EQ_INT(1, aboard);
}

/* ── what the blast hook hears ─────────────────────────────────────── */

TEST(a_rock_on_the_ground_tells_the_hook_where_and_whose) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_SIEGE, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    lf_listen();
    ASSERT(Units_DebugFireGround(s, 0, LF_TX, LF_ROW));
    for (int t = 0; t < 400 && g_lf_blasts == 0; t++) Units_TickEngines();
    Units_SetBlastHook(NULL);
    ASSERT_EQ_INT(1, g_lf_blasts);
    const UnitsBlast *b = &g_lf_blast[0];
    ASSERT_EQ_INT(LF_SIEGE, b->def);
    ASSERT_EQ_INT(0, b->slot);
    ASSERT_EQ_INT(s, b->shooter);
    ASSERT_EQ_INT(-1, b->struck);
    ASSERT_EQ_INT(1, b->player);
    ASSERT_EQ_INT(80, b->damage);
    ASSERT_EQ_INT(0, b->in_water);
    ASSERT(b->x > LF_TX - 24 && b->x < LF_TX + 24 && b->y > LF_ROW - 24 && b->y < LF_ROW + 24);
    printf("(dir %.2f %.2f %.2f) ", b->dir_x, b->dir_y, b->dir_up);
    /* Lobbed east, and coming down steeply. */
    ASSERT(b->dir_x > 0.05f);
    ASSERT(b->dir_y > -0.05f && b->dir_y < 0.05f);
    ASSERT(b->dir_up < -0.5f);
    lf_end();
}

TEST(an_arrow_tells_the_hook_the_unit_it_struck) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    lf_listen();
    LfShot r = lf_fire(s, t, 300);
    Units_SetBlastHook(NULL);
    ASSERT(r.fired);
    ASSERT_EQ_INT(1, g_lf_blasts);
    ASSERT_EQ_INT(t, g_lf_blast[0].struck);
    ASSERT_EQ_INT(LF_ARCHER, g_lf_blast[0].def);
    ASSERT_EQ_INT(0, g_lf_blast[0].area_of_effect);
    ASSERT(lf_unit(t)->health < 1000);
    lf_end();
}

TEST(lightning_tells_the_hook_as_it_strikes) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int s = lf_spawn(LF_LIGHTNING, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW);
    ASSERT(s >= 0 && t >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    lf_listen();
    ASSERT(Units_DebugFireAt(s, 0, t));
    Units_SetBlastHook(NULL);
    ASSERT_EQ_INT(1, g_lf_blasts);
    ASSERT_EQ_INT(t, g_lf_blast[0].struck);
    ASSERT_EQ_INT(LF_LIGHTNING, g_lf_blast[0].def);
    /* The bolt runs east from the muzzle to the target. */
    ASSERT(g_lf_blast[0].dir_x > 0.9f);
    lf_end();
}

/* A shot read back from a save keeps no record of whose it was, and must
 * not take the record of the last shot that held its slot. */
TEST(a_shot_read_back_from_a_save_names_no_weapon) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    int pult = lf_spawn(LF_SIEGE, 1, LF_SX, LF_ROW);
    int bow = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW + 200);
    int t = lf_spawn(LF_TARGET, 2, LF_TX, LF_ROW + 200);
    ASSERT(pult >= 0 && bow >= 0 && t >= 0);
    for (int i = 0; i < 4; i++) Units_TickEngines();
    ASSERT(Units_DebugFireGround(pult, 0, LF_TX, LF_ROW));
    Units_TickEngines();
    int count = 0;
    const Projectile *ps = Units_GetProjectiles(&count);
    ASSERT(count >= 1 && count <= 4);
    Projectile saved[4];
    memcpy(saved, ps, sizeof(Projectile) * (size_t)count);
    int n = count;
    for (int i = 0; i < 400; i++) Units_TickEngines();
    /* The bow's arrow takes the rock's slot and lands. */
    LfShot r = lf_fire(bow, t, 300);
    ASSERT(r.fired);
    Projectile *pool = Units_LoadProjectiles(n);
    ASSERT_NOT_NULL(pool);
    memcpy(pool, saved, sizeof(Projectile) * (size_t)n);
    lf_listen();
    for (int i = 0; i < 400 && g_lf_blasts == 0; i++) Units_TickEngines();
    Units_SetBlastHook(NULL);
    ASSERT_EQ_INT(1, g_lf_blasts);
    ASSERT_EQ_INT(-1, g_lf_blast[0].def);
    ASSERT_EQ_INT(-1, g_lf_blast[0].slot);
    lf_end();
}

TEST(the_blast_hook_leaves_the_volley_as_it_was) {
    int hurt_a = 0, hurt_b = 0;
    uint32_t a = lf_volley_hash(&hurt_a);
    lf_listen();
    uint32_t b = lf_volley_hash(&hurt_b);
    Units_SetBlastHook(NULL);
    printf("(%d blasts) ", g_lf_blasts);
    ASSERT(g_lf_blasts >= 3);
    ASSERT_EQ_INT((int)a, (int)b);
    ASSERT_EQ_INT(hurt_a, hurt_b);
}

/* ── what the feature hook hears ───────────────────────────────────── */

#define LF_EVENTS 64
static FeatureEvent g_lf_event[LF_EVENTS];
static int g_lf_events;

static void lf_note_event(const GameWorld *w, const FeatureEvent *e) {
    (void)w;
    if (g_lf_events < LF_EVENTS) g_lf_event[g_lf_events] = *e;
    g_lf_events++;
}

static void lf_hear(void) {
    g_lf_events = 0;
    Features_SetEventHook(lf_note_event);
}

/* The nth event of a kind for an instance, or NULL. */
static const FeatureEvent *lf_heard(int kind, int idx, int nth) {
    for (int i = 0; i < g_lf_events && i < LF_EVENTS; i++)
        if (g_lf_event[i].kind == kind && g_lf_event[i].idx == idx && nth-- == 0) return &g_lf_event[i];
    return NULL;
}

TEST(a_felled_tree_tells_the_hook_its_hit_death_and_stage) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int t = lf_place(w, FD_TREE, 90, 90);
    ASSERT(s >= 0 && t >= 0);
    int32_t x = 90 * 16 + 8, y = 90 * 16 + 8;
    lf_ticks(4);
    lf_hear();
    ASSERT(Units_DebugBlastAt(s, 0, x, y));
    lf_ticks(44);
    Features_SetEventHook(NULL);
    ASSERT_EQ_INT(3, g_lf_events);
    const FeatureEvent *hit = &g_lf_event[0], *dying = &g_lf_event[1], *dead = &g_lf_event[2];
    ASSERT_EQ_INT(FEATURE_EVENT_HIT, hit->kind);
    ASSERT_EQ_INT(t, hit->idx);
    ASSERT_EQ_INT(FD_TREE, hit->def);
    ASSERT_EQ_INT(2000, hit->damage);
    ASSERT_EQ_INT(0, hit->left);
    ASSERT_EQ_INT(1, hit->blast);
    ASSERT(hit->bx == x && hit->by == y);
    ASSERT_EQ_INT(FEATURE_EVENT_DYING, dying->kind);
    /* Ten pictures of two of the original's frames. */
    ASSERT_EQ_INT(20, dying->frames);
    ASSERT_EQ_INT(1, dying->blast);
    ASSERT_EQ_INT(FEATURE_EVENT_DEAD, dead->kind);
    ASSERT_EQ_INT(t, dead->idx);
    ASSERT_EQ_INT(FD_TREE, dead->def);
    ASSERT_EQ_INT(FD_TREEDEAD, dead->new_def);
    ASSERT_EQ_INT(0, dead->blast);
    lf_end();
}

TEST(a_wall_tells_the_hook_each_hit_and_what_it_has_left) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int wl = lf_place(w, FD_WALL, 90, 90);
    int r = lf_place(w, FD_ROCK, 94, 90);
    ASSERT(s >= 0 && wl >= 0 && r >= 0);
    lf_ticks(4);
    lf_hear();
    ASSERT(Units_DebugBlastAt(s, 0, 90 * 16 + 16, 90 * 16 + 16));
    ASSERT(Units_DebugBlastAt(s, 0, 94 * 16 + 16, 90 * 16 + 16));
    Features_SetEventHook(NULL);
    const FeatureEvent *hit = lf_heard(FEATURE_EVENT_HIT, wl, 0);
    ASSERT_NOT_NULL(hit);
    ASSERT_EQ_INT(2000, hit->damage);
    ASSERT_EQ_INT(10000, hit->left);
    /* A rock the blast reached, which ignores it. */
    const FeatureEvent *rock = lf_heard(FEATURE_EVENT_HIT, r, 0);
    ASSERT_NOT_NULL(rock);
    ASSERT_EQ_INT(0, rock->damage);
    ASSERT_EQ_INT(FD_ROCK, rock->def);
    lf_end();
}

TEST(a_fire_tells_the_hook_where_it_caught_and_burnt_out) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TORCH, 1, LF_SX, LF_ROW);
    ASSERT(s >= 0);
    int mid, e6, e9, w6, w9;
    lf_forest(w, &mid, &e6, &e9, &w6, &w9);
    lf_ticks(4);
    lf_hear();
    ASSERT(Units_DebugBlastAt(s, 0, 100 * 16 + 8, 100 * 16 + 8));
    lf_ticks(1200);
    Features_SetEventHook(NULL);
    const FeatureEvent *lit = lf_heard(FEATURE_EVENT_BURNING, mid, 0);
    ASSERT_NOT_NULL(lit);
    ASSERT_EQ_INT(1, lit->blast);
    /* A burn of 200 pictures of two frames, with no flames to end it sooner. */
    ASSERT_EQ_INT(400, lit->frames);
    const FeatureEvent *caught = lf_heard(FEATURE_EVENT_BURNING, e6, 0);
    ASSERT_NOT_NULL(caught);
    ASSERT_EQ_INT(0, caught->blast);
    ASSERT_NULL(lf_heard(FEATURE_EVENT_BURNING, w6, 0));
    const FeatureEvent *burnt = lf_heard(FEATURE_EVENT_BURNT, mid, 0);
    ASSERT_NOT_NULL(burnt);
    ASSERT_EQ_INT(FD_LONGTREE, burnt->def);
    ASSERT_EQ_INT(FD_TREEBURNT, burnt->new_def);
    lf_end();
}

TEST(placing_sweeping_and_removing_tell_the_hook) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_hear();
    int a = lf_place(w, FD_TREE, 80, 80);
    int b = lf_place(w, FD_TREE, 84, 80);
    ASSERT(a >= 0 && b >= 0);
    ASSERT_EQ_INT(0, Features_SweepInstance(w, a));
    ASSERT_EQ_INT(0, Features_RemoveInstance(w, a));
    Features_SetEventHook(NULL);
    ASSERT_EQ_INT(4, g_lf_events);
    ASSERT_EQ_INT(FEATURE_EVENT_PLACED, g_lf_event[0].kind);
    ASSERT_EQ_INT(a, g_lf_event[0].idx);
    ASSERT_EQ_INT(FD_TREE, g_lf_event[0].def);
    ASSERT_EQ_INT(80 * 16 + 8, g_lf_event[0].x);
    ASSERT_EQ_INT(FEATURE_EVENT_PLACED, g_lf_event[1].kind);
    ASSERT_EQ_INT(FEATURE_EVENT_SWEPT, g_lf_event[2].kind);
    ASSERT_EQ_INT(a, g_lf_event[2].idx);
    /* The second tree moved down into the first one's place. */
    ASSERT_EQ_INT(FEATURE_EVENT_REMOVED, g_lf_event[3].kind);
    ASSERT_EQ_INT(84 * 16 + 8, g_lf_event[3].x);
    lf_end();
}

TEST(the_feature_hook_leaves_a_fire_as_it_was) {
    uint32_t a = lf_fire_hash(500);
    lf_hear();
    uint32_t b = lf_fire_hash(500);
    Features_SetEventHook(NULL);
    printf("(%d events) ", g_lf_events);
    ASSERT(g_lf_events > 10);
    ASSERT_EQ_INT((int)a, (int)b);
}

/* ── wandering shots ──────────────────────────────────────────────── */

#define LW_MAX 400
static int g_lw_blasts;
static int32_t g_lw_x[LW_MAX], g_lw_y[LW_MAX];
static UnitsBlast g_lw_last;
static void lw_note(const UnitsBlast *b) {
    if (g_lw_blasts < LW_MAX) {
        g_lw_x[g_lw_blasts] = b->x;
        g_lw_y[g_lw_blasts] = b->y;
    }
    g_lw_blasts++;
    g_lw_last = *b;
}

static const Projectile *lw_shot(void) {
    int n = 0;
    const Projectile *p = Units_GetProjectiles(&n);
    for (int i = 0; p && i < n; i++)
        if (p[i].alive && p[i].wander) return &p[i];
    return NULL;
}

/* The shot sets out 32 px from its caster toward its aim and moves
 * weaponvelocity, 1.5 px, a frame. On every frame of its 270 it bursts
 * where it is, no unit struck, and a unit it passes takes the falloff
 * of each burst that reaches it. Then it is gone (legacy:249059-249174,
 * 244963-245050). */
TEST(a_wandering_shot_bursts_on_every_frame_of_its_run) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TWISTER, 1, LF_SX, LF_ROW);
    int v = lf_spawn(LF_STURDY, 2, LF_SX + 100, LF_ROW);
    int aim = lf_spawn(LF_TARGET, 2, LF_SX + 600, LF_ROW);
    ASSERT(s >= 0 && v >= 0 && aim >= 0);
    lf_ticks(4);
    int hp = lf_unit(v)->health;
    g_lw_blasts = 0;
    Units_SetBlastHook(lw_note);
    ASSERT(Units_DebugFireAt(s, 0, aim));
    ASSERT_NOT_NULL(lw_shot());
    lf_ticks(700);
    Units_SetBlastHook(NULL);
    ASSERT_EQ_INT(270, g_lw_blasts);
    ASSERT(lw_shot() == NULL);
    int want = 0;
    for (int i = 0; i < 270; i++) {
        ASSERT_EQ_INT(LF_SX + 32 + (3 * (i + 1)) / 2, g_lw_x[i]);
        ASSERT_EQ_INT(LF_ROW, g_lw_y[i]);
        int d = g_lw_x[i] - (LF_SX + 100);
        want += Units_ComputeSplashDamage(200, 30, 0.0f, d < 0 ? -d : d);
    }
    ASSERT_EQ_INT(-1, g_lw_last.struck);
    ASSERT_EQ_INT(LF_TWISTER, g_lw_last.def);
    ASSERT_EQ_INT(0, g_lw_last.slot);
    ASSERT_EQ_INT(s, g_lw_last.shooter);
    printf("(%d hurt) ", want);
    ASSERT(want > 0);
    ASSERT_EQ_INT(want, hp - lf_unit(v)->health);
    lf_end();
}

/* Every variationtime the shot turns: the velocity it set out with plus
 * a draw from maxvariation times each part of its way, crossed onto the
 * other axis. Fired due east it keeps 1.5 px a frame east and drifts up
 * to 5 px a frame north or south, a new drift every 60 frames
 * (legacy:248966-248996, 249148-249156). */
TEST(a_wandering_shot_turns_every_variationtime) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TORNADO, 1, 1500, 1500);
    int aim = lf_spawn(LF_TARGET, 2, 2100, 1500);
    ASSERT(s >= 0 && aim >= 0);
    lf_ticks(4);
    ASSERT(Units_DebugFireAt(s, 0, aim));
    int32_t vy[300];
    int n = 0, bad = 0, turns = 0;
    for (int t = 0; t < 700; t++) {
        lf_ticks(1);
        if (Units_SimTick() & 1u) continue;
        const Projectile *p = lw_shot();
        if (!p || p->wander != UNIT_WANDER_LOOP || n >= 300) continue;
        if (p->wander_vx_fp != 98304) bad++;
        if (p->wander_vy_fp < -5 * 65536 || p->wander_vy_fp > 5 * 65536) bad++;
        vy[n] = p->wander_vy_fp;
        if (n > 0 && vy[n] != vy[n - 1]) {
            turns++;
            if (n % 60 != 0) bad++;
        }
        n++;
    }
    printf("(%d frames, %d turns) ", n, turns);
    ASSERT_EQ_INT(270, n);
    ASSERT_EQ_INT(0, bad);
    ASSERT(turns >= 3);
    lf_end();
}

/* Before its first frame the shot waits on its caster, and a caster
 * gone by then takes it along (legacy:249103-249111). Once it has
 * started it runs on without one. */
TEST(a_wandering_shot_goes_with_a_caster_gone_before_it_starts) {
    int blasts[2] = { -1, -1 };
    for (int later = 0; later < 2; later++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        int s = lf_spawn(LF_TWISTER, 1, LF_SX, LF_ROW);
        int aim = lf_spawn(LF_TARGET, 2, LF_SX + 600, LF_ROW);
        ASSERT(s >= 0 && aim >= 0);
        lf_ticks(4);
        if (Units_SimTick() & 1u) lf_ticks(1);
        g_lw_blasts = 0;
        Units_SetBlastHook(lw_note);
        ASSERT(Units_DebugFireAt(s, 0, aim));
        if (later) lf_ticks(6);
        ASSERT_EQ_INT(0, Units_DebugRemove(s));
        lf_ticks(700);
        Units_SetBlastHook(NULL);
        blasts[later] = g_lw_blasts;
        ASSERT(lw_shot() == NULL);
        lf_end();
    }
    ASSERT_EQ_INT(0, blasts[0]);
    ASSERT_EQ_INT(270, blasts[1]);
}

/* The bursts wound the scenery the shot passes as any blast does: the
 * tree in its way falls, and the rock the original cannot break breaks
 * only under the remastered rules (legacy:245236-245302, D-036). */
TEST(a_wandering_shot_wounds_the_scenery_it_passes) {
    int rock_hurt[2] = { -1, -1 }, rocks[2] = { -1, -1 }, tree_left[2] = { -1, -1 };
    for (int rules = 0; rules < 2; rules++) {
        GameWorld *w = lf_world(0, 0);
        ASSERT_NOT_NULL(w);
        TAK_Rules_Set(&w->cfg, TAK_ENH_REMASTERED, rules);
        int s = lf_spawn(LF_TWISTER, 1, LF_SX, LF_ROW);
        int aim = lf_spawn(LF_TARGET, 2, LF_SX + 600, LF_ROW);
        int r = lf_place(w, FD_ROCK, 60, 99);
        int t = lf_place(w, FD_TREE, 70, 100);
        ASSERT(s >= 0 && aim >= 0 && r >= 0 && t >= 0);
        lf_ticks(4);
        ASSERT(Units_DebugFireAt(s, 0, aim));
        lf_ticks(700);
        ASSERT(lw_shot() == NULL);
        rocks[rules] = tree_left[rules] = rock_hurt[rules] = 0;
        for (int i = 0; i < w->feature_count; i++) {
            if (w->features[i].global_idx == FD_TREE) tree_left[rules]++;
            if (w->features[i].global_idx != FD_ROCK) continue;
            rocks[rules]++;
            rock_hurt[rules] += w->features[i].damage_taken;
        }
        lf_end();
    }
    ASSERT_EQ_INT(1, rocks[0]);
    ASSERT_EQ_INT(0, rock_hurt[0]);
    ASSERT_EQ_INT(0, rocks[1]);
    ASSERT_EQ_INT(0, tree_left[0]);
    ASSERT_EQ_INT(0, tree_left[1]);
}

/* A shot part way through its run comes back from a save and runs on
 * the same: where it is, its next turn and the stream it draws from. */
TEST(a_wandering_shot_runs_on_the_same_after_a_load) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    int s = lf_spawn(LF_TORNADO, 1, 1500, 1500);
    int aim = lf_spawn(LF_TARGET, 2, 2100, 1500);
    int v = lf_spawn(LF_STURDY, 2, 1560, 1520);
    ASSERT(s >= 0 && aim >= 0 && v >= 0);
    lf_ticks(4);
    ASSERT(Units_DebugFireAt(s, 0, aim));
    lf_ticks(201);
    ASSERT_NOT_NULL(lw_shot());
    char err[256] = { 0 };
    const char *path = "lf_wander_save.oksave";
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));
    uint32_t at_save = TAK_SimHash();
    lf_ticks(300);
    uint32_t want = TAK_SimHash();
    TAK_SaveGame *sg = Save_Read(path, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    ASSERT_EQ_INT((int)at_save, (int)TAK_SimHash());
    lf_ticks(300);
    ASSERT_EQ_INT((int)want, (int)TAK_SimHash());
    remove(path);
    lf_end();
}

/* ── kills, blows and aims, from the screen suite (#545) ──────────── */

static UnitDef *lf_def(int def) { return (UnitDef *)Units_GetDef(def); }

/* The swordsman's numbers from its file: sight 135, a blade whose range
 * of 300 sets how far it looks, and 1.7 s to swing again. */
static UnitDef *lf_swordsman(void) {
    UnitDef *d = lf_def(LF_SWORD);
    d->sight_distance = 135;
    d->weapons[0].range = 300;
    d->weapons[0].reload_ticks = 102;
    return d;
}

/* The draw script on `def`: aimed at once, released half a second in. */
static int lf_drawing(int def) {
    static const char *const names[] = { "AimWeapon", "FireWeapon" };
    static const uint32_t offsets[] = { 0, 8 };
    return Units_DebugSetDefScript(def, LF_DRAW_SCRIPT,
                                   (int)(sizeof LF_DRAW_SCRIPT / 4), names, offsets, 2);
}

/* A shot that lands after its shooter fell still counts for the player
 * who fired it: the original credits the player recorded on the victim
 * (legacy:227300-227319), the kill, the score and no rank. */
TEST(a_shot_still_in_the_air_when_its_shooter_falls_scores_its_player) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_def(LF_TARGET)->kill_xp_value = 10;
    int s = lf_spawn(LF_ARCHER, 1, LF_SX, LF_ROW);
    int prey = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
    ASSERT(s >= 0 && prey >= 0);
    Units_SetHealthPercent(prey, 1);
    int kills0 = w->stats[1].kills, score0 = w->stats[1].score;
    lf_ticks(4);
    ASSERT(Units_DebugFireAt(s, 0, prey));
    int n = 0, in_air = 0;
    const Projectile *p = Units_GetProjectiles(&n);
    for (int i = 0; i < n; i++) if (p[i].alive && p[i].player_id == 1) in_air = 1;
    ASSERT_EQ_INT(1, Units_ScriptKill(s));
    for (int t = 0; t < 600 && lf_unit(prey)->alive == UNIT_ALIVE_ACTIVE; t++)
        Units_TickEngines();
    int prey_alive = lf_unit(prey)->alive, shooter_kills = lf_unit(s)->kills;
    int kills1 = w->stats[1].kills, score1 = w->stats[1].score;
    lf_end();
    printf("(player 1 kills %d -> %d) ", kills0, kills1);
    ASSERT(in_air);
    ASSERT(prey_alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(kills0 + 1, kills1);
    ASSERT_EQ_INT(score0 + 10, score1);
    ASSERT_EQ_INT(0, shooter_kills);
}

/* Issue #266. A swing lands scaled by the attacker's attack scale and
 * the victim's armour scale, which mission scripts set with SetAttribute
 * (legacy:178579-178588). A unit nothing set hits as authored. */
TEST(a_hit_is_scaled_by_attack_and_armour) {
    ASSERT_EQ_INT(100, Units_ScaleDamage(100, 100, 100));
    ASSERT_EQ_INT(33, Units_ScaleDamage(100, 300, 100));
    ASSERT_EQ_INT(200, Units_ScaleDamage(200, 100, 100));
    ASSERT_EQ_INT(66, Units_ScaleDamage(200, 300, 100));
    /* Never nothing from something, and nothing stays nothing. */
    ASSERT_EQ_INT(1, Units_ScaleDamage(1, 10000, 1));
    ASSERT_EQ_INT(0, Units_ScaleDamage(200, 100, 0));

    ASSERT_NOT_NULL(lf_world(0, 0));
    static const int attack[3] = { 100, 100, 200 };
    static const int armour[3] = { 100, 300, 300 };
    int taken[3] = { -1, -1, -1 }, born[3] = { 0, 0, 0 }, set[3] = { 0, 0, 0 };
    for (int k = 0; k < 3; k++) {
        int a = lf_spawn(LF_VETERAN, 1, LF_SX, LF_ROW);
        int b = lf_spawn(LF_VETERAN, 2, LF_SX + 24, LF_ROW);
        if (a < 0 || b < 0) break;
        born[k] = Units_GetAttackPercent(a) == 100 && Units_GetArmorPercent(b) == 100;
        set[k] = Units_SetAttackPercent(a, attack[k]) + Units_SetArmorPercent(b, armour[k]);
        taken[k] = lf_blow(a, b);
        Units_DebugRemove(a);
        Units_DebugRemove(b);
    }
    lf_end();
    printf("(a swing took %d, %d at three armour, %d at double attack) ",
           taken[0], taken[1], taken[2]);
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(1, born[k]);
        ASSERT_EQ_INT(2, set[k]);
    }
    ASSERT_EQ_INT(100, taken[0]);
    ASSERT_EQ_INT(taken[0] / 3, taken[1]);
    ASSERT_EQ_INT(taken[0] * 2 / 3, taken[2]);
}

/* A weapon that authors shakemagnitude and shakeduration, and one that
 * authors neither. */
static const char LF_FBI_QUAKE[] =
    "[UNITINFO]\n{\n\tUnitName=FBIQUAKE;\n}\n"
    "[WEAPON1]\n{\n\tname=Quake;\n\ttype=Line of Sight;\n\trange=300;\n"
    "\tshakemagnitude=3;\n\tshakeduration=0.5;\n}\n"
    "[WEAPON2]\n{\n\tname=Blade;\n\ttype=Melee;\n\trange=40;\n}\n";

/* A shot of a weapon that authors a shake shakes the view as it lands,
 * for its shakeduration (legacy:250066, legacy:244990-244999). One that
 * authors none shakes nothing. */
TEST(an_earthquake_shakes_the_view) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = { { "units/fbiquake.fbi", LF_FBI_QUAKE, 100, 0 } };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 1));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    const UnitDef *qd = Units_GetDef(Units_FindDefByName("FBIQUAKE"));
    int weapons = qd ? qd->num_weapons : -1;
    int mag = qd ? qd->weapons[0].shake_magnitude : -1;
    float sec = qd ? qd->weapons[0].shake_duration : -1.0f;
    int none = qd ? qd->weapons[1].shake_magnitude : -1;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(1, loaded);
    ASSERT_EQ_INT(2, weapons);
    ASSERT_EQ_INT(3, mag);
    ASSERT(sec > 0.49f && sec < 0.51f);
    ASSERT_EQ_INT(0, none);

    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_def(LF_BOLT)->weapons[0].shake_magnitude = 3;
    lf_def(LF_BOLT)->weapons[0].shake_duration = sec;
    w->cam_x = LF_TX - 320;
    w->cam_y = LF_ROW - 240;
    ViewShake_SetNoShake(0);
    ViewShake_Reset();
    int plain = lf_spawn(LF_LONGBOW, 1, LF_SX, LF_ROW - 64);
    int quake = lf_spawn(LF_BOLT, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_STURDY, 2, LF_TX, LF_ROW);
    ASSERT(plain >= 0 && quake >= 0 && t >= 0);
    LfShot r0 = lf_fire(plain, t, 300);
    int plain_shook = ViewShake_Active();
    LfShot r1 = lf_fire(quake, t, 300);
    int shook = ViewShake_Active(), frames = 0;
    while (ViewShake_Active() && frames < 600) {
        int32_t dx = 0, dy = 0;
        ViewShake_Step(&dx, &dy);
        frames++;
    }
    int hp = lf_unit(t)->health;
    lf_end();
    ViewShake_Reset();
    printf("(shook for %d frames) ", frames);
    ASSERT(r0.fired && r1.fired);
    ASSERT_EQ_INT(100000 - 80, hp);
    ASSERT_EQ_INT(0, plain_shook);
    ASSERT_EQ_INT(1, shook);
    ASSERT_EQ_INT(30, frames);
}

/* A swordsman that has cut down one foe walks on into reach of the
 * next, 40 px behind, rather than parking a cell short of it: the
 * original tests reach on every step (legacy:246390-246428). */
TEST(a_swordsman_closes_on_the_archer_behind_and_wins) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    lf_swordsman();
    lf_def(LF_TARGET)->max_health = 160;
    int b = Units_Spawn(LF_SWORD, 1, 0, LF_SX, LF_ROW);
    int f[2] = { lf_spawn(LF_TARGET, 2, LF_SX + 260, LF_ROW),
                 lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW) };
    ASSERT(b >= 0 && f[0] >= 0 && f[1] >= 0);
    lf_ticks(2);
    ASSERT(Units_OrderAttack(b, f[0]));
    int hp[2] = { lf_unit(f[0])->health, lf_unit(f[1])->health };
    int hits[2] = { 0, 0 }, t = 0;
    for (; t < 90 * 60; t++) {
        Units_TickEngines();
        int live = 0;
        for (int k = 0; k < 2; k++) {
            const Unit *u = lf_unit(f[k]);
            int now = u->alive == UNIT_ALIVE_ACTIVE ? u->health : 0;
            if (now < hp[k]) hits[k]++;
            hp[k] = now;
            live += now > 0;
        }
        if (!live) break;
    }
    lf_end();
    printf("(%.1f s, %d and %d blows landed) ", t / 60.0, hits[0], hits[1]);
    ASSERT_EQ_INT(0, hp[0]);
    ASSERT_EQ_INT(0, hp[1]);
}

/* An idle swordsman takes on what stands inside its weapon's range, 300
 * px since patch 3, though it sees only 135 (legacy:21113-21118). */
TEST(an_idle_swordsman_looks_as_far_as_its_weapon_reaches) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    lf_swordsman();
    int b = Units_Spawn(LF_SWORD, 1, 0, LF_SX, LF_ROW);
    int far = lf_spawn(LF_TARGET, 2, LF_SX + 330, LF_ROW);
    ASSERT(b >= 0 && far >= 0);
    lf_ticks(60);
    int far_target = lf_unit(b)->target;
    int near = lf_spawn(LF_TARGET, 2, LF_SX + 250, LF_ROW + 40);
    ASSERT(near >= 0);
    lf_ticks(60);
    int near_target = lf_unit(b)->target;
    lf_end();
    printf("(at 330 px target %d, at 253 px target %d of %d) ", far_target,
           near_target, near);
    ASSERT_EQ_INT(-1, far_target);
    ASSERT_EQ_INT(near, near_target);
}

/* An archer drawing at a foe with a second beside it, the foe killed
 * kill_at ticks in: the draw's tick, the last tick one of its arrows
 * flew, and its reload and target 150 ticks after the draw. */
static int lf_lost_draw(int kill_at, int *draw, int *shot, int *cd, int *next) {
    *draw = *shot = *cd = *next = -1;
    if (!lf_world(0, 0) || lf_drawing(LF_ARCHER) != 0) return -1;
    lf_def(LF_ARCHER)->weapons[0].reload_ticks = 240;
    int a = Units_Spawn(LF_ARCHER, 1, 0, LF_SX, LF_ROW);
    int foe = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
    int other = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW + 120);
    if (a < 0 || foe < 0 || other < 0) return -1;
    lf_ticks(2);
    if (!Units_OrderAttack(a, foe)) return -1;
    int prev = 0;
    for (int t = 0; t < 600; t++) {
        Units_TickEngines();
        int now = lf_unit(a)->weapon_state[0].cooldown_ticks;
        if (*draw < 0 && now > prev + 1) *draw = t;
        prev = now;
        if (*draw >= 0 && kill_at > 0 && t == *draw + kill_at) Units_ScriptKill(foe);
        int n = 0;
        const Projectile *p = Units_GetProjectiles(&n);
        for (int i = 0; i < n; i++) if (p[i].alive && p[i].shooter == a) *shot = t;
        if (*draw >= 0 && t == *draw + 150) {
            *cd = now;
            *next = lf_unit(a)->target;
            break;
        }
    }
    lf_end();
    return other;
}

/* A target that dies during the draw takes the arrow with it and the
 * reload stays spent (legacy:233924-233940). The archer takes the other
 * foe at once, and no arrow flies at it before the reload is over. */
TEST(a_drawn_arrow_is_lost_when_its_target_dies) {
    int draw = -1, shot = -1, cd = -1, next = -1;
    int other = lf_lost_draw(15, &draw, &shot, &cd, &next);
    printf("(draw at %d, arrow at %d, reload left %d, then on %d) ", draw, shot, cd, next);
    ASSERT(other >= 0);
    ASSERT(draw >= 0);
    ASSERT_EQ_INT(-1, shot);
    ASSERT(cd > 0);
    ASSERT_EQ_INT(other, next);
}

/* A caster of veteran level `level` with `mana` drawing a spell of 50 at
 * a target, killed kill_at ticks into the draw when kill_at > 0. Its mana
 * at the draw and 150 ticks on, -1 when it never drew. */
static int lf_cast_ex(int level, float mana, int kill_at, float *at_draw, float *later) {
    *at_draw = *later = -1.0f;
    if (!lf_world(0, 0) || lf_drawing(LF_FIREBALL) != 0) return -1;
    UnitDef *d = lf_def(LF_FIREBALL);
    d->max_mana = 200;
    d->kill_xp_value = 10;
    d->weapons[0].mana_per_shot = 50;
    int c = lf_spawn(LF_FIREBALL, 1, LF_SX, LF_ROW);
    int t = lf_spawn(LF_TARGET, 2, LF_SX + 160, LF_ROW);
    if (c < 0 || t < 0) return -1;
    Units_DebugSetVeteranLevel(c, level);
    lf_ticks(2);
    Units_DebugSetMana(c, mana);
    if (!Units_OrderAttack(c, t)) return -1;
    int prev = 0, draw = -1;
    for (int i = 0; i < 600; i++) {
        Units_TickEngines();
        const Unit *u = lf_unit(c);
        int now = u->weapon_state[0].cooldown_ticks;
        if (draw < 0 && now > prev + 1) {
            draw = i;
            *at_draw = u->mana;
        }
        prev = now;
        if (draw >= 0 && kill_at > 0 && i == draw + kill_at) Units_ScriptKill(t);
        if (draw >= 0 && i == draw + 150) {
            *later = u->mana;
            break;
        }
    }
    lf_end();
    return draw;
}

static int lf_cast(int kill_at, float *at_draw, float *later) {
    return lf_cast_ex(0, 200.0f, kill_at, at_draw, later);
}

/* A caster pays for a drawn spell when it leaves, not when the draw
 * starts (legacy:249341-249342, legacy:249460-249461), so one whose
 * target dies during the cast keeps its mana. A veteran pays manapershot
 * over its veteran multiplier (legacy:250539-250547), half at level 10. */
TEST(a_caster_pays_for_a_spell_as_it_leaves) {
    float at_draw = 0, later = 0, lost_at_draw = 0, lost_later = 0;
    int draw = lf_cast(0, &at_draw, &later);
    int lost = lf_cast(10, &lost_at_draw, &lost_later);
    printf("(mana 200: %.0f at the draw, %.0f after the cast, %.0f after a lost one) ",
           at_draw, later, lost_later);
    ASSERT(draw >= 0 && lost >= 0);
    ASSERT(at_draw >= 199.0f);
    ASSERT(later < 199.0f);
    ASSERT(lost_at_draw >= 199.0f);
    ASSERT(lost_later >= 199.0f);

    float d10 = 0, l10 = 0, d0 = 0, l0 = 0;
    ASSERT(lf_cast_ex(10, 200.0f, 0, &d10, &l10) >= 0);
    printf("(after a cast at level 10: %.2f) ", l10);
    ASSERT(l10 - later > 24.99f && l10 - later < 25.01f);
    /* With 30 mana a spell of 50 is too dear for a recruit, not at
     * level 10. */
    (void)lf_cast_ex(0, 30.0f, 0, &d0, &l0);
    ASSERT(lf_cast_ex(10, 30.0f, 0, &d10, &l10) >= 0);
    printf("(30 mana left: %.2f a recruit, %.2f at level 10) ", l0, l10);
    ASSERT(l0 > 29.99f);
    ASSERT(l10 > 4.99f && l10 < 5.01f);
}

/* A storm blasts its aim point 20 of the original's ticks after each
 * drop, one every 30/particlespersecond whole ticks: Fire Storm's 5 a
 * second over 3 s is 16 blasts 12 ticks apart, 8 a second over 2 s is 21
 * 6 apart (legacy:248570-248578, legacy:248618-248651). A unit beyond
 * the aim point's reach takes none, whatever drop falls near it. */
TEST(a_storm_blasts_its_aim_point_after_each_drop) {
    const int rate[2] = { 5, 8 }, ticks[2] = { 180, 120 };
    const int want[2] = { 16, 21 }, apart[2] = { 12, 6 };
    for (int k = 0; k < 2; k++) {
        ASSERT_NOT_NULL(lf_world(0, 0));
        UnitWeapon *wp = &lf_def(LF_SPELL)->weapons[0];
        wp->remote_kind = 2;
        wp->velocity_pps = 1500;
        wp->damage = 300;
        wp->area_of_effect = 200;
        wp->edge_effectiveness = 1.0f;
        wp->buildup_ticks = 6;
        wp->rain_per_second = rate[k];
        wp->rain_ticks = ticks[k];
        lf_def(LF_TARGET)->max_health = 9000;
        int c = lf_spawn(LF_SPELL, 1, LF_SX, LF_ROW);
        int t = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW);
        int far = lf_spawn(LF_TARGET, 2, LF_SX + 300, LF_ROW + 150);
        ASSERT(c >= 0 && t >= 0 && far >= 0);
        lf_ticks(2);
        ASSERT_EQ_INT(1, Units_DebugFireGround(c, 0, LF_SX + 300, LF_ROW));
        int hp = lf_unit(t)->health, far_hp = lf_unit(far)->health;
        int hits = 0, first = -1, last = -1, even = 1;
        for (int i = 1; i <= 400; i++) {
            Units_TickEngines();
            int now = lf_unit(t)->health;
            if (now == hp) continue;
            if (hp - now != 300 || (last >= 0 && i - last != apart[k])) even = 0;
            if (first < 0) first = i;
            last = i;
            hits++;
            hp = now;
        }
        int far_now = lf_unit(far)->health;
        lf_end();
        printf("(%d blasts, ticks %d to %d) ", hits, first, last);
        ASSERT_EQ_INT(want[k], hits);
        ASSERT(even);
        /* The original's 20 ticks and the tick it is seen, no buildup. */
        ASSERT_EQ_INT(40 + 1, first);
        ASSERT_EQ_INT(far_hp, far_now);
    }
}

/* A blow the target steps out of before it lands strikes nothing, and
 * the swordsman swings again when it catches up rather than landing a
 * held blow on contact (legacy:246456-246468). */
TEST(a_blow_the_target_steps_out_of_is_spent) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    ASSERT_EQ_INT(0, lf_drawing(LF_SWORD));
    lf_swordsman();
    /* A knight's pace, twice the swordsman's. */
    UnitDef *kd = lf_def(LF_TARGET);
    kd->max_velocity = 2.4f;
    kd->acceleration = 0.6f;
    kd->brake_rate = 1.2f;
    int s = lf_spawn(LF_SWORD, 1, LF_SX - 24, LF_ROW);
    int k = lf_spawn(LF_TARGET, 2, LF_SX + 24, LF_ROW);
    ASSERT(s >= 0 && k >= 0);
    lf_ticks(2);
    ASSERT(Units_OrderAttack(s, k));
    int draw = -1, hp0 = -1, hp_at_release = -1, contact = -1, struck = -1, prev = 0;
    int32_t gap = -1;
    for (int t = 0; t < 900 && struck < 0; t++) {
        Units_TickEngines();
        const Unit *su = lf_unit(s), *ku = lf_unit(k);
        int now = su->weapon_state[0].cooldown_ticks;
        if (draw < 0 && now > prev + 1) {
            draw = t;
            hp0 = ku->health;
            Units_OrderMove(k, LF_SX + 150, LF_ROW);
        }
        prev = now;
        if (draw < 0) continue;
        if (t == draw + 45) {
            hp_at_release = ku->health;
            gap = ku->world_x - su->world_x;
        }
        if (t > draw + 45 && contact < 0 && ku->velocity == 0 &&
            su->anim_state == UNIT_ANIM_ATTACKING)
            contact = t;
        if (t > draw + 45 && ku->health < hp0) struck = t;
    }
    lf_end();
    printf("(%d px off at the release, hp %d of %d, in reach again at %d, struck at %d) ",
           gap, hp_at_release, hp0, contact, struck);
    ASSERT(draw >= 0);
    ASSERT_EQ_INT(hp0, hp_at_release);
    ASSERT(contact > 0 && struck > 0);
    ASSERT(struck - contact >= 20);
}

/* Issue #107. A wall carries the flag that keeps a unit out of every
 * target scan (legacy:39435-39437, legacy:233996), so nothing picks one
 * on its own, yet an order to attack one is carried out (legacy:12363). */
TEST(a_wall_is_never_picked_but_falls_when_ordered) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    lf_swordsman();
    ASSERT_EQ_INT(1, lf_def(LF_WALL)->is_feature);
    /* The foe inside the sword's sight and the wall closer still, so a
     * scan that took walls would take this one. */
    int s = Units_Spawn(LF_SWORD, 1, 0, LF_SX, LF_ROW);
    int wall = lf_spawn(LF_WALL, 2, LF_SX + 48, LF_ROW + 48);
    int foe = lf_spawn(LF_TARGET, 2, LF_SX + 105, LF_ROW);
    ASSERT(s >= 0 && wall >= 0 && foe >= 0);
    int wall_hp = lf_unit(wall)->health, picked = -1, other = 0;
    for (int t = 0; t < 180; t++) {
        Units_TickEngines();
        int now = lf_unit(s)->target;
        if (now >= 0 && now != foe) other = 1;
        if (now >= 0) picked = now;
    }
    int hp_unordered = lf_unit(wall)->health;
    ASSERT(Units_OrderAttack(s, wall));
    int t = 0;
    for (; t < 900 && lf_unit(wall)->health >= wall_hp; t++) Units_TickEngines();
    int hp_ordered = lf_unit(wall)->health, held = lf_unit(s)->target;
    lf_end();
    printf("(wall hit %d ticks after the order) ", t);
    ASSERT_EQ_INT(0, other);
    ASSERT_EQ_INT(foe, picked);
    ASSERT_EQ_INT(wall_hp, hp_unordered);
    ASSERT(hp_ordered < wall_hp);
    ASSERT_EQ_INT(wall, held);
}

/* A blade reaches a walker it touches however far apart the centres
 * sit (M-005): two and three cells square, straight, diagonal, and one
 * the swordsman walks up to and finds on its own. One with a friend
 * standing between it and the foe walks round the friend to strike. */
TEST(swordsman_strikes_an_enemy_standing_beside_it) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_swordsman()->weapons[0].reload_ticks = 30;
    w->moveinfo.count = 2;
    strncpy(w->moveinfo.classes[1].name, "TESTLARGE", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[1].footprint_x = 3;
    w->moveinfo.classes[1].footprint_z = 3;
    w->moveinfo.classes[1].max_slope = 255;
    UnitDef *bd = lf_def(LF_BROAD);
    strncpy(bd->movement_class, "TESTLARGE", sizeof(bd->movement_class) - 1);
    static const int foes[5] = { LF_TARGET, LF_BROAD, LF_TARGET, LF_BROAD, LF_BROAD };
    static const int offs[5][2] = { {128, 0}, {128, 0}, {96, 96}, {96, 96}, {72, 24} };
    int hurt[5], held[5], ticks[5], apart[5];
    for (int f = 0; f < 5; f++) {
        hurt[f] = held[f] = ticks[f] = apart[f] = -1;
        int32_t sy = 300 + f * 500;
        int s = Units_Spawn(LF_SWORD, 1, 0, LF_SX, sy);
        int foe = lf_spawn(foes[f], 2, LF_SX + offs[f][0], sy + offs[f][1]);
        if (s < 0 || foe < 0) continue;
        int hp0 = lf_unit(foe)->health;
        if (f < 4) Units_OrderAttack(s, foe);
        int t = 0;
        for (; t < 900 && lf_unit(foe)->health >= hp0; t++) Units_TickEngines();
        const Unit *su = lf_unit(s), *fu = lf_unit(foe);
        int64_t gx = (int64_t)fu->world_x - su->world_x, gy = (int64_t)fu->world_y - su->world_y;
        hurt[f] = fu->health < hp0;
        held[f] = su->target == foe;
        ticks[f] = t;
        apart[f] = (int)sqrt((double)(gx * gx + gy * gy));
        Units_DebugRemove(s);
        Units_DebugRemove(foe);
    }
    /* A friend stands against the foe's west side, the blade behind it. */
    int round_t = -1;
    {
        int32_t sy = 300 + 5 * 500;
        int foe = lf_spawn(LF_TARGET, 2, LF_SX + 64, sy);
        int friend_h = lf_spawn(LF_TARGET, 1, LF_SX + 32, sy);
        int s = Units_Spawn(LF_SWORD, 1, 0, LF_SX, sy);
        if (foe >= 0 && friend_h >= 0 && s >= 0) {
            int hp0 = lf_unit(foe)->health;
            Units_OrderAttack(s, foe);
            int t = 0;
            for (; t < 900 && lf_unit(foe)->health >= hp0; t++) Units_TickEngines();
            if (lf_unit(foe)->health < hp0) round_t = t;
        }
    }
    lf_end();
    printf("[round a friend: %d ticks] ", round_t);
    /* It walks round at once, not after the stall ladder's 240 ticks. */
    ASSERT(round_t >= 0 && round_t < 200);
    for (int f = 0; f < 5; f++) {
        printf("[%s%s: %d ticks, %d px apart] ", foes[f] == LF_BROAD ? "3x3" : "2x2",
               f < 4 ? "" : " unordered", ticks[f], apart[f]);
    }
    for (int f = 0; f < 5; f++) {
        ASSERT_EQ_INT(1, hurt[f]);
        /* The blow is the swordsman's own. */
        ASSERT_EQ_INT(1, held[f]);
        /* A larger foe is struck from touching, past what a centre
         * measure of 40 px would let the blade reach. */
        if (foes[f] == LF_BROAD) ASSERT(apart[f] > 40);
    }
}

/* A catapult that picked a landed flyer drops it once it takes off: its
 * shot cannot hit a flyer (noairweapon, legacy:249578-249586), and only
 * an attack order used to recheck. */
TEST(noair_weapon_drops_a_flyer_that_takes_off) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    lf_def(LF_SIEGE)->weapons[0].no_air_weapon = 1;
    int pult = Units_Spawn(LF_SIEGE, 1, 0, LF_SX, LF_ROW);
    int drag = lf_spawn(LF_HAWK, 2, LF_SX + 110, LF_ROW);
    ASSERT(pult >= 0 && drag >= 0);
    int picked = 0;
    for (int t = 0; t < 600 && !picked; t++) {
        Units_TickEngines();
        picked = lf_unit(pult)->target == drag;
    }
    int landed = !lf_unit(drag)->flying;
    ASSERT(Units_OrderMove(drag, lf_unit(drag)->world_x + 40, lf_unit(drag)->world_y));
    int flew = 0;
    for (int t = 0; t < 120 && !flew; t++) {
        Units_TickEngines();
        flew = lf_unit(drag)->flying;
    }
    lf_ticks(2);
    const Unit *pu = lf_unit(pult), *du = lf_unit(drag);
    int64_t dx = (int64_t)du->world_x - pu->world_x, dy = (int64_t)du->world_y - pu->world_y;
    int up = du->flying, near = dx * dx + dy * dy <= 160 * 160, held = pu->target == drag;
    lf_end();
    ASSERT(picked);
    ASSERT(landed);
    ASSERT(flew);
    /* Still up and still in the catapult's sight, so only the air rule
     * can have dropped it. */
    ASSERT(up);
    ASSERT(near);
    ASSERT_EQ_INT(0, held);
}

/* D-026: a flyer holds fire on the ground and for its first 8 px of
 * climb, where a shot as it lifted off would start under its feet, and
 * each weapon's first shot leaves well short of its cruise height, as the
 * original's does (legacy:24543, legacy:25797). */
TEST(a_climbing_flyer_holds_fire_for_its_first_8_px) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *fd = lf_def(LF_HAWK);
    fd->weapons[0] = Units_GetDef(LF_ARCHER)->weapons[0];
    fd->weapons[1] = Units_GetDef(LF_BOLT)->weapons[0];
    fd->num_weapons = 2;
    int h[2], k[2];
    for (int i = 0; i < 2; i++) {
        h[i] = lf_spawn(LF_HAWK, 1, LF_SX - 80 + i * 160, LF_ROW + 100);
        k[i] = lf_spawn(LF_STURDY, 2, LF_SX - 80 + i * 160, LF_ROW - 100);
        ASSERT(h[i] >= 0 && k[i] >= 0);
    }
    lf_ticks(4);
    for (int i = 0; i < 2; i++) {
        ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(h[i], i));
        ASSERT(Units_OrderAttack(h[i], k[i]));
    }
    int first[2] = { -1, -1 }, slot[2] = { -1, -1 }, prev[2] = { 0, 0 };
    float alt[2] = { -1.0f, -1.0f };
    for (int t = 0; t < 900 && (first[0] < 0 || first[1] < 0); t++) {
        Units_TickEngines();
        for (int i = 0; i < 2; i++) {
            const Unit *u = lf_unit(h[i]);
            int now = u->weapon_state[i].cooldown_ticks;
            if (first[i] < 0 && now > prev[i]) {
                first[i] = t;
                slot[i] = u->weapon_slot;
                alt[i] = u->flying ? u->flight_alt : -1.0f;
            }
            prev[i] = now;
        }
    }
    lf_end();
    printf("(first shots at %d and %d, from %.0f and %.0f px up) ",
           first[0], first[1], alt[0], alt[1]);
    for (int i = 0; i < 2; i++) {
        ASSERT(first[i] >= 0);
        ASSERT_EQ_INT(i, slot[i]);
        ASSERT(alt[i] >= 8.0f && alt[i] < 100.0f);
    }
}

/* Destroying a frame that is still being built earns the killer and
 * its player nothing: no rank, no tally, no kill and no score. A
 * finished kill still does (legacy:227307-227326). */
TEST(an_unfinished_kill_earns_nothing) {
    GameWorld *w = lf_world(0, 0);
    ASSERT_NOT_NULL(w);
    lf_def(LF_TARGET)->kill_xp_value = 10;
    int frame = lf_spawn(LF_TARGET, 1, LF_TX, LF_ROW);
    int killer = lf_spawn(LF_BOLT, 2, LF_SX, LF_ROW);
    ASSERT(frame >= 0 && killer >= 0);
    ((Unit *)lf_unit(frame))->under_construction = 1;
    Units_SetHealthPercent(frame, 1);
    int kills0 = w->stats[2].kills, score0 = w->stats[2].score;
    LfShot r = lf_fire(killer, frame, 300);
    int frame_alive = lf_unit(frame)->alive, unfinished = lf_unit(frame)->under_construction;
    int k_kills = lf_unit(killer)->kills, k_xp = lf_unit(killer)->experience_pts;
    int kills1 = w->stats[2].kills, score1 = w->stats[2].score;
    /* The same killer finishing a built unit is credited. */
    int prey = lf_spawn(LF_TARGET, 1, LF_TX, LF_ROW + 32);
    ASSERT(prey >= 0);
    Units_SetHealthPercent(prey, 1);
    LfShot r2 = lf_fire(killer, prey, 300);
    int prey_alive = lf_unit(prey)->alive, killer_alive = lf_unit(killer)->alive;
    int k_kills2 = lf_unit(killer)->kills, k_xp2 = lf_unit(killer)->experience_pts;
    int kills2 = w->stats[2].kills, score2 = w->stats[2].score;
    lf_end();
    ASSERT(r.fired && r2.fired);
    ASSERT(frame_alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(1, unfinished);
    ASSERT_EQ_INT(0, k_kills);
    ASSERT_EQ_INT(0, k_xp);
    ASSERT_EQ_INT(kills0, kills1);
    ASSERT_EQ_INT(score0, score1);
    ASSERT(prey_alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, killer_alive);
    ASSERT_EQ_INT(1, k_kills2);
    ASSERT(k_xp2 > 0);
    ASSERT_EQ_INT(kills0 + 1, kills2);
    ASSERT_EQ_INT(score0 + 10, score2);
}

/* A monarch ordered onto a keep far out of its sight walks to it and
 * strikes it with a weapon that reaches only 40 px: reach to a building
 * is measured to its footprint, not its centre (legacy:235291). */
TEST(monarch_attacks_large_structure) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    lf_def(LF_KING)->weapons[0].range = 40;
    lf_def(LF_KING)->weapons[0].reload_ticks = 60;
    int king = lf_spawn(LF_KING, 1, LF_SX - 400, LF_ROW);
    int keep = lf_spawn(LF_KEEP, 2, LF_SX + 500, LF_ROW);
    ASSERT(king >= 0 && keep >= 0);
    lf_fog(w);
    int seen = Units_IsVisibleToLocalPlayer(lf_unit(keep));
    Units_CommandAttackUnit(king, keep);
    int hp0 = lf_unit(keep)->health, t = 0;
    for (; t < 3000 && lf_unit(keep)->health >= hp0; t++) {
        if (t % 30 == 0) lf_fog(w);
        Units_TickEngines();
    }
    const Unit *ku = lf_unit(king), *pu = lf_unit(keep);
    int hurt = pu->health < hp0, held = ku->target == keep;
    int apart = pu->world_x > ku->world_x ? pu->world_x - ku->world_x
                                          : ku->world_x - pu->world_x;
    lf_end();
    printf("(keep struck after %d ticks, %d px from its centre) ", t, apart);
    ASSERT_EQ_INT(0, seen);
    ASSERT(hurt);
    ASSERT(held);
    /* Further from the centre than its 40 px, so only the footprint
     * measure lets it strike. */
    ASSERT(apart > 40);
}

/* A tower's turret piece faces what it shoots, at a unit or at the
 * ground, the way the shipped tower scripts turn it (heading less half
 * a turn). Returns the error in radians, 9 when it never aimed. */
static float lf_turret_error(int dir_x, int dir_y, int ground) {
    static const char *const names[] = { "AimWeapon" };
    static const uint32_t offsets[] = { 0 };
    static const char *const pieces[] = { "turret" };
    if (!lf_world(0, 0)) return 9.0f;
    if (Units_DebugSetDefScript(LF_TOWER, LF_AIM_TURN_SCRIPT,
                                (int)(sizeof LF_AIM_TURN_SCRIPT / 4), names, offsets, 1) != 0 ||
        Units_DebugSetDefScriptPieces(LF_TOWER, pieces, 1) != 0) return 9.0f;
    /* A model of the one piece, for the heading it shows. */
    UnitMesh *m = (UnitMesh *)tak_calloc(1, sizeof(UnitMesh));
    if (!m) return 9.0f;
    m->node_count = 1;
    m->nodes[0].parent = -1;
    strncpy(m->nodes[0].name, "turret", sizeof m->nodes[0].name - 1);
    lf_def(LF_TOWER)->mesh_per_color[0] = m;
    int tw = Units_Spawn(LF_TOWER, 1, 0, LF_TX, LF_ROW);
    int32_t gx = LF_TX + dir_x * 250, gy = LF_ROW + dir_y * 250;
    int prey = ground ? -1 : lf_spawn(LF_POST, 2, gx, gy);
    if (tw < 0 || (!ground && prey < 0)) return 9.0f;
    if (ground && !Units_OrderAttackGround(tw, gx, gy)) return 9.0f;
    float want = atan2f((float)(gx - LF_TX), -(float)(gy - LF_ROW));
    float got = 0.0f, err = 9.0f;
    int acquired = ground, fired = 0;
    /* The shot leaves once the script has turned the piece and said so. */
    for (int i = 0; i < 1800 && !fired; i++) {
        Units_TickEngines();
        if (!ground && lf_unit(tw)->target == prey) acquired = 1;
        fired = lf_unit(tw)->weapon_state[0].cooldown_ticks > 0;
    }
    /* Still on it a second later, not sweeping past. */
    lf_ticks(60);
    if (acquired && fired && Units_DebugPieceWorldHeading(tw, "turret", &got))
        err = remainderf(got - want, 6.2831853f);
    lf_end();
    return err;
}

TEST(tower_aim_faces_target) {
    static const int dirs[5][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 },
                                    { 1, 0, 1 }, { 0, -1, 1 } };
    static const char *const what[5] = { "east", "west", "south", "ground east",
                                         "ground north" };
    float err[5];
    for (int k = 0; k < 5; k++) {
        err[k] = lf_turret_error(dirs[k][0], dirs[k][1], dirs[k][2]);
        printf("[%s %.0f deg off] ", what[k], err[k] * 57.2957795f);
    }
    /* Thirty degrees of slack. Facing away would land near 180. */
    for (int k = 0; k < 5; k++) ASSERT(err[k] < 0.52f && err[k] > -0.52f);
}

/* ── heals, sight, shot art and unit sets, from the screen suite (#545) ── */

/* How long a def takes to mend from nothing, buildtime/healtime seconds,
 * worked out from the two keys so the case pins the formula. */
static int lf_heal_full_ticks(const UnitDef *d) {
    return (int)((d->buildtime / d->heal_time) * 60.0f + 0.5f);
}

static void lf_heal_def(int def, int hp, float buildtime, float healtime) {
    UnitDef *d = lf_def(def);
    d->max_health = hp;
    d->buildtime = buildtime;
    d->heal_time = healtime;
}

static int lf_hp(int h) { return lf_unit(h)->health; }
static void lf_set_hp(int h, int hp) { ((Unit *)lf_unit(h))->health = hp; }   /* test-only */

/* The monarch's keys as its file gives them. */
static const char LF_FBI_MEND[] =
    "[UNITINFO]\n{\n\tUnitName=FBIMEND;\n\tbuildtime=10;\n\thealtime=0.041666667;\n}\n";

/* Free self repair (legacy:236281-236286): any unit mends healtime/buildtime
 * of its whole a second, every sixteenth tick, never past its maximum, and
 * nothing with no healtime or while it is a frame. */
TEST(a_damaged_monarch_heals_itself_in_four_minutes) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = {
        { "units/fbimend.fbi", LF_FBI_MEND, 100, 0 },
        { "units/fbinone.fbi", LF_FBI_NONE, 100, 0 },
    };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 2));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    const UnitDef *md = Units_GetDef(Units_FindDefByName("FBIMEND"));
    const UnitDef *nd = Units_GetDef(Units_FindDefByName("FBINONE"));
    int mend_ticks = md && md->heal_time > 0.0f ? lf_heal_full_ticks(md) : -1;
    float none_heal = nd ? nd->heal_time : -1.0f;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(2, loaded);
    ASSERT_EQ_INT(240 * 60, mend_ticks);
    ASSERT(none_heal == 0.0f);

    ASSERT_NOT_NULL(lf_world(0, 0));
    /* The shipped monarch's, swordsman's, wall's and ARANULL's numbers. */
    lf_heal_def(LF_KING, 16000, 10.0f, 0.041666667f);
    lf_heal_def(LF_SWORD, 2500, 99.0f, 0.4125f);
    lf_heal_def(LF_WALL, 4000, 65.0f, 0.416666667f);
    lf_heal_def(LF_TARGET, 1000, 10.0f, 0.0f);
    int full = lf_heal_full_ticks(lf_def(LF_KING));
    int sword_full = lf_heal_full_ticks(lf_def(LF_SWORD));
    int wall_full = lf_heal_full_ticks(lf_def(LF_WALL));
    int k = lf_spawn(LF_KING, 1, LF_SX, LF_ROW);
    int s = lf_spawn(LF_SWORD, 1, LF_SX + 200, LF_ROW);
    int wl = lf_spawn(LF_WALL, 1, LF_SX + 400, LF_ROW);
    int none = lf_spawn(LF_TARGET, 1, LF_SX + 600, LF_ROW);
    int whole = lf_spawn(LF_SWORD, 1, LF_SX + 200, LF_ROW + 300);
    int frame = lf_spawn(LF_SWORD, 1, LF_SX + 400, LF_ROW + 300);
    ASSERT(k >= 0 && s >= 0 && wl >= 0 && none >= 0 && whole >= 0 && frame >= 0);
    int k_max = lf_unit(k)->max_health, s_max = lf_unit(s)->max_health;
    int w_max = lf_unit(wl)->max_health;
    lf_set_hp(k, 1);
    lf_set_hp(s, 1);
    lf_set_hp(wl, 1);
    lf_set_hp(none, 500);
    ((Unit *)lf_unit(frame))->under_construction = 1;   /* test-only */
    lf_set_hp(frame, 1);
    int frame_uc = -1, frame_hp = -1, whole_hp = -1, topped = -1, half = -1, k_short = -1;
    int w_short = -1, s_at_w_short = -1, w_whole = -1, s_at_w_whole = -1;
    for (int t = 1; t <= full + 16; t++) {
        Units_TickEngines();
        /* Inside an abandoned frame's grace, so nothing decays either. */
        if (t == 300) {
            frame_uc = lf_unit(frame)->under_construction;
            frame_hp = lf_hp(frame);
            Units_DebugRemove(frame);
        }
        /* Whole stays whole, and one short with two heals of more than
         * a hit point due drops the surplus. */
        if (t == 600) {
            whole_hp = lf_hp(whole);
            lf_set_hp(whole, s_max - 1);
        }
        if (t == 632) topped = lf_hp(whole);
        if (t == full / 2) half = lf_hp(k);
        if (t == wall_full - 16) { w_short = lf_hp(wl); s_at_w_short = lf_hp(s); }
        if (t == wall_full + 16) { w_whole = lf_hp(wl); s_at_w_whole = lf_hp(s); }
        if (t == full - 400) k_short = lf_hp(k);
    }
    int k_whole = lf_hp(k), s_whole = lf_hp(s), none_hp = lf_hp(none);
    lf_end();
    printf("(monarch %d at half time, %d of %d 400 ticks short; wall whole at %d) ",
           half, k_short, k_max, wall_full);
    ASSERT_EQ_INT(240 * 60, full);
    ASSERT_EQ_INT(240 * 60, sword_full);
    ASSERT_EQ_INT(156 * 60, wall_full);
    /* A flat rate, pinned from both sides. */
    ASSERT(abs(half - k_max / 2) <= 8);
    ASSERT(k_short < k_max);
    ASSERT_EQ_INT(k_max, k_whole);
    /* The period is each def's own. */
    ASSERT(w_short < w_max);
    ASSERT(s_at_w_short < s_max);
    ASSERT_EQ_INT(w_max, w_whole);
    ASSERT(s_at_w_whole < s_max);
    ASSERT_EQ_INT(s_max, s_whole);
    ASSERT_EQ_INT(500, none_hp);
    ASSERT_EQ_INT(s_max, whole_hp);
    ASSERT_EQ_INT(s_max, topped);
    ASSERT_EQ_INT(1, frame_uc);
    ASSERT_EQ_INT(1, frame_hp);
}

/* Whether `hunter` holds a target of `player`. */
static int lf_hunts(int hunter, int player) {
    const Unit *u = lf_unit(hunter);
    const Unit *t = u ? lf_unit(u->target) : NULL;
    return t && t->player_id == player;
}

/* A closed slot's units, as the campaign's third to eighth armies, pick
 * targets through their side's sight, which the battle refreshes
 * (legacy:20511-20545). Line of Sight off fills it (legacy:167211-167219). */
TEST(idle_units_of_a_closed_slot_see_their_foes) {
    GameWorld *w = lf_world(1, 1);
    ASSERT_NOT_NULL(w);
    w->cfg.players[2].kind = TAK_SLOT_CLOSED;
    lf_swordsman();
    const size_t cells = (size_t)w->fog_w * (size_t)w->fog_h;
    int foe = lf_spawn(LF_TARGET, 2, LF_SX, LF_ROW);
    int third = lf_spawn(LF_SWORD, 3, LF_SX + 56, LF_ROW);
    ASSERT(foe >= 0 && third >= 0);
    Units_DebugSetAggro(third, UNIT_AGGRO_OFFENSIVE);
    int owns = (Units_PlayersWithUnits() & (1u << 3)) != 0;
    /* Its side kept blind with Line of Sight on: the search reads the
     * sight map, so it takes nothing. */
    int blind = 0;
    for (int i = 0; i < 120 && !blind; i++) {
        memset(w->fog_layers[3], TAK_FOG_UNEXPLORED, cells);
        InGame_DebugRunSimTicks(1);
        blind = lf_hunts(third, 2);
    }
    int took = 0;
    for (int i = 0; i < 240 && !took; i++) {
        InGame_DebugRunSimTicks(1);
        took = lf_hunts(third, 2);
    }
    /* A second pair on its own ground, the side still kept blind. */
    int prey = lf_spawn(LF_TARGET, 2, LF_SX, LF_ROW + 800);
    int hunter = lf_spawn(LF_SWORD, 3, LF_SX + 56, LF_ROW + 800);
    ASSERT(prey >= 0 && hunter >= 0);
    Units_DebugSetAggro(hunter, UNIT_AGGRO_OFFENSIVE);
    w->cfg.line_of_sight = 0;
    int off = 0;
    for (int i = 0; i < 240 && !off; i++) {
        memset(w->fog_layers[3], TAK_FOG_UNEXPLORED, cells);
        InGame_DebugRunSimTicks(1);
        off = lf_unit(hunter)->target == prey;
    }
    lf_end();
    ASSERT(owns);
    ASSERT_EQ_INT(0, blind);
    ASSERT(took);
    ASSERT(off);
}

/* Where `u` is drawn, lifted by the ground under it and its flight. */
static int32_t lf_drawn_y(const GameWorld *w, const Unit *u) {
    float h = (float)Terrain_SampleHeight(w, u->world_x, u->world_y) + u->flight_alt;
    return u->world_y - (int32_t)(h * Units_GetTanTilt());
}

/* With Line of Sight off the one draw gate reads the explored map
 * (legacy:206877-206884) and the pick list is the draw list
 * (legacy:237319-237321). With it on it reads sight (legacy:206887-206892). */
TEST(los_off_draws_what_stands_on_explored_ground) {
    GameWorld *w = lf_world(0, 1);
    ASSERT_NOT_NULL(w);
    memset(w->fog_layers[1], TAK_FOG_UNEXPLORED, (size_t)w->fog_w * (size_t)w->fog_h);
    Fog_Update(w, 1);
    const int32_t ax = LF_SX, ay = LF_ROW, bx = LF_SX + 1200, by = LF_ROW + 800;
    int fresh = Fog_StateAt(w, ax, ay) == TAK_FOG_UNEXPLORED &&
                Fog_StateAt(w, bx, by) == TAK_FOG_UNEXPLORED;
    /* A scout sees the first spot and falls there. */
    int scout = lf_spawn(LF_SPOTTER, 1, ax, ay);
    ASSERT(scout >= 0);
    Fog_Update(w, 1);
    int lit = Fog_StateAt(w, ax, ay);
    ASSERT_EQ_INT(1, Units_ScriptKill(scout));
    Fog_Update(w, 1);
    int was_seen = Fog_StateAt(w, ax, ay), never = Fog_StateAt(w, bx, by);
    int fa = lf_spawn(LF_TARGET, 2, ax, ay), fb = lf_spawn(LF_TARGET, 2, bx, by);
    ASSERT(fa >= 0 && fb >= 0);
    int drawn_a = Units_IsVisibleToLocalPlayer(lf_unit(fa));
    int drawn_b = Units_IsVisibleToLocalPlayer(lf_unit(fb));
    int pick_a = Units_PickAt(ax, lf_drawn_y(w, lf_unit(fa)), 8);
    int pick_b = Units_PickAt(bx, lf_drawn_y(w, lf_unit(fb)), 8);
    w->cfg.line_of_sight = 1;
    int on_a = Units_IsVisibleToLocalPlayer(lf_unit(fa));
    int on_b = Units_IsVisibleToLocalPlayer(lf_unit(fb));
    lf_end();
    ASSERT(fresh);
    ASSERT_EQ_INT(TAK_FOG_VISIBLE, lit);
    ASSERT_EQ_INT(TAK_FOG_EXPLORED, was_seen);
    ASSERT_EQ_INT(TAK_FOG_UNEXPLORED, never);
    ASSERT_EQ_INT(1, drawn_a);
    ASSERT_EQ_INT(0, drawn_b);
    ASSERT_EQ_INT(fa, pick_a);
    ASSERT(pick_b != fb);
    ASSERT_EQ_INT(0, on_a);
    ASSERT_EQ_INT(0, on_b);
}

/* A weapon with a veteran model at its own level, and one with none. */
static const char LF_FBI_SPEAR[] =
    "[UNITINFO]\n{\n\tUnitName=FBISPEAR;\n}\n"
    "[WEAPON1]\n{\n\tname=Spear;\n\ttype=Ballistic;\n\tmodel=testspear;\n"
    "\tveteranmodel=testspear_10;\n\tveteranlevel=6;\n}\n"
    "[WEAPON2]\n{\n\tname=Arrow;\n\ttype=Ballistic;\n\tmodel=testarrow;\n}\n";

/* A shot from a shooter at or past its weapon's veteranlevel takes the
 * veteranmodel, both read beside model (legacy:250079-250086,
 * legacy:246620-246628, legacy:246829-246838, legacy:246897-246906). */
TEST(a_veteran_shooters_shot_uses_the_veteran_model) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = { { "units/fbispear.fbi", LF_FBI_SPEAR, 100, 0 } };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 1));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    UnitDef sd;
    memset(&sd, 0, sizeof sd);
    const UnitDef *d = Units_GetDef(Units_FindDefByName("FBISPEAR"));
    if (d) sd = *d;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(1, loaded);
    ASSERT_EQ_INT(2, sd.num_weapons);
    ASSERT_EQ_INT(UNIT_WEAPON_ART_MODEL, sd.weapons[0].art_kind);
    ASSERT_EQ_STR("testspear", sd.weapons[0].art_name);
    ASSERT_EQ_STR("testspear_10", sd.weapons[0].veteran_art_name);
    ASSERT_EQ_INT(6, sd.weapons[0].veteran_level);
    /* No veteranmodel leaves the slot empty, and the level defaults to
     * the rank cap. */
    ASSERT_EQ_STR("", sd.weapons[1].veteran_art_name);
    ASSERT_EQ_INT(10, sd.weapons[1].veteran_level);

    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *ad = lf_def(LF_ARCHER);
    ad->kill_xp_value = 10;
    UnitWeapon *wp = &ad->weapons[0];
    wp->art_kind = UNIT_WEAPON_ART_MODEL;
    strncpy(wp->art_name, "testspear", sizeof wp->art_name - 1);
    strncpy(wp->veteran_art_name, "testspear_10", sizeof wp->veteran_art_name - 1);
    /* The authored level, under the rank cap the parse defaults to. */
    wp->veteran_level = sd.weapons[0].veteran_level;
    /* A recruit, one a rank short of the level, and one at it. */
    const int ranks[3] = { 0, 5, 6 };
    int who[3], lvl[3];
    const char *shot[3] = { NULL, NULL, NULL };
    for (int i = 0; i < 3; i++) {
        who[i] = lf_spawn(LF_ARCHER, 1, LF_SX + i * 96, LF_ROW);
        ASSERT(who[i] >= 0);
        Units_DebugSetVeteranLevel(who[i], ranks[i]);
        lvl[i] = Units_GetVeteranLevel(who[i]);
    }
    lf_ticks(4);
    for (int i = 0; i < 3; i++)
        ASSERT_EQ_INT(1, Units_DebugFireGround(who[i], 0, LF_SX + 96, LF_ROW + 200));
    int np = 0;
    const Projectile *ps = Units_GetProjectiles(&np);
    for (int i = 0; i < np; i++) {
        if (!ps[i].alive || ps[i].art_kind != UNIT_WEAPON_ART_MODEL) continue;
        for (int k = 0; k < 3; k++)
            if (ps[i].shooter == who[k]) shot[k] = Units_ProjectileModelName(ps[i].art_idx);
    }
    lf_end();
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(ranks[k], lvl[k]);
        ASSERT_NOT_NULL(shot[k]);
    }
    ASSERT_EQ_STR("testspear", shot[0]);
    ASSERT_EQ_STR("testspear", shot[1]);
    ASSERT_EQ_STR("testspear_10", shot[2]);
}

/* QueryWeapon names piece 1, the head. */
static const uint32_t LF_QUERY_HEAD_SCRIPT[] = {
    0x10021001u, 1u, 0x10023002u, 0u,   /* piece 1 into the out arg */
    0x10021001u, 0u, 0x10065000u        /* return 0 */
};

/* A breath at the ground from `def`, its head `up` px over its base and
 * flying at its cruise when `fly`: where its beam starts as drawn, -1 if
 * it never fired. */
static float lf_breath_start(int def, float up, int fly, int *from_piece,
                             float *muzzle, int32_t *ground, float *alt) {
    static const char *const names[] = { "QueryWeapon" };
    static const uint32_t offsets[] = { 0 };
    static const char *const pieces[] = { "base", "head" };
    *from_piece = -1;
    *muzzle = *alt = -1.0f;
    *ground = -1;
    if (!lf_world(0, 0)) return -1.0f;
    UnitDef *d = lf_def(def);
    if (def != LF_BREATHER) {
        d->weapons[0] = Units_GetDef(LF_BREATHER)->weapons[0];
        d->num_weapons = 1;
    }
    if (Units_DebugSetDefScript(def, LF_QUERY_HEAD_SCRIPT,
                                (int)(sizeof LF_QUERY_HEAD_SCRIPT / 4), names, offsets, 1) != 0 ||
        Units_DebugSetDefScriptPieces(def, pieces, 2) != 0) return -1.0f;
    UnitMesh *m = (UnitMesh *)tak_calloc(1, sizeof(UnitMesh));
    if (!m) return -1.0f;
    m->node_count = 2;
    m->nodes[0].parent = -1;
    strncpy(m->nodes[0].name, "base", sizeof m->nodes[0].name - 1);
    m->nodes[1].parent = 0;
    m->nodes[1].offset[1] = up * 65536.0f;
    strncpy(m->nodes[1].name, "head", sizeof m->nodes[1].name - 1);
    d->mesh_per_color[0] = m;
    int h = lf_spawn(def, 1, LF_SX, LF_ROW);
    if (h < 0) return -1.0f;
    /* A patrol on its own spot keeps a flyer up. */
    if (fly && Units_OrderPatrol(h, LF_SX, LF_ROW)) {
        for (int t = 0; t < 600 && !(lf_unit(h)->flying &&
                                     lf_unit(h)->flight_alt >= d->cruise_alt); t++)
            Units_TickEngines();
    }
    lf_ticks(4);
    *alt = lf_unit(h)->flight_alt;
    float start = -1.0f;
    if (Units_DebugFireGround(h, 0, lf_unit(h)->world_x + 120, lf_unit(h)->world_y)) {
        int np = 0;
        const Projectile *ps = Units_GetProjectiles(&np);
        for (int i = 0; i < np; i++) {
            if (!ps[i].alive || !ps[i].is_beam || ps[i].shooter != h ||
                ps[i].visual_kind != UNIT_PROJECTILE_VIS_FLAME) continue;
            *from_piece = ps[i].from_piece;
            *muzzle = ps[i].muzzle_height;
            *ground = ps[i].src_height;
            start = Units_BeamStartHeight(&ps[i]);
        }
    }
    lf_end();
    return start;
}

/* A breath leaves the piece QueryWeapon names: a head well over the old
 * flat 12 px, a flyer's up with its body, while a piece at the feet, as
 * TARMAGE's staff, keeps the 12 px. */
TEST(a_dragons_breath_starts_at_its_firing_piece) {
    static const struct { const char *what; int def; float up; int fly; } b[3] = {
        { "head", LF_BREATHER, 40.0f, 0 }, { "staff", LF_BREATHER, 0.0f, 0 },
        { "flyer", LF_HAWK, 20.0f, 1 },
    };
    for (int k = 0; k < 3; k++) {
        int from = -1;
        float muzzle = -1.0f, alt = -1.0f;
        int32_t ground = -1;
        float start = lf_breath_start(b[k].def, b[k].up, b[k].fly, &from, &muzzle, &ground, &alt);
        printf("[%s: muzzle %.0f, starts %.0f over ground %d, flying %.0f] ", b[k].what,
               muzzle, start, (int)ground, alt);
        ASSERT_EQ_INT(1, from);
        ASSERT(fabsf(muzzle - ((float)ground + b[k].up + alt)) <= 1.0f);
        /* The piece, or the 12 px where the piece sits lower. */
        float want = muzzle > (float)ground + 12.0f ? muzzle : (float)ground + 12.0f;
        ASSERT(fabsf(want - start) <= 1.0f);
        ASSERT(start >= (float)ground + 12.0f);
        ASSERT(start >= (float)ground + b[k].up + alt - 1.0f);
        if (b[k].fly) ASSERT(alt >= 100.0f);
    }
}

/* The monarch's file. */
static const char LF_FBI_KING[] =
    "[UNITINFO]\n{\n\tUnitName=FBIKING;\n\tcommander=1;\n\tnoveteran=1;\n}\n";

/* The rank shield is the level times three over the cap of ten, bronze,
 * silver or gold, none below level 4, for any side's unit but a noveteran
 * monarch (legacy:152439-152450, legacy:232939-232941). */
TEST(a_rank_shield_frame_follows_the_units_rank) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = {
        { "units/fbiking.fbi", LF_FBI_KING, 100, 0 },
        { "units/fbinone.fbi", LF_FBI_NONE, 100, 0 },
    };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 2));
    int loaded = (VFS_Init(LF_FBI_DIR, NULL) == 0) ? Units_LoadDefs() : -1;
    const UnitDef *fk = Units_GetDef(Units_FindDefByName("FBIKING"));
    const UnitDef *fn = Units_GetDef(Units_FindDefByName("FBINONE"));
    int king_nv = fk ? fk->noveteran : -1, none_nv = fn ? fn->noveteran : -1;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    ASSERT_EQ_INT(2, loaded);
    ASSERT_EQ_INT(1, king_nv);
    ASSERT_EQ_INT(0, none_nv);

    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *kd = lf_def(LF_KING);
    kd->noveteran = 1;
    kd->kill_xp_value = 10;
    int mine = lf_spawn(LF_VETERAN, 1, LF_SX, LF_ROW);
    int theirs = lf_spawn(LF_VETERAN, 2, LF_SX + 300, LF_ROW);
    int hero = lf_spawn(LF_KING, 1, LF_SX, LF_ROW + 300);
    ASSERT(mine >= 0 && theirs >= 0 && hero >= 0);
    static const int ranks[7]  = { 0, 3, 4, 6, 7, 9, 10 };
    static const int frames[7] = { -1, -1, 0, 0, 1, 1, 2 };
    int lvl[7], got[7];
    for (int i = 0; i < 7; i++) {
        Units_DebugSetVeteranLevel(mine, ranks[i]);
        lvl[i] = Units_GetVeteranLevel(mine);
        got[i] = HUD_RankShieldFrame(lvl[i]);
    }
    Units_DebugSetVeteranLevel(hero, 5);
    int hero_lvl = Units_GetVeteranLevel(hero);
    Units_DebugSetVeteranLevel(theirs, 5);
    int their_frame = HUD_RankShieldFrame(Units_GetVeteranLevel(theirs));
    lf_end();
    for (int i = 0; i < 7; i++) {
        ASSERT_EQ_INT(ranks[i], lvl[i]);
        ASSERT_EQ_INT(frames[i], got[i]);
    }
    ASSERT_EQ_INT(0, hero_lvl);
    ASSERT_EQ_INT(-1, HUD_RankShieldFrame(hero_lvl));
    ASSERT_EQ_INT(0, their_frame);
}

/* Listening on the blast hook, an area shot from `pult` at the ground
 * 20 px short of `prey`, short of the cells its body fills so only the
 * impact's own cell test can name it. The unit named, -2 if none landed. */
static int lf_area_struck(int pult, int prey, int32_t *out_dx, int32_t *out_dy) {
    const Unit *p = lf_unit(prey);
    lf_listen();
    int fired = Units_DebugFireGround(pult, 0, p->world_x - 20, p->world_y);
    for (int t = 0; t < 400 && fired && g_lf_blasts == 0; t++) Units_TickEngines();
    Units_SetBlastHook(NULL);
    if (!fired || g_lf_blasts == 0) return -2;
    p = lf_unit(prey);
    *out_dx = g_lf_blast[0].x - p->world_x;
    *out_dy = g_lf_blast[0].y - p->world_y;
    return g_lf_blast[0].struck;
}

/* A shell over the firing player's own unit finds bare ground for its
 * impact sound: the original counts a unit in the cell only when its
 * owner differs from the shell's (legacy:245414-245423, compare legacy:245419). */
TEST(sound_area_shot_over_its_own_side_is_bare_ground) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    ASSERT(lf_def(LF_CANNON)->weapons[0].area_of_effect > 0);
    int c = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int mine = lf_spawn(LF_STURDY, 1, LF_SX + 300, LF_ROW);
    ASSERT(c >= 0 && mine >= 0);
    lf_ticks(4);
    int32_t dx = 99, dy = 99, fx = 99, fy = 99;
    int own = lf_area_struck(c, mine, &dx, &dy);
    /* The same shell on the same spot by a foe takes the foe. */
    Units_DebugRemove(mine);
    int foe = lf_spawn(LF_STURDY, 2, LF_SX + 300, LF_ROW);
    ASSERT(foe >= 0);
    int other = lf_area_struck(c, foe, &fx, &fy);
    lf_end();
    printf("(own side %d, %d %d px off; foe %d, %d %d px off) ", own, dx, dy, other, fx, fy);
    ASSERT_EQ_INT(-1, own);
    ASSERT(abs(dx) <= 24 && abs(dy) <= 24);
    ASSERT_EQ_INT(foe, other);
    ASSERT_EQ_INT(dx, fx);
    ASSERT_EQ_INT(dy, fy);
}

/* A dragon cruising over the aim point is not what the shell hit. The
 * original counts a flyer in the cell only when the shot's height
 * falls inside the flyer's own model (legacy:245426-245436, the test
 * at legacy:245432), and a cannonball skimming the dirt passes well
 * under one at cruise height, so the ground block plays and the
 * dragon's scales stay quiet. */
TEST(sound_area_shot_passes_under_a_cruising_flyer) {
    ASSERT_NOT_NULL(lf_world(0, 0));
    UnitDef *hd = lf_def(LF_HAWK);
    hd->cruise_alt = 150;
    hd->max_health = 100000;
    int c = lf_spawn(LF_CANNON, 1, LF_SX, LF_ROW);
    int drag = lf_spawn(LF_HAWK, 2, LF_SX + 300, LF_ROW);
    ASSERT(c >= 0 && drag >= 0);
    /* A patrol on its own spot keeps it up and over the aim point. */
    ASSERT(Units_OrderPatrol(drag, LF_SX + 300, LF_ROW));
    for (int t = 0; t < 600 && !(lf_unit(drag)->flying && lf_unit(drag)->flight_alt >= 140.0f); t++)
        Units_TickEngines();
    int32_t dx = 99, dy = 99;
    int struck = lf_area_struck(c, drag, &dx, &dy);
    int up = lf_unit(drag)->flying;
    float alt = lf_unit(drag)->flight_alt;
    lf_end();
    printf("(struck %d, %.0f px up, %d %d px off) ", struck, alt, dx, dy);
    ASSERT(up);
    ASSERT(alt > 100.0f);
    ASSERT_EQ_INT(-1, struck);
    ASSERT(abs(dx) <= 24 && abs(dy) <= 24);
}

/* One unit in both sets, and one the Crusades set lacks. */
static const char LF_FBI_STD[] =
    "[UNITINFO]\n{\n\tUnitName=FBICRUSADE;\n\tmaxdamage=2500;\n}\n";
static const char LF_FBI_CB[] =
    "[UNITINFO]\n{\n\tUnitName=FBICRUSADE;\n\tmaxdamage=3000;\n}\n";
static const char LF_FBI_SOLO[] =
    "[UNITINFO]\n{\n\tUnitName=FBISOLO;\n\tmaxdamage=1000;\n}\n";

/* Use Crusades Units reads unitscb/ in place of units/ (legacy:162511-162515),
 * and a unit the set lacks keeps its own file. */
TEST(crusades_balance_reads_unitscb_in_place_of_units) {
    VFS_Shutdown();
    lf_mkdir(LF_FBI_DIR);
    TestHPIEntry e[] = {
        { "units/fbicrusade.fbi", LF_FBI_STD, 100, 0 },
        { "unitscb/fbicrusade.fbi", LF_FBI_CB, 100, 0 },
        { "units/fbisolo.fbi", LF_FBI_SOLO, 100, 0 },
    };
    ASSERT_EQ_INT(0, test_write_hpi(LF_FBI_DIR "/a.hpi", e, 3));
    int mounted = VFS_Init(LF_FBI_DIR, NULL) == 0;
    int cb_loaded = mounted ? Units_LoadDefsFor(1) : -1;
    const UnitDef *d = Units_GetDef(Units_FindDefByName("FBICRUSADE"));
    int cb_hp = d ? d->max_health : -1;
    d = Units_GetDef(Units_FindDefByName("FBISOLO"));
    int solo_hp = d ? d->max_health : -1;
    int std_loaded = mounted ? Units_LoadDefsFor(0) : -1;
    d = Units_GetDef(Units_FindDefByName("FBICRUSADE"));
    int std_hp = d ? d->max_health : -1;
    VFS_Shutdown();
    Units_FreeDefs();
    remove(LF_FBI_DIR "/a.hpi");
    lf_rmdir(LF_FBI_DIR);
    printf("(%d hp with Crusades units, %d without) ", cb_hp, std_hp);
    ASSERT_EQ_INT(2, cb_loaded);
    ASSERT_EQ_INT(3000, cb_hp);
    ASSERT_EQ_INT(1000, solo_hp);
    ASSERT_EQ_INT(2, std_loaded);
    ASSERT_EQ_INT(2500, std_hp);
}

/* A guard whose stance lets it takes an enemy that comes near, as a unit
 * with no order does, follows it no further than its leash and guards
 * again once it is gone. One told to hold its fire does not. Seen in the
 * original. */
TEST(a_guard_takes_an_enemy_near_it_by_its_stance) {
    int kind[2], target[2], back_kind[2], back_target[2], foe[2];
    for (int passive = 0; passive < 2; passive++) {
        ASSERT_NOT_NULL(lf_world(0, 0));
        int c = lf_spawn(LF_TARGET, 1, LF_SX, LF_ROW);
        int g = Units_Spawn(LF_ROVER, 1, 0, LF_SX - 60, LF_ROW);
        ASSERT(c >= 0 && g >= 0);
        if (passive) Units_DebugSetAggro(g, UNIT_AGGRO_PASSIVE);
        ASSERT_EQ_INT(1, Units_OrderGuard(g, c));
        for (int i = 0; i < 60; i++) Units_TickEngines();
        int s = lf_spawn(LF_TARGET, 2, LF_SX + 150, LF_ROW);
        ASSERT(s >= 0);
        foe[passive] = s;
        for (int i = 0; i < 60; i++) Units_TickEngines();
        kind[passive] = lf_unit(g)->cmd_kind;
        target[passive] = lf_unit(g)->target;
        Units_DebugRemove(s);
        for (int i = 0; i < 60; i++) Units_TickEngines();
        back_kind[passive] = lf_unit(g)->cmd_kind;
        back_target[passive] = lf_unit(g)->target;
        if (!passive) ASSERT_EQ_INT(c, back_target[0]);
        lf_end();
    }
    printf("(free: order %d on %d, then %d; holding fire: order %d on %d) ", kind[0],
           target[0], back_kind[0], kind[1], target[1]);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, kind[0]);
    ASSERT_EQ_INT(foe[0], target[0]);
    ASSERT_EQ_INT(UNIT_CMD_GUARD, back_kind[0]);
    ASSERT_EQ_INT(UNIT_CMD_GUARD, kind[1]);
    ASSERT(target[1] != foe[1]);
    /* The enemy walks 1400 px off: the guard gives it up at its leash, a
     * walker at its own and a flyer at its guard's 544 px. */
    for (int air = 0; air < 2; air++) {
        ASSERT_NOT_NULL(lf_world(0, 0));
        UnitDef *d = (UnitDef *)Units_GetDef(LF_ROVER);   /* test-only */
        d->can_fly = (uint8_t)air;
        d->cruise_alt = air ? 60 : 0;
        int c = lf_spawn(LF_TARGET, 1, LF_SX - 60, LF_ROW);
        int g = Units_Spawn(LF_ROVER, 1, 0, LF_SX, LF_ROW);
        int s = lf_spawn(LF_TARGET, 2, LF_SX + 150, LF_ROW);
        int ok = c >= 0 && g >= 0 && s >= 0 && Units_OrderGuard(g, c);
        for (int i = 0; ok && i < 60; i++) Units_TickEngines();
        int took_it = ok && lf_unit(g)->target == s;
        if (ok) Units_CommandMoveUnit(s, LF_SX + 1550, LF_ROW);
        int32_t out = LF_SX;
        for (int i = 0; ok && i < 4000; i++) {
            Units_TickEngines();
            if (lf_unit(g)->world_x > out) out = lf_unit(g)->world_x;
        }
        int end_kind = ok ? lf_unit(g)->cmd_kind : -1;
        int end_target = ok ? lf_unit(g)->target : -1;
        d->can_fly = 0;
        d->cruise_alt = 0;
        lf_end();
        printf("(%s out %d, then order %d) ", air ? "flyer" : "walker", out - LF_SX, end_kind);
        ASSERT(ok && took_it);
        if (!air) ASSERT(out - LF_SX >= 400 && out - LF_SX <= 560);
        else      ASSERT(out - LF_SX >= 400 && out - LF_SX <= 620);
        ASSERT_EQ_INT(UNIT_CMD_GUARD, end_kind);
        ASSERT_EQ_INT(c, end_target);
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    TEST_SUITE("What the feature hook hears");
    RUN(a_felled_tree_tells_the_hook_its_hit_death_and_stage);
    RUN(a_wall_tells_the_hook_each_hit_and_what_it_has_left);
    RUN(a_fire_tells_the_hook_where_it_caught_and_burnt_out);
    RUN(placing_sweeping_and_removing_tell_the_hook);
    RUN(the_feature_hook_leaves_a_fire_as_it_was);
    TEST_SUITE("Wandering shots");
    RUN(a_wandering_shot_bursts_on_every_frame_of_its_run);
    RUN(a_wandering_shot_turns_every_variationtime);
    RUN(a_wandering_shot_goes_with_a_caster_gone_before_it_starts);
    RUN(a_wandering_shot_wounds_the_scenery_it_passes);
    RUN(a_wandering_shot_runs_on_the_same_after_a_load);
    TEST_SUITE("What the blast hook hears");
    RUN(a_rock_on_the_ground_tells_the_hook_where_and_whose);
    RUN(an_arrow_tells_the_hook_the_unit_it_struck);
    RUN(lightning_tells_the_hook_as_it_strikes);
    RUN(a_shot_read_back_from_a_save_names_no_weapon);
    RUN(the_blast_hook_leaves_the_volley_as_it_was);
    TEST_SUITE("Combat rules");
    RUN(a_veteran_hits_harder_and_takes_less);
    RUN(a_weapon_is_melee_by_its_type);
    RUN(a_unit_is_born_with_its_standing_order);
    RUN(the_unit_file_gives_the_standing_order);
    RUN(a_weapon_gives_the_attack_order_and_unitstandorders_the_stances);
    RUN(the_unit_file_names_its_statues_and_who_can_be_turned);
    RUN(a_freeze_beam_turns_a_walker_to_ice_and_passes_over_the_rest);
    RUN(a_shot_leads_a_walking_target_unless_its_weapon_says_not);
    RUN(a_breather_turns_onto_its_target_before_it_breathes);
    RUN(a_unit_that_cannot_turn_in_place_shoots_without_turning);
    RUN(a_paralyzer_holds_its_target_without_wounding_it);
    RUN(a_paralyzer_hold_adds_up_to_a_minute_and_is_passed_over);
    RUN(a_paralyzer_lets_go_of_a_held_target_unless_ordered);
    RUN(a_held_unit_is_judged_by_the_weapon_that_fires);
    RUN(a_weapon_fires_once_its_script_says_aimed_and_aims_while_it_reloads);
    RUN(a_weapon_its_script_never_says_aimed_fires_after_two_seconds_stopped_in_reach);
    RUN(a_turret_fires_only_once_it_has_turned_onto_its_target);
    RUN(a_turret_on_a_moving_target_fires_only_when_it_points_at_it);
    RUN(a_turret_sent_at_another_ground_point_turns_before_it_fires);
    RUN(a_shot_at_the_ground_leaves_at_the_scripts_release);
    RUN(an_acolyte_heals_its_side_at_the_originals_rate);
    RUN(a_shamans_auras_scale_armour_and_attack);
    RUN(a_sacred_fire_takes_the_onoff_order_and_heals_either_way);
    RUN(a_unit_holding_position_does_not_chase);
    RUN(a_fight_of_its_own_looks_again_once_a_wait);
    RUN(a_unit_holding_position_or_ordered_never_looks_again);
    RUN(a_tower_never_looks_again_this_way);
    RUN(a_flyer_never_looks_again_this_way);
    RUN(a_ranged_unit_with_its_target_in_reach_keeps_it);
    RUN(a_blade_with_its_target_in_reach_keeps_it);
    RUN(a_blade_on_its_way_takes_what_walks_past);
    RUN(a_walker_on_a_move_order_fires_at_what_it_passes);
    RUN(hold_fire_drops_what_a_walker_took);
    RUN(a_tower_fires_both_its_bows_each_at_its_own_target);
    RUN(a_tower_on_hold_fire_attacks_with_both_bows);
    RUN(a_bow_lets_go_of_what_walks_out_of_reach);
    RUN(a_unit_walking_to_its_target_answers_what_shoots_it);
    RUN(an_archer_turns_on_a_flyer_hitting_a_friend);
    RUN(a_walker_whose_shots_stop_short_finds_a_place_to_shoot_from);
    RUN(a_walker_whose_shots_land_does_not_move);
    RUN(a_walker_that_can_find_no_place_gives_up_only_on_its_own_target);
    RUN(a_walk_to_a_better_place_saved_and_loaded_runs_on_the_same);
    RUN(a_point_its_target_has_left_is_given_up);
    RUN(a_fixed_unit_stays_off_what_it_cannot_hit);
    RUN(a_search_passes_over_what_its_weapon_cannot_hurt);
    RUN(a_unit_tracking_a_walker_sends_no_turn_signal);
    RUN(a_unit_looks_again_only_inside_its_leash);
    RUN(a_unit_gives_up_a_chase_at_its_leash_and_walks_back);
    RUN(the_computers_engage_gives_up_at_the_leash);
    RUN(the_computers_engage_passes_over_what_its_leash_cannot_reach);
    RUN(a_unit_that_answered_a_hit_walks_back_to_its_post);
    RUN(a_guard_attacks_what_hits_the_unit_it_guards);
    RUN(a_guard_takes_an_enemy_near_it_by_its_stance);
    RUN(a_patroller_breaks_off_at_its_leash_and_resumes_its_route);
    RUN(a_patrolling_builder_mends_what_it_passes_and_goes_on);
    RUN(a_blade_never_strikes_a_flyer_in_the_air);
    RUN(a_flyer_on_the_ground_takes_off_before_it_shoots);
    RUN(a_blade_boards_a_flying_transport);
    TEST_SUITE("An attack out of reach");
    RUN(an_attack_on_a_target_out_of_reach_is_kept);
    TEST_SUITE("The cell test");
    RUN(the_cell_test_meets_a_unit_then_a_feature_then_the_ground);
    RUN(a_feature_leaves_its_cells_when_it_goes);
    RUN(a_feature_that_goes_leaves_the_others_their_cells);
    TEST_SUITE("Shots across a hill");
    RUN(an_arrow_over_open_ground_hits);
    RUN(an_arrow_bursts_on_a_ridge_taller_than_its_arc);
    RUN(a_straight_bolt_bursts_on_a_ridge_and_hits_over_flat_ground);
    RUN(a_fireball_bursts_on_a_ridge);
    RUN(a_unit_right_behind_a_one_cell_crest_is_not_struck_through_it);
    RUN(a_lobbed_rock_passes_over_a_unit_that_walked_under_it);
    RUN(lightning_ends_at_a_rock_in_its_way);
    RUN(a_flame_stops_at_a_ridge_and_reaches_over_open_ground);
    RUN(a_flame_does_no_harm_past_its_reach);
    RUN(a_flame_at_the_ground_bursts_when_it_gets_there);
    RUN(a_flame_meets_what_is_on_its_line_when_it_gets_there);
    TEST_SUITE("Shots through a wall");
    RUN(an_enemy_wall_takes_the_arrow);
    RUN(the_shooters_own_wall_lets_its_arrow_through);
    RUN(an_allied_wall_stops_the_arrow_and_takes_it_unless_friends_are_spared);
    RUN(a_bolt_and_a_fireball_through_an_enemy_wall_hit_the_wall);
    RUN(lightning_through_an_enemy_wall_strikes_the_wall);
    RUN(a_catapult_throws_over_a_wall);
    TEST_SUITE("What passes");
    RUN(a_units_only_shot_passes_a_ridge);
    RUN(a_water_weapon_passes_under_the_sea_and_a_bolt_does_not);
    RUN(a_shot_whose_target_dies_flies_on_and_lands);
    RUN(a_bolt_whose_target_dies_flies_past_its_aim);
    RUN(a_guided_shot_turns_onto_its_target_at_its_weapons_turnrate);
    RUN(lightning_with_the_pool_full_still_meets_the_rock);
    RUN(a_beam_with_the_pool_full_strikes_what_is_in_its_way);
    RUN(a_remote_spell_behind_a_ridge_still_lands);
    RUN(a_shot_at_the_shooters_feet_leaves_the_shooter_whole);
    TEST_SUITE("Blasts");
    RUN(a_blast_hurts_friends_however_it_is_aimed_unless_friends_are_spared);
    RUN(a_blast_falls_off_like_the_originals);
    RUN(a_blast_reaches_half_its_area_to_the_side_of_a_unit);
    RUN(a_small_blast_on_a_unit_hits_it_alone);
    RUN(a_splash_shot_that_strikes_its_target_bursts_on_it);
    TEST_SUITE("Scenery");
    RUN(a_cannon_fells_a_tree_to_its_stump);
    RUN(a_wall_drops_a_stage_then_to_rubble_that_stops_blocking);
    RUN(a_firestarter_lights_a_forest_that_spreads_downwind_not_upwind);
    RUN(a_shipped_tree_burns_out_before_its_spark);
    RUN(a_units_only_blast_leaves_scenery_alone);
    RUN(a_fire_saved_and_loaded_runs_on_the_same);
    RUN(two_fires_hash_the_same);
    TEST_SUITE("Death blasts");
    RUN(a_death_weapon_bursts_on_friend_and_foe_where_its_unit_falls);
    RUN(a_frame_or_a_side_taken_off_never_bursts);
    RUN(a_death_blast_owed_comes_back_with_a_save);
    RUN(a_unit_dying_as_its_side_is_taken_off_still_bursts);
    RUN(a_unit_that_dies_leaves_the_selection_to_the_rest);
    TEST_SUITE("Remastered battlefield");
    RUN(a_remastered_battle_breaks_a_rock_the_original_cannot);
    RUN(a_sweeping_spell_reaches_scenery_under_the_remastered_rules);
    RUN(fire_hurts_under_the_remastered_rules);
    RUN(a_remastered_fire_burns_until_its_spark_and_spreads);
    RUN(a_remastered_forest_fire_saved_and_loaded_runs_on_the_same);
    RUN(a_remastered_spark_reaches_a_tree_six_cells_off);
    RUN(a_remastered_fire_throws_four_sparks_and_burns_until_the_last);
    RUN(a_remastered_wind_carries_the_spark_downwind);
    RUN(a_remastered_wind_favours_the_trees_downwind);
    RUN(a_remastered_calm_fire_spreads_alike_every_way);
    RUN(remastered_sparks_light_no_more_than_four_a_frame);
    RUN(a_remastered_spark_with_nothing_to_light_never_waits);
    RUN(a_remastered_sparse_wood_fire_saved_and_loaded_runs_on_the_same);
    RUN(a_remastered_fire_runs_the_same_without_the_spark_grid);
    RUN(the_classic_spark_still_reaches_three_cells);
    RUN(rubble_blocks_until_swept_under_the_remastered_rules);
    RUN(the_remastered_rules_come_back_with_a_save);
    TEST_SUITE("State hash");
    RUN(a_blocked_volley_hashes_the_same);
    TEST_SUITE("What a side sees");
    RUN(a_ranged_unit_waits_to_see_before_it_acquires);
    RUN(the_original_sees_further_south_than_north);
    RUN(radar_shows_a_blip_beyond_sight_and_nothing_more);
    RUN(an_enemy_radar_jammer_hides_blips_and_an_allys_does_not);
    RUN(a_hit_is_answered_and_leaves_its_shooter_unseen);
    RUN(return_fire_needs_the_shooter_in_reach);
    RUN(a_blade_answers_a_seen_shooter_inside_its_leash);
    RUN(a_tower_answers_only_what_it_can_reach);
    RUN(an_ai_monarch_at_work_answers_a_shooter_or_builds_on);
    RUN(a_unit_lets_go_of_a_target_its_shots_cannot_reach);
    RUN(a_skip_ends_when_the_skipped_unit_strikes_or_either_moves);
    RUN(a_mission_scripts_attack_order_is_never_let_go);
    RUN(a_building_is_drawn_when_its_side_can_take_it);
    RUN(a_volley_in_the_fog_hashes_to_its_pin);
    RUN(a_shot_still_in_the_air_when_its_shooter_falls_scores_its_player);
    RUN(a_hit_is_scaled_by_attack_and_armour);
    RUN(an_earthquake_shakes_the_view);
    RUN(a_swordsman_closes_on_the_archer_behind_and_wins);
    RUN(an_idle_swordsman_looks_as_far_as_its_weapon_reaches);
    RUN(a_drawn_arrow_is_lost_when_its_target_dies);
    RUN(a_caster_pays_for_a_spell_as_it_leaves);
    RUN(a_storm_blasts_its_aim_point_after_each_drop);
    RUN(a_blow_the_target_steps_out_of_is_spent);
    RUN(a_wall_is_never_picked_but_falls_when_ordered);
    RUN(swordsman_strikes_an_enemy_standing_beside_it);
    RUN(noair_weapon_drops_a_flyer_that_takes_off);
    RUN(a_climbing_flyer_holds_fire_for_its_first_8_px);
    RUN(an_unfinished_kill_earns_nothing);
    RUN(monarch_attacks_large_structure);
    RUN(tower_aim_faces_target);
    RUN(a_damaged_monarch_heals_itself_in_four_minutes);
    RUN(idle_units_of_a_closed_slot_see_their_foes);
    RUN(los_off_draws_what_stands_on_explored_ground);
    RUN(a_veteran_shooters_shot_uses_the_veteran_model);
    RUN(a_dragons_breath_starts_at_its_firing_piece);
    RUN(a_rank_shield_frame_follows_the_units_rank);
    RUN(sound_area_shot_over_its_own_side_is_bare_ground);
    RUN(sound_area_shot_passes_under_a_cruising_flyer);
    RUN(crusades_balance_reads_unitscb_in_place_of_units);
    TEST_REPORT();
}
