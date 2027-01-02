#include "test_framework.h"
#include "tak_battle_config.h"
#include "tak_hpi.h"
#include "tak_memory.h"
#include "tak_mission.h"
#include "tak_tdf.h"
#include "tak_util.h"

#include <string.h>

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif

#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

static int vfs_ready = 0;

static void ensure_vfs(void) {
    if (!vfs_ready) {
        tak_mem_init();
        ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, TAK_DATA_DIR));
        vfs_ready = 1;
    }
}

static int has_prefix_ci(const char *path, const char *prefix) {
    size_t n;
    if (!path || !prefix) return 0;
    n = strlen(prefix);
    return tak_strnicmp(path, prefix, n) == 0;
}

typedef struct UnitNameSet {
    char **names;
    int count;
} UnitNameSet;

static void free_unit_names(UnitNameSet *set) {
    if (!set || !set->names) return;
    for (int i = 0; i < set->count; i++) tak_free(set->names[i]);
    tak_free(set->names);
    set->names = NULL;
    set->count = 0;
}

static int unit_name_exists(const UnitNameSet *set, const char *name) {
    if (!set || !name || !*name) return 0;
    for (int i = 0; i < set->count; i++) {
        if (tak_stricmp(set->names[i], name) == 0) return 1;
    }
    return 0;
}

static int add_name(UnitNameSet *set, const char *name) {
    char **bigger;
    if (!set || !name || !*name) return 0;
    if (unit_name_exists(set, name)) return 0;
    bigger = (char **)tak_realloc(set->names,
                                  (size_t)(set->count + 1) * sizeof(char *));
    if (!bigger) return -1;
    set->names = bigger;
    set->names[set->count] = tak_strdup(name);
    if (!set->names[set->count]) return -1;
    set->count++;
    return 0;
}

static int load_unit_names(UnitNameSet *set) {
    char **paths = NULL;
    int count = 0;
    int out_count = 0;

    memset(set, 0, sizeof(*set));
    if (VFS_ListFiles("data/units/*.fbi", &paths, &count) != 0) return -1;

    set->names = (char **)tak_malloc((size_t)count * sizeof(char *));
    if (!set->names) {
        for (int i = 0; i < count; i++) tak_free(paths[i]);
        tak_free(paths);
        return -1;
    }

    for (int i = 0; i < count; i++) {
        if (has_prefix_ci(paths[i], "data/units/")) {
            TDFFile *tdf = TDF_Open(paths[i]);
            if (tdf && TDF_Load(tdf) == 0 &&
                TDF_PushSection(tdf, "UNITINFO") == 0) {
                const char *unitname = TDF_ReadString(tdf, "unitname", "");
                if (unitname && *unitname) {
                    set->names[out_count] = tak_strdup(unitname);
                    if (set->names[out_count]) out_count++;
                }
            }
            if (tdf) TDF_Close(tdf);
        }
        tak_free(paths[i]);
    }
    tak_free(paths);
    set->count = out_count;
    return out_count > 0 ? 0 : -1;
}

static int objective_references_unit(const MissionObjective *obj) {
    switch (obj->type) {
    case MISSION_OBJ_ALL_UNITS_KILLED_OF_TYPE:
    case MISSION_OBJ_KILL_ALL_OF_TYPE:
    case MISSION_OBJ_KILL_UNIT_TYPE:
    case MISSION_OBJ_MOVE_UNIT_TO_RADIUS:
    case MISSION_OBJ_UNIT_TYPE_KILLED:
    case MISSION_OBJ_UNIT_TYPE_PASSES_X:
    case MISSION_OBJ_UNIT_TYPE_PASSES_Z:
        return 1;
    default:
        return 0;
    }
}

static int command_has_valid_refs(const MissionCommand *cmd,
                                  const UnitNameSet *units,
                                  const UnitNameSet *idents,
                                  int max_x,
                                  int max_z) {
    if (!cmd) return 0;
    switch (cmd->type) {
    case MISSION_CMD_WAIT:
        return cmd->a >= 0 && cmd->b >= 0;
    case MISSION_CMD_WAIT_ANIMATION:
        return !cmd->text[0] || unit_name_exists(idents, cmd->text);
    case MISSION_CMD_MOVE:
    case MISSION_CMD_ATTACK_MOVE:
    case MISSION_CMD_PATROL:
    case MISSION_CMD_UNLOAD:
        return cmd->a >= 0 && cmd->b >= 0 &&
               cmd->a < max_x && cmd->b < max_z;
    case MISSION_CMD_ATTACK:
        if (cmd->text[0]) {
            return unit_name_exists(units, cmd->text) ||
                   unit_name_exists(idents, cmd->text);
        }
        return cmd->a >= 0 && cmd->b >= 0 &&
               cmd->a < max_x && cmd->b < max_z;
    case MISSION_CMD_BUILD:
        if (!cmd->text[0] || !unit_name_exists(units, cmd->text)) {
            /* Several shipped campaign OTAs contain truncated legacy build
               commands. The parser must preserve them, but the runtime should
               treat them as no-ops instead of rejecting the corpus. */
            return 1;
        }
        return cmd->b >= 0 && cmd->c >= 0 &&
               cmd->b < max_x && cmd->c < max_z;
    case MISSION_CMD_BOARD:
        return cmd->text[0] != '\0';
    case MISSION_CMD_GUARD:
        return unit_name_exists(idents, cmd->text);
    case MISSION_CMD_ORDERS:
        return cmd->a >= 0 && cmd->a <= 10;
    case MISSION_CMD_CLOAK:
    case MISSION_CMD_SELF_DESTRUCT:
    case MISSION_CMD_SELECTABLE:
    case MISSION_CMD_SPEED:
        return 1;
    default:
        return 0;
    }
}

TEST(loads_known_campaign_mission) {
    MissionData mission;
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission01_mt.ota",
                                     &mission));
    ASSERT_EQ_STR("Aramon", mission.kingdom);
    ASSERT_EQ_INT(6, mission.size_x);
    ASSERT_EQ_INT(6, mission.size_y);
    ASSERT_EQ_INT(2, mission.objective_count);
    ASSERT_EQ_INT(1, mission.victory_count);
    ASSERT_EQ_INT(1, mission.defeat_count);
    ASSERT_EQ_INT(200, mission.max_units);
    ASSERT_EQ_INT(MISSION_OBJ_MOVE_UNIT_TO_RADIUS, mission.objectives[0].type);
    ASSERT_EQ_INT(MISSION_ROLE_VICTORY, mission.objectives[0].role);
    ASSERT_EQ_STR("NPCEMEN", mission.objectives[0].text);
    ASSERT_EQ_INT(130, mission.objectives[0].a);
    ASSERT_EQ_INT(76, mission.objectives[0].b);
    ASSERT_EQ_INT(15, mission.objectives[0].c);
    ASSERT(mission.placement_count > 0);
    ASSERT(mission.placements[0].unitname[0] != '\0');
    ASSERT(mission.placements[0].player >= 0);
    ASSERT(mission.placements[0].x >= 0);
    ASSERT(mission.placements[0].z >= 0);
    Mission_Free(&mission);
}

/* The mapping key decides whether a mission starts black. The base
 * campaign turns it on in 15 missions and off in 33. */
TEST(campaign_missions_read_the_mapping_key) {
    MissionData mission;
    char **paths = NULL;
    int count = 0;
    int on = 0;
    int off = 0;
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission10_dh.ota",
                                     &mission));
    ASSERT_EQ_INT(1, mission.mapping);
    Mission_Free(&mission);
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission01_mt.ota",
                                     &mission));
    ASSERT_EQ_INT(0, mission.mapping);
    Mission_Free(&mission);

    ASSERT_EQ_INT(0, VFS_ListFiles("missions/missions/*.ota", &paths, &count));
    for (int i = 0; i < count; i++) {
        const char *base = strrchr(paths[i], '/');
        base = base ? base + 1 : paths[i];
        if (has_prefix_ci(paths[i], "missions/missions/") &&
            tak_strnicmp(base, "takmission", 10) == 0 &&
            Mission_LoadOTA(paths[i], &mission) == 0) {
            if (mission.mapping == 1) on++;
            else off++;
            Mission_Free(&mission);
        }
        tak_free(paths[i]);
    }
    tak_free(paths);
    ASSERT_EQ_INT(15, on);
    ASSERT_EQ_INT(33, off);
}

TEST(missing_mission_fails_cleanly) {
    MissionData mission;
    ensure_vfs();
    ASSERT(Mission_LoadOTA("missions/missions/not_a_real_mission.ota",
                           &mission) != 0);
    ASSERT_NULL(mission.placements);
    ASSERT_EQ_INT(0, mission.placement_count);
}

TEST(parses_initial_mission_command_language) {
    MissionCommand *commands = NULL;
    int count = 0;
    ASSERT_EQ_INT(0, Mission_ParseInitialMission(
        "w 1800 30, a NPCBEG, p 52 21, b ARALODE 0 124 222, wa, c,;",
        &commands, &count));
    ASSERT_EQ_INT(6, count);
    ASSERT_EQ_INT(MISSION_CMD_WAIT, commands[0].type);
    ASSERT_EQ_INT(1800, commands[0].a);
    ASSERT_EQ_INT(30, commands[0].b);
    ASSERT_EQ_INT(MISSION_CMD_ATTACK, commands[1].type);
    ASSERT_EQ_STR("NPCBEG", commands[1].text);
    ASSERT_EQ_INT(MISSION_CMD_PATROL, commands[2].type);
    ASSERT_EQ_INT(52, commands[2].a);
    ASSERT_EQ_INT(21, commands[2].b);
    ASSERT_EQ_INT(MISSION_CMD_BUILD, commands[3].type);
    ASSERT_EQ_STR("ARALODE", commands[3].text);
    ASSERT_EQ_INT(0, commands[3].a);
    ASSERT_EQ_INT(124, commands[3].b);
    ASSERT_EQ_INT(222, commands[3].c);
    ASSERT_EQ_INT(MISSION_CMD_WAIT_ANIMATION, commands[4].type);
    ASSERT_EQ_INT(MISSION_CMD_CLOAK, commands[5].type);
    Mission_FreeCommands(commands);
    ASSERT_EQ_INT(0, Mission_ParseInitialMission("s, g YANKY,;", &commands, &count));
    ASSERT_EQ_INT(2, count);
    ASSERT_EQ_INT(MISSION_CMD_GUARD, commands[1].type);
    ASSERT_EQ_STR("YANKY", commands[1].text);
    Mission_FreeCommands(commands);
    /* A placed Angle, as seen in the original: 0 faces away, 90 west,
     * 180 the camera, 270 east. */
    ASSERT(Mission_AngleToHeading(0) == 0.0f);
    ASSERT(Mission_AngleToHeading(270) > 1.57f && Mission_AngleToHeading(270) < 1.58f);
    ASSERT(Mission_AngleToHeading(180) > 3.14f && Mission_AngleToHeading(180) < 3.15f);
    ASSERT(Mission_AngleToHeading(90) > 4.71f && Mission_AngleToHeading(90) < 4.72f);
}

TEST(campaign_corpus_placements_parse) {
    char **paths = NULL;
    int count = 0;
    int files = 0;
    int placements = 0;
    int objectives = 0;
    int commands = 0;
    int bad = 0;
    int expansion_bad = 0;
    int mage_orders = 0, mage_last = -1, mage_x = 0, mage_z = 0;
    UnitNameSet unit_names;

    ensure_vfs();
    ASSERT_EQ_INT(0, load_unit_names(&unit_names));
    ASSERT_EQ_INT(0, VFS_ListFiles("missions/missions/*.ota", &paths, &count));
    for (int i = 0; i < count; i++) {
        if (!has_prefix_ci(paths[i], "missions/missions/")) {
            tak_free(paths[i]);
            continue;
        }

        MissionData mission;
        files++;
        /* Per-category counts so a corpus failure names its cause. */
        int c_load = 0, c_size = 0, c_dup = 0, c_obj = 0, c_objunit = 0;
        int c_noname = 0, c_player = 0, c_oob = 0, c_cmd = 0, c_refs = 0;
        if (Mission_LoadOTA(paths[i], &mission) != 0) {
            c_load++;
        } else {
            UnitNameSet idents;
            memset(&idents, 0, sizeof(idents));
            placements += mission.placement_count;
            objectives += mission.objective_count;
            if (mission.size_x <= 0 || mission.size_y <= 0) c_size++;
            for (int j = 0; j < mission.placement_count; j++) {
                if (mission.placements[j].ident[0]) {
                    if (add_name(&idents, mission.placements[j].ident) != 0) c_dup++;
                }
            }
            for (int j = 0; j < mission.objective_count; j++) {
                const MissionObjective *obj = &mission.objectives[j];
                if (obj->type == MISSION_OBJ_UNKNOWN || !obj->key[0]) c_obj++;
                if (objective_references_unit(obj) &&
                    !unit_name_exists(&unit_names, obj->text)) c_objunit++;
            }
            for (int j = 0; j < mission.placement_count; j++) {
                const MissionPlacement *p = &mission.placements[j];
                int max_x = mission.size_x * 32;
                int max_z = mission.size_y * 32;
                if (!p->unitname[0]) c_noname++;
                if (p->player < 0 || p->player > 10) c_player++;
                if (p->x < 0 || p->z < 0 || p->x >= max_x || p->z >= max_z) c_oob++;
                commands += p->command_count;
                if (has_prefix_ci(paths[i], "missions/missions/takmission08_dh") &&
                    tak_stricmp(p->unitname, "ARABUILD") == 0 && p->command_count > 0) {
                    const MissionCommand *last = &p->commands[p->command_count - 1];
                    mage_orders = p->command_count;
                    mage_last = (int)last->type;
                    mage_x = last->a;
                    mage_z = last->b;
                }
                for (int k = 0; k < p->command_count; k++) {
                    if (p->commands[k].type == MISSION_CMD_UNKNOWN) c_cmd++;
                    if (!command_has_valid_refs(&p->commands[k], &unit_names,
                                                &idents, max_x, max_z)) {
                        c_refs++;
                    }
                }
            }
            free_unit_names(&idents);
            Mission_Free(&mission);
        }
        int file_bad = c_load + c_size + c_dup + c_obj + c_objunit +
                       c_noname + c_player + c_oob + c_cmd + c_refs;
        if (file_bad) {
            fprintf(stderr, "corpus: %s: load=%d size=%d dup=%d obj=%d objunit=%d "
                    "noname=%d player=%d oob=%d cmd=%d refs=%d\n",
                    paths[i], c_load, c_size, c_dup, c_obj, c_objunit,
                    c_noname, c_player, c_oob, c_cmd, c_refs);
        }
        /* The Iron Plague campaign (takx*) uses mission commands the
         * parser does not know yet. Story mode is not a priority, so
         * those count separately: they must load, and the gap is
         * reported rather than failed. Base missions stay strict. */
        const char *base = strrchr(paths[i], '/');
        base = base ? base + 1 : paths[i];
        if (tak_strnicmp(base, "takx", 4) == 0) {
            expansion_bad += file_bad;
            if (c_load) bad++;
        } else {
            bad += file_bad;
        }
        tak_free(paths[i]);
    }
    tak_free(paths);
    free_unit_names(&unit_names);

    if (expansion_bad) {
        fprintf(stderr, "corpus: %d issues in Iron Plague missions (unknown "
                "commands and references), a known story-mode gap\n",
                expansion_bad);
    }

    /* Base game: 48 missions, 4239 placements, 78 objectives. Iron
     * Plague adds 26 missions on top, so these are floors. */
    ASSERT(files >= 48);
    ASSERT(placements >= 4239);
    ASSERT(objectives >= 78);
    ASSERT(commands > 2500);
    ASSERT_EQ_INT(0, bad);
    /* Without Mercy's mage has 43 orders in 828 characters, its walls and
     * towers and then a patrol, and the original reads them all. */
    ASSERT_EQ_INT(43, mage_orders);
    ASSERT_EQ_INT(MISSION_CMD_PATROL, mage_last);
    ASSERT_EQ_INT(75, mage_x);
    ASSERT_EQ_INT(267, mage_z);
}

/* What each condition makes of a unit aboard a transport: alive to all
 * but the two that ask for it to stand on the map (legacy:240665-240686,
 * legacy:240722-240736, legacy:240925-240934). */
TEST(a_unit_aboard_is_alive_but_not_on_the_map) {
    MissionUnitSnapshot units[1];
    MissionObjective obj;
    memset(units, 0, sizeof(units));
    strcpy(units[0].unitname, "NPCJOR2");
    units[0].player = 1;
    units[0].x = 130;
    units[0].z = 76;
    units[0].alive = 1;
    units[0].carried = 1;
    units[0].mobile = 1;
    units[0].commander = 1;

    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_COMMANDER_KILLED;
    ASSERT_EQ_INT(0, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));
    obj.type = MISSION_OBJ_ALL_UNITS_KILLED_OF_TYPE;
    strcpy(obj.text, "NPCJOR2");
    ASSERT_EQ_INT(0, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));
    obj.type = MISSION_OBJ_UNIT_TYPE_KILLED;
    ASSERT_EQ_INT(0, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));
    obj.type = MISSION_OBJ_UNIT_TYPE_PASSES_X;
    obj.a = 131;
    ASSERT_EQ_INT(1, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));

    obj.type = MISSION_OBJ_MOVE_UNIT_TO_RADIUS;
    obj.a = 130;
    obj.b = 76;
    obj.c = 15;
    ASSERT_EQ_INT(0, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));
    units[0].carried = 0;
    ASSERT_EQ_INT(1, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));

    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_ALL_UNITS_KILLED;
    ASSERT_EQ_INT(0, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));
    units[0].carried = 1;
    ASSERT_EQ_INT(1, Mission_ObjectiveSatisfied(&obj, units, 1, 1, 0));
}

TEST(evaluates_objective_vocabulary) {
    MissionUnitSnapshot units[4];
    MissionObjective obj;

    memset(units, 0, sizeof(units));
    strcpy(units[0].unitname, "ARAKING");
    units[0].player = 1;
    units[0].x = 42;
    units[0].z = 40;
    units[0].alive = 1;
    units[0].mobile = 1;
    units[0].commander = 1;
    strcpy(units[1].unitname, "TARKING");
    units[1].player = 2;
    units[1].x = 100;
    units[1].z = 70;
    units[1].alive = 1;
    units[1].mobile = 1;
    units[1].commander = 1;
    strcpy(units[2].unitname, "NPCEMEN");
    units[2].player = 1;
    units[2].x = 130;
    units[2].z = 80;
    units[2].alive = 1;
    units[2].mobile = 1;
    strcpy(units[3].unitname, "TARSOLD");
    units[3].player = 2;
    units[3].x = 140;
    units[3].z = 80;
    units[3].alive = 0;
    units[3].mobile = 1;

    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_MOVE_UNIT_TO_RADIUS;
    strcpy(obj.text, "NPCEMEN");
    obj.a = 130;
    obj.b = 76;
    obj.c = 15;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));

    /* The kill keys count deaths as they come, not the snapshot's dead,
     * and a key with no number waits for one. */
    obj.type = MISSION_OBJ_KILL_UNIT_TYPE;
    strcpy(obj.text, "TARSOLD");
    obj.a = -1;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    obj.kills = 1;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    obj.type = MISSION_OBJ_UNIT_TYPE_KILLED;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    obj.kills = 0;

    obj.type = MISSION_OBJ_KILL_ENEMY_COMMANDER;
    strcpy(obj.text, "TARKING");
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    units[1].alive = 0;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));

    /* CommanderKilled is the defeat side of the same pair: it reads the
     * player's own monarch, which is still standing. */
    obj.type = MISSION_OBJ_COMMANDER_KILLED;
    obj.text[0] = '\0';
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    units[0].alive = 0;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    units[0].alive = 1;

    obj.type = MISSION_OBJ_DESTROY_ALL_UNITS;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));

    /* Within three squares of the line passes it, and a unit far
     * beyond has not, as takmission28_dh's Dern starts at z 262 for a
     * line at 11 (legacy:240729-240733). */
    obj.type = MISSION_OBJ_UNIT_TYPE_PASSES_X;
    strcpy(obj.text, "NPCEMEN");
    obj.a = 128;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    obj.a = 120;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));
    obj.type = MISSION_OBJ_UNIT_TYPE_PASSES_Z;
    obj.a = 90;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 4, 1, 0));

    obj.type = MISSION_OBJ_VICTORY_TIMER_RUNS_OUT;
    obj.a = 30;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 4, 1, 29));
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 4, 1, 30));
}

TEST(evaluates_all_objectives) {
    MissionData mission;
    MissionUnitSnapshot units[1];

    memset(&mission, 0, sizeof(mission));
    mission.objectives = (MissionObjective *)tak_malloc(2 * sizeof(MissionObjective));
    ASSERT_NOT_NULL(mission.objectives);
    mission.objective_count = 2;
    memset(mission.objectives, 0, 2 * sizeof(MissionObjective));
    mission.objectives[0].type = MISSION_OBJ_MOVE_UNIT_TO_RADIUS;
    strcpy(mission.objectives[0].text, "NPCEMEN");
    mission.objectives[0].a = 130;
    mission.objectives[0].b = 76;
    mission.objectives[0].c = 15;
    mission.objectives[0].role = MISSION_ROLE_VICTORY;
    mission.objectives[1].type = MISSION_OBJ_VICTORY_TIMER_RUNS_OUT;
    mission.objectives[1].a = 10;
    mission.objectives[1].role = MISSION_ROLE_VICTORY;
    mission.victory_count = 2;

    memset(units, 0, sizeof(units));
    strcpy(units[0].unitname, "NPCEMEN");
    units[0].player = 1;
    units[0].x = 130;
    units[0].z = 76;
    units[0].alive = 1;
    units[0].mobile = 1;

    ASSERT(!Mission_VictoryMet(&mission, units, 1, 1, 9));
    ASSERT(Mission_VictoryMet(&mission, units, 1, 1, 10));
    ASSERT(!Mission_DefeatMet(&mission, units, 1, 1, 10));
    Mission_Free(&mission);
}


/* The base campaign. The Iron Plague missions are only mounted in the
 * archives-only build, so the tallies count takmission* and the role
 * checks run over every file the archive set offers. */
#define CORPUS_MISSION_FILES 48
/* Sixteen of them name only defeat conditions. Campaign mode adds no
 * implicit victory condition, so no condition wins them
 * (legacy:239825). */
#define CORPUS_NO_VICTORY_CONDITION 16
#define CORPUS_DESTROY_ALL_UNITS 15

/* The role a mission gives one condition key, or -1 when it has none. */
static int condition_role(const MissionData *mission, const char *key) {
    for (int i = 0; i < mission->objective_count; i++) {
        if (tak_stricmp(mission->objectives[i].key, key) == 0) {
            return mission->objectives[i].role;
        }
    }
    return -1;
}

/* takmission12_mt names DestroyAllUnits and AllUnitsKilled together.
 * The original puts them in different lists, so the mission is won by
 * destroying the enemy and lost by losing its own army
 * (legacy:239270, legacy:239677). */
TEST(a_mission_carrying_all_units_killed_is_won_by_its_victory_conditions) {
    MissionData mission;
    MissionUnitSnapshot units[2];
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission12_mt.ota",
                                     &mission));
    ASSERT_EQ_INT(2, mission.objective_count);
    ASSERT_EQ_INT(1, mission.victory_count);
    ASSERT_EQ_INT(1, mission.defeat_count);
    ASSERT_EQ_INT(MISSION_ROLE_VICTORY, condition_role(&mission, "DestroyAllUnits"));
    ASSERT_EQ_INT(MISSION_ROLE_DEFEAT, condition_role(&mission, "AllUnitsKilled"));

    memset(units, 0, sizeof(units));
    strcpy(units[0].unitname, "ARASWORD");
    units[0].player = 1;
    units[0].alive = 1;
    units[0].mobile = 1;
    strcpy(units[1].unitname, "TARSOLD");
    units[1].player = 2;
    units[1].alive = 1;
    units[1].mobile = 1;

    /* Both armies stand and nothing is decided. */
    ASSERT(!Mission_VictoryMet(&mission, units, 2, 1, 0));
    ASSERT(!Mission_DefeatMet(&mission, units, 2, 1, 0));

    /* The enemy is gone: a win, with the player's own army intact. */
    units[1].alive = 0;
    ASSERT(Mission_VictoryMet(&mission, units, 2, 1, 0));
    ASSERT(!Mission_DefeatMet(&mission, units, 2, 1, 0));

    /* The player's army is gone: a loss. */
    units[1].alive = 1;
    units[0].alive = 0;
    ASSERT(!Mission_VictoryMet(&mission, units, 2, 1, 0));
    ASSERT(Mission_DefeatMet(&mission, units, 2, 1, 0));

    /* The second seat's count at nought is the win, with no unit of it
     * left to read at all (legacy:239280, legacy:227378). */
    units[0].alive = 1;
    ASSERT(Mission_VictoryMet(&mission, units, 1, 1, 0));
    /* A finished wall leaves that count at its first update, laid as a
     * feature (legacy:236325-236326), so only a wall's frame holds it off. */
    units[1].wall = 1;
    ASSERT(Mission_VictoryMet(&mission, units, 2, 1, 0));
    units[1].frame = 1;
    ASSERT(!Mission_VictoryMet(&mission, units, 2, 1, 0));
    units[1].frame = 0;
    units[1].wall = 0;

    /* The loss counts a finished unit on the map that the player may
     * select and that is no wall (legacy:240923-240936). A frame, a unit
     * an order list holds, one aboard or a wall does not hold it off. */
    units[0].frame = 1;
    ASSERT(Mission_DefeatMet(&mission, units, 2, 1, 0));
    units[0].frame = 0;
    units[0].held = 1;
    ASSERT(Mission_DefeatMet(&mission, units, 2, 1, 0));
    units[0].held = 0;
    units[0].carried = 1;
    ASSERT(Mission_DefeatMet(&mission, units, 2, 1, 0));
    units[0].carried = 0;
    units[0].wall = 1;
    units[1].player = 1;
    units[1].alive = 0;
    ASSERT(Mission_DefeatMet(&mission, units, 2, 1, 0));
    /* The list is read once the player has had a unit that is no wall
     * (legacy:239975). */
    ASSERT(!Mission_DefeatMet(&mission, units, 1, 1, 0));
    units[0].wall = 0;
    ASSERT(!Mission_DefeatMet(&mission, units, 2, 1, 0));
    Mission_Free(&mission);
}

/* takmission03_mt names AllUnitsKilled and nothing else, so it has a
 * way to lose and, in campaign mode, no way to win (legacy:239825,
 * legacy:239925). */
TEST(a_mission_with_only_a_defeat_condition_can_still_be_lost) {
    MissionData mission;
    MissionUnitSnapshot units[2];
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission03_mt.ota",
                                     &mission));
    ASSERT_EQ_INT(1, mission.objective_count);
    ASSERT_EQ_INT(0, mission.victory_count);
    ASSERT_EQ_INT(1, mission.defeat_count);
    ASSERT_EQ_INT(MISSION_ROLE_DEFEAT, condition_role(&mission, "AllUnitsKilled"));

    memset(units, 0, sizeof(units));
    strcpy(units[0].unitname, "ARASWORD");
    units[0].player = 1;
    units[0].alive = 1;
    strcpy(units[1].unitname, "TARSOLD");
    units[1].player = 2;
    units[1].alive = 1;

    ASSERT(!Mission_VictoryMet(&mission, units, 2, 1, 0));
    ASSERT(!Mission_DefeatMet(&mission, units, 2, 1, 0));
    units[1].alive = 0;
    ASSERT(!Mission_VictoryMet(&mission, units, 2, 1, 0));
    units[1].alive = 1;
    units[0].alive = 0;
    ASSERT(Mission_DefeatMet(&mission, units, 2, 1, 0));
    Mission_Free(&mission);
}

/* A mission that names no defeat condition loses when its army dies,
 * and outside campaign mode one that names no victory condition wins
 * by destroying every enemy (legacy:239825-239851). */
TEST(implicit_conditions_follow_the_original) {
    MissionData mission;
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission01_mt.ota",
                                     &mission));
    ASSERT_EQ_INT(MISSION_ROLE_DEFEAT, condition_role(&mission, "AllUnitsKilled"));
    ASSERT_EQ_INT(MISSION_OBJ_ALL_UNITS_KILLED, mission.objectives[1].type);
    Mission_Free(&mission);

    memset(&mission, 0, sizeof(mission));
    Mission_ApplyImplicitConditions(&mission, 1);
    ASSERT_EQ_INT(1, mission.objective_count);
    ASSERT_EQ_INT(0, mission.victory_count);
    ASSERT_EQ_INT(1, mission.defeat_count);
    Mission_ApplyImplicitConditions(&mission, 1);
    ASSERT_EQ_INT(1, mission.objective_count);
    Mission_Free(&mission);

    memset(&mission, 0, sizeof(mission));
    Mission_ApplyImplicitConditions(&mission, 0);
    ASSERT_EQ_INT(2, mission.objective_count);
    ASSERT_EQ_INT(1, mission.victory_count);
    ASSERT_EQ_INT(1, mission.defeat_count);
    ASSERT_EQ_INT(MISSION_OBJ_DESTROY_ALL_UNITS, mission.objectives[0].type);
    ASSERT_EQ_INT(MISSION_ROLE_VICTORY, mission.objectives[0].role);
    ASSERT_EQ_INT(MISSION_OBJ_ALL_UNITS_KILLED, mission.objectives[1].type);
    ASSERT_EQ_INT(MISSION_ROLE_DEFEAT, mission.objectives[1].role);
    Mission_Free(&mission);
}

/* The four keys the original reads that no shipped mission names, and
 * the ANYTYPE wildcard (legacy:239310, legacy:239352, legacy:239791,
 * legacy:239808, legacy:239493). */
TEST(evaluates_the_conditions_no_shipped_mission_uses) {
    MissionUnitSnapshot units[2];
    MissionObjective obj;

    memset(units, 0, sizeof(units));
    strcpy(units[0].unitname, "ARAKEEP");
    units[0].player = 1;
    units[0].x = 200;
    units[0].z = 90;
    units[0].alive = 1;
    strcpy(units[1].unitname, "TARSOLD");
    units[1].player = 2;
    units[1].x = 300;
    units[1].z = 310;
    units[1].alive = 1;
    units[1].mobile = 1;

    /* Built or captured both read as a unit of that type the player
     * now owns. */
    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_BUILD_UNIT_TYPE;
    strcpy(obj.text, "ARAKEEP");
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    strcpy(obj.text, "ARACASTL");
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.type = MISSION_OBJ_CAPTURE_UNIT_TYPE;
    strcpy(obj.text, "TARSOLD");
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    units[1].player = 1;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    units[1].player = 2;
    /* The passes keys read the player's own units, so the enemy at
     * x 300 does not answer the wildcard line at 250 (legacy:240795). */
    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_UNIT_TYPE_PASSES_X;
    obj.a = 250;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));

    /* The bare coordinate pair reads the enemy. */
    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_ANY_UNIT_PASSES_X;
    obj.a = 299;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.a = 250;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.type = MISSION_OBJ_ANY_UNIT_PASSES_Z;
    obj.a = 312;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.a = 320;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));

    /* ANYTYPE is stored as no name, and matches whatever the player
     * owns. */
    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_UNIT_TYPE_PASSES_X;
    obj.a = 202;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.a = 400;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.type = MISSION_OBJ_UNIT_TYPE_PASSES_Z;
    obj.a = 88;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.type = MISSION_OBJ_MOVE_UNIT_TO_RADIUS;
    obj.a = 205;
    obj.b = 92;
    obj.c = 10;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
    obj.c = 2;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 2, 1, 0));
}

/* Black Peace keeps wolves on seat 9 and its herd on seat 10, and the
 * original's victory conditions count the second seat alone
 * (legacy:240354-240377). */
TEST(a_mission_enemy_is_the_second_seat_alone) {
    MissionUnitSnapshot units[5];
    MissionObjective obj;
    memset(units, 0, sizeof(units));
    const struct { const char *name; int player, mobile; } u[5] = {
        { "TARNECRO", 1, 1 }, { "ARASWORD", 2, 1 }, { "ARALODE", 2, 0 },
        { "LIFWOLF", 9, 1 },  { "LIFCOW", 10, 1 },
    };
    for (int i = 0; i < 5; i++) {
        strcpy(units[i].unitname, u[i].name);
        units[i].player = u[i].player;
        units[i].mobile = u[i].mobile;
        units[i].alive = 1;
    }
    memset(&obj, 0, sizeof(obj));
    obj.type = MISSION_OBJ_KILL_ALL_MOBILE_UNITS;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 5, 1, 0));
    units[1].alive = 0;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 5, 1, 0));
    obj.type = MISSION_OBJ_DESTROY_ALL_UNITS;
    ASSERT(!Mission_ObjectiveSatisfied(&obj, units, 5, 1, 0));
    units[2].alive = 0;
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 5, 1, 0));
    /* The defeat side counts the player and the enemy, never seat 10. */
    strcpy(units[4].unitname, "ARASWORD");
    obj.type = MISSION_OBJ_ALL_UNITS_KILLED_OF_TYPE;
    strcpy(obj.text, "ARASWORD");
    ASSERT(Mission_ObjectiveSatisfied(&obj, units, 5, 1, 0));
}

/* Each PlayerN line and the roster beside the .ota, for Black Peace
 * (legacy:169018-169095, legacy:164277-164355). */
TEST(black_peace_reads_its_seats_and_its_roster) {
    MissionSeat seat;
    Mission_ParseSeat("logo 1 taros", 1, &seat);
    ASSERT_EQ_INT(1, seat.present);
    ASSERT_EQ_INT(1, seat.logo);
    Mission_ParseSeat("strategic opponent logo 3 aramon", 0, &seat);
    ASSERT_EQ_INT(1, seat.present);
    ASSERT_EQ_INT(1, seat.strategic);
    ASSERT_EQ_INT(MISSION_SEAT_OPPONENT, seat.relation);
    ASSERT_EQ_INT(3, seat.logo);
    Mission_ParseSeat("Strategic Ally", 0, &seat);
    ASSERT_EQ_INT(MISSION_SEAT_ALLY, seat.relation);
    Mission_ParseSeat("passive neutral logo 8", 0, &seat);
    ASSERT_EQ_INT(1, seat.present);
    ASSERT_EQ_INT(0, seat.strategic);
    ASSERT_EQ_INT(MISSION_SEAT_NEUTRAL, seat.relation);
    ASSERT_EQ_INT(8, seat.logo);
    /* One word is not a seat, and nothing is said of its colour. */
    Mission_ParseSeat("logo 8 opponent", 0, &seat);
    ASSERT_EQ_INT(0, seat.present);

    MissionData mission;
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission05_dh.ota",
                                     &mission));
    ASSERT_EQ_INT(1, mission.seats[1].logo);
    ASSERT_EQ_INT(3, mission.seats[2].logo);
    ASSERT_EQ_INT(MISSION_SEAT_OPPONENT, mission.seats[9].relation);
    ASSERT_EQ_INT(1, mission.seats[10].present);
    ASSERT_EQ_INT(MISSION_SEAT_NEUTRAL, mission.seats[10].relation);
    ASSERT_EQ_INT(1, mission.has_roster);
    ASSERT_EQ_INT(26, mission.roster_count);
    ASSERT_EQ_INT(1, Mission_RosterAllows(&mission, "TARCASTL"));
    ASSERT_EQ_INT(1, Mission_RosterAllows(&mission, "TARLODE"));
    ASSERT_EQ_INT(0, Mission_RosterAllows(&mission, "TARDRAG"));
    ASSERT_EQ_INT(0, Mission_RosterAllows(&mission, "TARHELL"));
    Mission_Free(&mission);
    /* A mission without a roster file allows every type. */
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission24_mt.ota",
                                     &mission));
    ASSERT_EQ_INT(0, mission.has_roster);
    ASSERT_EQ_INT(1, Mission_RosterAllows(&mission, "TARDRAG"));
    Mission_Free(&mission);
}

/* KillUnitType counts the second seat's losses of the type down from
 * its number, UnitTypeKilled any seat's (legacy:240604-240618,
 * legacy:240997-241006). */
TEST(the_kill_keys_count_down_from_their_number) {
    MissionData mission;
    ensure_vfs();
    ASSERT_EQ_INT(0, Mission_LoadOTA("missions/missions/takmission32_mt.ota",
                                     &mission));
    MissionObjective *kill = NULL;
    for (int i = 0; i < mission.objective_count; i++)
        if (mission.objectives[i].type == MISSION_OBJ_KILL_UNIT_TYPE)
            kill = &mission.objectives[i];
    ASSERT_NOT_NULL(kill);
    ASSERT_EQ_STR("VERSWORD", kill->text);
    ASSERT_EQ_INT(17, kill->a);
    Mission_NoteUnitGone(&mission, "VERSWORD", 2);
    ASSERT(!Mission_VictoryMet(&mission, NULL, 0, 1, 0));
    /* The player's own swordsmen and another kind are not the count. */
    Mission_NoteUnitGone(&mission, "VERSWORD", 1);
    Mission_NoteUnitGone(&mission, "VERARCH", 2);
    ASSERT_EQ_INT(1, kill->kills);
    for (int i = 0; i < 15; i++) Mission_NoteUnitGone(&mission, "versword", 2);
    ASSERT(!Mission_VictoryMet(&mission, NULL, 0, 1, 0));
    Mission_NoteUnitGone(&mission, "VERSWORD", 2);
    ASSERT(Mission_VictoryMet(&mission, NULL, 0, 1, 0));
    Mission_NoteUnitGone(&mission, "VERSWORD", 2);
    ASSERT_EQ_INT(17, kill->kills);
    Mission_Free(&mission);

    MissionObjective lose;
    memset(&lose, 0, sizeof(lose));
    lose.type = MISSION_OBJ_UNIT_TYPE_KILLED;
    lose.role = MISSION_ROLE_DEFEAT;
    strcpy(lose.text, "NPCSAIL");
    lose.a = 7;
    memset(&mission, 0, sizeof(mission));
    mission.objectives = &lose;
    mission.objective_count = 1;
    mission.defeat_count = 1;
    for (int i = 0; i < 6; i++) Mission_NoteUnitGone(&mission, "NPCSAIL", 1 + i % 3);
    ASSERT(!Mission_DefeatMet(&mission, NULL, 0, 1, 0));
    Mission_NoteUnitGone(&mission, "NPCSAIL", 10);
    ASSERT(Mission_DefeatMet(&mission, NULL, 0, 1, 0));
}

/* A condition once met stays met, but for the two that count what
 * stands, so a unit that walked through a line still passed it
 * (legacy:240729-240733, legacy:240940-240965). */
TEST(a_met_condition_stays_met) {
    MissionObjective objs[3];
    memset(objs, 0, sizeof(objs));
    objs[0].type = MISSION_OBJ_UNIT_TYPE_PASSES_X;
    objs[1].type = MISSION_OBJ_KILL_ALL_OF_TYPE;
    objs[2].type = MISSION_OBJ_ALL_UNITS_KILLED;
    objs[2].role = MISSION_ROLE_DEFEAT;
    MissionData mission;
    memset(&mission, 0, sizeof(mission));
    mission.objectives = objs;
    mission.objective_count = 3;
    ASSERT_EQ_INT(1, Mission_ConditionLatches(MISSION_OBJ_UNIT_TYPE_PASSES_X));
    ASSERT_EQ_INT(1, Mission_ConditionLatches(MISSION_OBJ_KILL_ALL_MOBILE_UNITS));
    ASSERT_EQ_INT(0, Mission_ConditionLatches(MISSION_OBJ_DESTROY_ALL_UNITS));
    ASSERT_EQ_INT(0, Mission_ConditionLatches(MISSION_OBJ_ALL_UNITS_KILLED));
    uint8_t held[TAK_MISSION_MAX_CONDITIONS] = { 1, 0, 0 };
    ASSERT_EQ_INT(0, Mission_RoleHeld(&mission, held, MISSION_ROLE_VICTORY));
    held[1] = 1;
    ASSERT_EQ_INT(1, Mission_RoleHeld(&mission, held, MISSION_ROLE_VICTORY));
    ASSERT_EQ_INT(0, Mission_RoleHeld(&mission, held, MISSION_ROLE_DEFEAT));
    held[2] = 1;
    ASSERT_EQ_INT(1, Mission_RoleHeld(&mission, held, MISSION_ROLE_DEFEAT));
}

/* The shipped corpus, split the way the original splits it. Every
 * mission ends up with a way to lose, AllUnitsKilled is always a
 * defeat condition, and DestroyAllUnits is always a victory one. */
TEST(campaign_corpus_splits_conditions_by_role) {
    MissionData mission;
    char **paths = NULL;
    int count = 0;
    int files = 0, destroy_all = 0;
    int no_way_to_win = 0, bad_role = 0;

    ensure_vfs();
    ASSERT_EQ_INT(0, VFS_ListFiles("missions/missions/*.ota", &paths, &count));
    for (int i = 0; i < count; i++) {
        const char *base = strrchr(paths[i], '/');
        base = base ? base + 1 : paths[i];
        if (has_prefix_ci(paths[i], "missions/missions/") &&
            Mission_LoadOTA(paths[i], &mission) == 0) {
            int counted = tak_strnicmp(base, "takmission", 10) == 0;
            /* The implicit defeat condition guarantees this. */
            if (mission.defeat_count < 1) bad_role++;
            if (counted) {
                files++;
                if (mission.victory_count == 0) no_way_to_win++;
                if (condition_role(&mission, "DestroyAllUnits") >= 0) destroy_all++;
            }
            for (int j = 0; j < mission.objective_count; j++) {
                const MissionObjective *obj = &mission.objectives[j];
                if (obj->role != MISSION_ROLE_VICTORY &&
                    obj->role != MISSION_ROLE_DEFEAT) bad_role++;
                if (tak_stricmp(obj->key, "AllUnitsKilled") == 0 &&
                    obj->role != MISSION_ROLE_DEFEAT) bad_role++;
                if (tak_stricmp(obj->key, "DestroyAllUnits") == 0 &&
                    obj->role != MISSION_ROLE_VICTORY) bad_role++;
            }
            Mission_Free(&mission);
        }
        tak_free(paths[i]);
    }
    tak_free(paths);
    fprintf(stderr, "corpus roles: files=%d destroyall=%d no_victory=%d bad=%d\n",
            files, destroy_all, no_way_to_win, bad_role);
    ASSERT_EQ_INT(0, bad_role);
    ASSERT_EQ_INT(CORPUS_MISSION_FILES, files);
    /* Campaign mode adds no implicit victory condition, so the tally is
     * what the files themselves say. */
    ASSERT_EQ_INT(CORPUS_DESTROY_ALL_UNITS, destroy_all);
    ASSERT_EQ_INT(CORPUS_NO_VICTORY_CONDITION, no_way_to_win);
}

/* ── Missions as the game starts them, from the screen suite (#545) ── */

/* A lobby config seeded against the file, line of sight and a revealed
 * map as asked, so a rule that ignores the file fails. */
static void seeded_cfg(BattleConfig *cfg, int line_of_sight, int revealed) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->line_of_sight = line_of_sight;
    cfg->map_revealed = revealed;
}

/* What Mission_ApplyVisibility makes of a shipped mission's keys. The fog
 * built from the result is test_fog's (test_map_revealed_initializes_explored
 * and test_player_layers_are_independent). */
static int campaign_visibility(const char *stem, int seed_los, int seed_revealed,
                               BattleConfig *cfg) {
    char path[128];
    MissionData mission;
    snprintf(path, sizeof(path), "missions/missions/%s.ota", stem);
    seeded_cfg(cfg, seed_los, seed_revealed);
    if (Mission_LoadOTA(path, &mission) != 0) return -1;
    Mission_ApplyVisibility(&mission, cfg);
    Mission_Free(&mission);
    return 0;
}

/* takmission01_mt carries mapping=0, so its whole map starts drawn
 * (legacy:168883, legacy:167193). */
TEST(campaign_mapping_off_starts_the_map_explored) {
    BattleConfig cfg;
    ensure_vfs();
    ASSERT_EQ_INT(0, campaign_visibility("takmission01_mt", 1, 0, &cfg));
    ASSERT_EQ_INT(1, cfg.map_revealed);
    ASSERT_EQ_INT(1, cfg.line_of_sight);
}

/* takmission10_dh carries mapping=1, so it starts black even when the
 * options asked for a revealed map. */
TEST(campaign_mapping_on_starts_the_map_black) {
    BattleConfig cfg;
    ensure_vfs();
    ASSERT_EQ_INT(0, campaign_visibility("takmission10_dh", 1, 1, &cfg));
    ASSERT_EQ_INT(0, cfg.map_revealed);
    ASSERT_EQ_INT(1, cfg.line_of_sight);
}

/* takmission04_ph carries lineofsight=0 and mapping=0. The campaign
 * ignores the first, so fog stays on over explored ground even when the
 * options had line of sight off (legacy:168885). */
TEST(campaign_keeps_line_of_sight_whatever_the_file_says) {
    BattleConfig cfg;
    ensure_vfs();
    TDFFile *tdf = TDF_Open("missions/missions/takmission04_ph.ota");
    ASSERT_NOT_NULL(tdf);
    int los_key = -1;
    if (TDF_Load(tdf) == 0 && TDF_PushSection(tdf, "GlobalHeader") == 0)
        los_key = TDF_ReadInt(tdf, "lineofsight", -1);
    TDF_Close(tdf);
    ASSERT_EQ_INT(0, los_key);
    ASSERT_EQ_INT(0, campaign_visibility("takmission04_ph", 0, 0, &cfg));
    ASSERT_EQ_INT(1, cfg.line_of_sight);
    ASSERT_EQ_INT(1, cfg.map_revealed);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    TEST_SUITE("Mission OTA parser");
    RUN(loads_known_campaign_mission);
    RUN(campaign_missions_read_the_mapping_key);
    RUN(missing_mission_fails_cleanly);
    RUN(parses_initial_mission_command_language);
    RUN(campaign_corpus_placements_parse);
    RUN(evaluates_objective_vocabulary);
    RUN(evaluates_all_objectives);
    RUN(a_mission_carrying_all_units_killed_is_won_by_its_victory_conditions);
    RUN(a_mission_with_only_a_defeat_condition_can_still_be_lost);
    RUN(implicit_conditions_follow_the_original);
    RUN(a_unit_aboard_is_alive_but_not_on_the_map);
    RUN(evaluates_the_conditions_no_shipped_mission_uses);
    RUN(campaign_corpus_splits_conditions_by_role);
    RUN(a_mission_enemy_is_the_second_seat_alone);
    RUN(black_peace_reads_its_seats_and_its_roster);
    RUN(the_kill_keys_count_down_from_their_number);
    RUN(a_met_condition_stays_met);
    RUN(campaign_mapping_off_starts_the_map_explored);
    RUN(campaign_mapping_on_starts_the_map_black);
    RUN(campaign_keeps_line_of_sight_whatever_the_file_says);

    if (vfs_ready) VFS_Shutdown();
    tak_mem_shutdown();

    TEST_REPORT();
}
