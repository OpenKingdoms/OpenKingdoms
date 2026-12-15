/*
 * test_hpi_vfs.c -- Tests for the VFS layer over HPI archives + loose files.
 *
 * Uses real game data at TAK_GAME_DIR for integration tests.
 * Also tests loose file fallback by creating temporary files on disk.
 */

#include "tak_modset.h"
#include "tak_data_fingerprint.h"
#include "test_framework.h"
#include "test_hpi_builder.h"
#include "tak_hpi.h"
#include "tak_util.h"
#include "tak_memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>  /* _mkdir on Windows */
#else
#include <unistd.h>  /* rmdir, unlink */
#include <sys/stat.h>
#endif

/* Portable single-dir mkdir helper for tests. Ignores EEXIST failures. */
static int tak_test_mkdir(const char *path) {
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

/* Portable rmdir shim: rmdir on POSIX, _rmdir on Windows. */
static int tak_test_rmdir(const char *path) {
#ifdef _WIN32
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif

/* ═══════════════════════════════════════════════════════════════════
 *  Helpers
 * ═══════════════════════════════════════════════════════════════════ */

static int game_dir_exists(void) {
    struct stat st;
    return stat(TAK_GAME_DIR, &st) == 0;
}

/* Ensure VFS is shut down before each test that needs a fresh state */
static void ensure_clean_vfs(void) {
    VFS_Shutdown();
}

static const char *LOOSE_DIR = "test_vfs_loose_tmp";
static const char *LOOSE_FILE_RELATIVE = "testfile.txt";
static const char *LOOSE_FILE_CONTENT = "hello from loose dir";

static void create_loose_dir(void) {
    tak_test_mkdir(LOOSE_DIR);
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LOOSE_DIR, LOOSE_FILE_RELATIVE);
    FILE *fp = fopen(path, "wb");
    if (fp) {
        fwrite(LOOSE_FILE_CONTENT, 1, strlen(LOOSE_FILE_CONTENT), fp);
        fclose(fp);
    }
}

static void remove_loose_dir(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LOOSE_DIR, LOOSE_FILE_RELATIVE);
    remove(path);
    tak_test_rmdir(LOOSE_DIR);
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS_Init / VFS_Shutdown basics
 * ═══════════════════════════════════════════════════════════════════ */

TEST(init_null_game_dir_fails) {
    ensure_clean_vfs();
    ASSERT_EQ_INT(-1, VFS_Init(NULL, NULL));
}

TEST(init_nonexistent_dir_fails) {
    ensure_clean_vfs();
    ASSERT_EQ_INT(-1, VFS_Init("nonexistent_dir_xyz_999", NULL));
}

TEST(init_dir_with_no_hpi_files_fails) {
    ensure_clean_vfs();
    create_loose_dir();
    int r = VFS_Init(LOOSE_DIR, NULL);
    remove_loose_dir();
    ASSERT_EQ_INT(-1, r);
}

/* A build configured with TAK_DATA_DIR set to nothing hands "" to
 * VFS_Init. Taken as a folder, that was a loose file root of "" and a
 * listing walked the drive until ctest gave up. It means no folder. */
TEST(init_with_an_empty_data_dir_is_init_with_none) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, ""));
    char **paths = NULL;
    int count = 0;
    /* What the battle load lists first. It must come back, from the
     * archives, without a walk of the disk. */
    int rc = VFS_ListFiles("data/canbuild/arabuild/*.tdf", &paths, &count);
    ASSERT_EQ_INT(0, rc);
    ASSERT(count > 0);
    for (int i = 0; i < count; i++) tak_free(paths[i]);
    tak_free(paths);
    VFS_Shutdown();
    /* And an empty game folder is no folder at all. */
    ASSERT_EQ_INT(-1, VFS_Init("", NULL));
}

TEST(init_valid_game_dir_succeeds) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    VFS_Shutdown();
}

TEST(init_double_init_fails) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int r = VFS_Init(TAK_GAME_DIR, NULL);
    VFS_Shutdown();
    ASSERT_EQ_INT(-1, r);
}

TEST(shutdown_then_reinit_succeeds) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    VFS_Shutdown();
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    VFS_Shutdown();
}

TEST(shutdown_without_init_does_not_crash) {
    ensure_clean_vfs();
    VFS_Shutdown();
}

/* The UI tests close a VFS a failed test left open; they need to ask. */
TEST(is_initialized_follows_init_and_shutdown) {
    ensure_clean_vfs();
    ASSERT_EQ_INT(0, VFS_IsInitialized());
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    ASSERT_EQ_INT(1, VFS_IsInitialized());
    VFS_Shutdown();
    ASSERT_EQ_INT(0, VFS_IsInitialized());
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS_GetArchiveCount
 * ═══════════════════════════════════════════════════════════════════ */

TEST(archive_count_is_zero_before_init) {
    ensure_clean_vfs();
    ASSERT_EQ_INT(0, VFS_GetArchiveCount());
}

TEST(archive_count_matches_hpi_files) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int count = VFS_GetArchiveCount();
    VFS_Shutdown();
    ASSERT(count >= 10);  /* TAK has 16 HPIs */
    ASSERT(count <= 400); /* plus any .ufo and the Maps map packs */
}

TEST(archive_count_is_zero_after_shutdown) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    VFS_Shutdown();
    ASSERT_EQ_INT(0, VFS_GetArchiveCount());
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS_FileExists
 * ═══════════════════════════════════════════════════════════════════ */

TEST(file_exists_returns_0_for_known_file) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int r = VFS_FileExists("gamedata/sidedata.tdf");
    VFS_Shutdown();
    ASSERT_EQ_INT(0, r);
}

TEST(file_exists_returns_neg1_for_missing_file) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int r = VFS_FileExists("nonexistent/file.xyz");
    VFS_Shutdown();
    ASSERT_EQ_INT(-1, r);
}

TEST(file_exists_is_case_insensitive) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int r = VFS_FileExists("GAMEDATA/SIDEDATA.TDF");
    VFS_Shutdown();
    ASSERT_EQ_INT(0, r);
}

TEST(file_exists_normalizes_backslashes) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int r = VFS_FileExists("gamedata\\sidedata.tdf");
    VFS_Shutdown();
    ASSERT_EQ_INT(0, r);
}

TEST(file_exists_null_path_returns_neg1) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    int r = VFS_FileExists(NULL);
    VFS_Shutdown();
    ASSERT_EQ_INT(-1, r);
}

TEST(file_exists_without_init_returns_neg1) {
    ensure_clean_vfs();
    ASSERT_EQ_INT(-1, VFS_FileExists("gamedata/sidedata.tdf"));
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS_ReadFile
 * ═══════════════════════════════════════════════════════════════════ */

TEST(readfile_reads_known_file) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile("gamedata/sidedata.tdf", &data, &size);
    VFS_Shutdown();
    ASSERT_EQ_INT(0, r);
    ASSERT_NOT_NULL(data);
    ASSERT(size > 100);

    VFS_FreeBuffer(data);
}

TEST(readfile_returns_neg1_for_missing_file) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile("nonexistent/file.xyz", &data, &size);
    VFS_Shutdown();
    ASSERT_EQ_INT(-1, r);
}

TEST(readfile_null_path_returns_neg1) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile(NULL, &data, &size);
    VFS_Shutdown();
    ASSERT_EQ_INT(-1, r);
}

TEST(readfile_without_init_returns_neg1) {
    ensure_clean_vfs();
    void *data = NULL;
    uint32_t size = 0;
    ASSERT_EQ_INT(-1, VFS_ReadFile("gamedata/sidedata.tdf", &data, &size));
}

TEST(readfile_same_file_twice_gives_identical_data) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    void *data1 = NULL, *data2 = NULL;
    uint32_t size1 = 0, size2 = 0;
    VFS_ReadFile("gamedata/sidedata.tdf", &data1, &size1);
    VFS_ReadFile("gamedata/sidedata.tdf", &data2, &size2);
    VFS_Shutdown();

    ASSERT_EQ_INT((int)size1, (int)size2);
    ASSERT(memcmp(data1, data2, size1) == 0);

    VFS_FreeBuffer(data1);
    VFS_FreeBuffer(data2);
}

TEST(readfile_returns_nonzero_size) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile("gamedata/sidedata.tdf", &data, &size);
    VFS_Shutdown();
    ASSERT_EQ_INT(0, r);
    ASSERT(size > 0);
    VFS_FreeBuffer(data);
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS_ListFiles
 * ═══════════════════════════════════════════════════════════════════ */

TEST(listfiles_finds_matching_files) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    char **paths = NULL;
    int count = 0;
    int r = VFS_ListFiles("gamedata/*", &paths, &count);
    VFS_Shutdown();

    ASSERT_EQ_INT(0, r);
    ASSERT(count > 0);

    for (int i = 0; i < count; i++) {
        ASSERT_NOT_NULL(paths[i]);
        ASSERT(tak_strnicmp(paths[i], "gamedata/", 9) == 0);
        tak_free(paths[i]);
    }
    tak_free(paths);
}

TEST(listfiles_no_matches_returns_0_count) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    char **paths = NULL;
    int count = 0;
    int r = VFS_ListFiles("zzz_nonexistent_pattern_zzz/*", &paths, &count);
    VFS_Shutdown();

    ASSERT_EQ_INT(0, r);
    ASSERT_EQ_INT(0, count);
    ASSERT_NULL(paths);
}

TEST(listfiles_deduplicates_across_archives) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    char **paths = NULL;
    int count = 0;
    int r = VFS_ListFiles("gamedata/*", &paths, &count);
    VFS_Shutdown();

    ASSERT_EQ_INT(0, r);

    /* Check no duplicates (case-insensitive) */
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (tak_stricmp(paths[i], paths[j]) == 0) {
                printf("FAIL\n    duplicate: %s\n", paths[i]);
                for (int k = 0; k < count; k++) tak_free(paths[k]);
                tak_free(paths);
                _tf_fail_count++;
                _tf_current_failed = 1;
                return;
            }
        }
    }

    for (int i = 0; i < count; i++) tak_free(paths[i]);
    tak_free(paths);
}

TEST(listfiles_null_pattern_returns_neg1) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));

    char **paths = NULL;
    int count = 0;
    int r = VFS_ListFiles(NULL, &paths, &count);
    VFS_Shutdown();

    ASSERT_EQ_INT(-1, r);
}

TEST(listfiles_without_init_returns_neg1) {
    ensure_clean_vfs();
    char **paths = NULL;
    int count = 0;
    ASSERT_EQ_INT(-1, VFS_ListFiles("gamedata/*", &paths, &count));
}

/* ═══════════════════════════════════════════════════════════════════
 *  Loose file fallback (flat and recursive)
 * ═══════════════════════════════════════════════════════════════════ */

static void create_nested_loose_dir(void) {
    tak_test_mkdir(LOOSE_DIR);
    tak_test_mkdir("test_vfs_loose_tmp/subdir");
    tak_test_mkdir("test_vfs_loose_tmp/subdir/deep");

    FILE *fp;
    fp = fopen("test_vfs_loose_tmp/top.txt", "wb");
    if (fp) { fprintf(fp, "top"); fclose(fp); }
    fp = fopen("test_vfs_loose_tmp/subdir/mid.txt", "wb");
    if (fp) { fprintf(fp, "mid"); fclose(fp); }
    fp = fopen("test_vfs_loose_tmp/subdir/deep/bottom.txt", "wb");
    if (fp) { fprintf(fp, "bottom"); fclose(fp); }

    /* Also create the standard test file */
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LOOSE_DIR, LOOSE_FILE_RELATIVE);
    fp = fopen(path, "wb");
    if (fp) { fwrite(LOOSE_FILE_CONTENT, 1, strlen(LOOSE_FILE_CONTENT), fp); fclose(fp); }
}

static void remove_nested_loose_dir(void) {
    remove("test_vfs_loose_tmp/subdir/deep/bottom.txt");
    tak_test_rmdir("test_vfs_loose_tmp/subdir/deep");
    remove("test_vfs_loose_tmp/subdir/mid.txt");
    tak_test_rmdir("test_vfs_loose_tmp/subdir");
    remove("test_vfs_loose_tmp/top.txt");
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LOOSE_DIR, LOOSE_FILE_RELATIVE);
    remove(path);
    tak_test_rmdir(LOOSE_DIR);
}

TEST(loose_file_exists) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    create_loose_dir();
    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    if (r_init != 0) { remove_loose_dir(); ASSERT_EQ_INT(0, r_init); return; }
    int r = VFS_FileExists(LOOSE_FILE_RELATIVE);
    VFS_Shutdown();
    remove_loose_dir();
    ASSERT_EQ_INT(0, r);
}

TEST(loose_file_read) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    create_loose_dir();
    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    if (r_init != 0) { remove_loose_dir(); ASSERT_EQ_INT(0, r_init); return; }

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile(LOOSE_FILE_RELATIVE, &data, &size);
    VFS_Shutdown();
    remove_loose_dir();

    ASSERT_EQ_INT(0, r);
    ASSERT_NOT_NULL(data);
    ASSERT_EQ_INT((int)strlen(LOOSE_FILE_CONTENT), (int)size);
    ASSERT(memcmp(data, LOOSE_FILE_CONTENT, size) == 0);

    VFS_FreeBuffer(data);
}

TEST(archive_takes_priority_over_loose) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");

    tak_test_mkdir(LOOSE_DIR);
    tak_test_mkdir("test_vfs_loose_tmp/gamedata");
    char path[512];
    snprintf(path, sizeof(path), "%s/gamedata/sidedata.tdf", LOOSE_DIR);
    FILE *fp = fopen(path, "wb");
    if (fp) { fprintf(fp, "FAKE LOOSE DATA"); fclose(fp); }

    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    if (r_init != 0) {
        remove(path); tak_test_rmdir("test_vfs_loose_tmp/gamedata"); tak_test_rmdir(LOOSE_DIR);
        ASSERT_EQ_INT(0, r_init);
        return;
    }

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile("gamedata/sidedata.tdf", &data, &size);
    VFS_Shutdown();

    remove(path);
    tak_test_rmdir("test_vfs_loose_tmp/gamedata");
    tak_test_rmdir(LOOSE_DIR);

    ASSERT_EQ_INT(0, r);
    ASSERT_NOT_NULL(data);
    /* The archive version should be larger than our 15-byte fake */
    ASSERT(size > 100);
    VFS_FreeBuffer(data);
}

TEST(loose_file_nested_exists) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    create_nested_loose_dir();

    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    if (r_init != 0) { remove_nested_loose_dir(); ASSERT_EQ_INT(0, r_init); return; }

    /* Files at various depths should be findable */
    ASSERT_EQ_INT(0, VFS_FileExists("top.txt"));
    ASSERT_EQ_INT(0, VFS_FileExists("subdir/mid.txt"));
    ASSERT_EQ_INT(0, VFS_FileExists("subdir/deep/bottom.txt"));

    VFS_Shutdown();
    remove_nested_loose_dir();
}

TEST(loose_file_nested_read) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    create_nested_loose_dir();

    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    if (r_init != 0) { remove_nested_loose_dir(); ASSERT_EQ_INT(0, r_init); return; }

    void *data = NULL;
    uint32_t size = 0;
    int r = VFS_ReadFile("subdir/deep/bottom.txt", &data, &size);
    VFS_Shutdown();
    remove_nested_loose_dir();

    ASSERT_EQ_INT(0, r);
    ASSERT_NOT_NULL(data);
    ASSERT_EQ_INT(6, (int)size); /* "bottom" */
    ASSERT(memcmp(data, "bottom", 6) == 0);
    VFS_FreeBuffer(data);
}

TEST(loose_listfiles_finds_nested_files) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    create_nested_loose_dir();

    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    if (r_init != 0) { remove_nested_loose_dir(); ASSERT_EQ_INT(0, r_init); return; }

    char **paths = NULL;
    int count = 0;
    int r = VFS_ListFiles("*.txt", &paths, &count);
    VFS_Shutdown();
    remove_nested_loose_dir();

    ASSERT_EQ_INT(0, r);
    /* Should find at least the loose .txt files */
    ASSERT(count >= 3);

    for (int i = 0; i < count; i++) tak_free(paths[i]);
    tak_free(paths);
}

/* A pattern with folders walks only from those folders, found whatever
 * their case on disk, and matches only at the pattern's depth. */
TEST(loose_listfiles_walks_from_the_patterns_folder) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    tak_test_mkdir(LOOSE_DIR);
    tak_test_mkdir("test_vfs_loose_tmp/Deco");
    tak_test_mkdir("test_vfs_loose_tmp/Deco/SUB");
    tak_test_mkdir("test_vfs_loose_tmp/Deco/SUB/deeper");
    tak_test_mkdir("test_vfs_loose_tmp/other");
    tak_test_mkdir("test_vfs_loose_tmp/other/sub");
    const char *files[] = {
        "test_vfs_loose_tmp/Deco/SUB/One.tdf",
        "test_vfs_loose_tmp/Deco/SUB/deeper/two.tdf",
        "test_vfs_loose_tmp/other/sub/one.tdf",
    };
    for (int i = 0; i < 3; i++) {
        FILE *fp = fopen(files[i], "wb");
        if (fp) { fputs("[x]{}", fp); fclose(fp); }
    }

    int r_init = VFS_Init(TAK_GAME_DIR, LOOSE_DIR);
    char **paths = NULL;
    int count = 0;
    uint64_t walked = VFS_DebugWalkedDirs();
    int r = r_init == 0 ? VFS_ListFiles("deco/sub/*.tdf", &paths, &count) : -1;
    walked = VFS_DebugWalkedDirs() - walked;
    VFS_Shutdown();
    for (int i = 0; i < 3; i++) remove(files[i]);
    tak_test_rmdir("test_vfs_loose_tmp/Deco/SUB/deeper");
    tak_test_rmdir("test_vfs_loose_tmp/Deco/SUB");
    tak_test_rmdir("test_vfs_loose_tmp/Deco");
    tak_test_rmdir("test_vfs_loose_tmp/other/sub");
    tak_test_rmdir("test_vfs_loose_tmp/other");
    tak_test_rmdir(LOOSE_DIR);

    ASSERT_EQ_INT(0, r_init);
    ASSERT_EQ_INT(0, r);
    ASSERT_EQ_INT(1, count);
    ASSERT_EQ_STR("deco/sub/one.tdf", paths[0]);
    /* Deco/SUB and the folder under it, never other/ or the root. */
    printf("(walked %u folders) ", (unsigned)walked);
    ASSERT(walked <= 2);
    for (int i = 0; i < count; i++) tak_free(paths[i]);
    tak_free(paths);
}

/* ═══════════════════════════════════════════════════════════════════
 *  scan_directory (tested through VFS_Init archive counting)
 * ═══════════════════════════════════════════════════════════════════ */

TEST(scan_finds_all_hpi_files) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    /* The GOG install has 16 .hpi, no .ufo and 181 .kmp map packs in
     * Maps. A player can add packs, so this is a floor. */
    ASSERT(VFS_GetArchiveCount() >= 197);
    VFS_Shutdown();
}

TEST(scan_returns_full_paths) {
    ensure_clean_vfs();
    if (!game_dir_exists()) SKIP("no game data");
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    /* After init, archives should be openable, which means scan_directory
       returned full paths (not just filenames). If it returned bare names,
       HPI_OpenArchive would have failed and VFS_Init would return -1. */
    ASSERT(VFS_GetArchiveCount() > 0);
    VFS_Shutdown();
}

/* ═══════════════════════════════════════════════════════════════════
 *  Archive kinds and precedence
 *
 *  Fixtures are built on the fly by test_write_hpi so no game content
 *  is needed. The game folder holds <name>.hpi and <name>.ufo, and
 *  Maps/ holds the .kmp map packs.
 * ═══════════════════════════════════════════════════════════════════ */

static const char *ARC_DIR = "test_vfs_archives_tmp";
static const char *ARC_MAPS_DIR = "test_vfs_archives_tmp/Maps";

static void arc_dir_create(void) {
    tak_test_mkdir(ARC_DIR);
    tak_test_mkdir(ARC_MAPS_DIR);
}

static void arc_dir_remove(void) {
    remove("test_vfs_archives_tmp/alpha.hpi");
    remove("test_vfs_archives_tmp/zulu.hpi");
    remove("test_vfs_archives_tmp/extra.ufo");
    remove("test_vfs_archives_tmp/Maps/Custom Field.kmp");
    tak_test_rmdir(ARC_MAPS_DIR);
    tak_test_rmdir(ARC_DIR);
}

/* The original mounts the game folder's *.HPI, then its *.UFO
 * (legacy:121111, legacy:121133), so a unit pack shipped as .ufo is part
 * of the data set. */
TEST(ufo_archives_are_mounted) {
    ensure_clean_vfs();
    arc_dir_create();
    TestHPIEntry base[] = { { "gamedata/sidedata.tdf", "base sides", 1000 } };
    TestHPIEntry pack[] = { { "units/extra.fbi", "extra unit", 2000 } };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", base, 1);
    w |= test_write_hpi("test_vfs_archives_tmp/extra.ufo", pack, 1);
    if (w != 0) { arc_dir_remove(); ASSERT_EQ_INT(0, w); return; }

    int rc = VFS_Init(ARC_DIR, NULL);
    int count = VFS_GetArchiveCount();
    int found = VFS_FileExists("units/extra.fbi");
    VFS_Shutdown();
    arc_dir_remove();
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(2, count);
    ASSERT_EQ_INT(0, found);
}

/* A .kmp is an archive holding one map under kmap/ (legacy:167672 lists
 * Maps\*.kmp next to Maps\*.ota, legacy:168799 reads KMAP\*.ota). */
TEST(kmp_map_packs_are_mounted) {
    ensure_clean_vfs();
    arc_dir_create();
    TestHPIEntry base[] = { { "gamedata/sidedata.tdf", "base sides", 1000 } };
    TestHPIEntry kmp[] = {
        { "kmap/Custom Field.ota", "[GlobalHeader]", 3000 },
        { "kmap/Custom Field.tnt", "tnt bytes", 3000 },
    };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", base, 1);
    w |= test_write_hpi("test_vfs_archives_tmp/Maps/Custom Field.kmp", kmp, 2);
    if (w != 0) { arc_dir_remove(); ASSERT_EQ_INT(0, w); return; }

    int rc = VFS_Init(ARC_DIR, NULL);
    int exists = VFS_FileExists("kmap/Custom Field.ota");
    void *data = NULL;
    uint32_t size = 0;
    int read_rc = VFS_ReadFile("kmap/custom field.tnt", &data, &size);
    char **paths = NULL;
    int listed = 0;
    VFS_ListFiles("kmap/*.ota", &paths, &listed);
    if (paths) { for (int i = 0; i < listed; i++) tak_free(paths[i]); tak_free(paths); }
    VFS_FreeBuffer(data);
    VFS_Shutdown();
    arc_dir_remove();
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(0, exists);
    ASSERT_EQ_INT(0, read_rc);
    ASSERT_EQ_INT(9, (int)size);
    ASSERT_EQ_INT(1, listed);
}

/* A map pack only contributes its map. Anything else it carries stays
 * out of the data set, so dropping one in never rewrites the game. */
TEST(kmp_contents_outside_kmap_stay_invisible) {
    ensure_clean_vfs();
    arc_dir_create();
    TestHPIEntry base[] = { { "gamedata/sidedata.tdf", "base sides", 1000 } };
    TestHPIEntry kmp[] = {
        { "kmap/Custom Field.ota", "[GlobalHeader]", 3000 },
        { "units/sneaky.fbi", "not wanted", 9000 },
    };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", base, 1);
    w |= test_write_hpi("test_vfs_archives_tmp/Maps/Custom Field.kmp", kmp, 2);
    if (w != 0) { arc_dir_remove(); ASSERT_EQ_INT(0, w); return; }

    int rc = VFS_Init(ARC_DIR, NULL);
    int sneaky = VFS_FileExists("units/sneaky.fbi");
    VFS_Shutdown();
    arc_dir_remove();
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(-1, sneaky);
}

/* When two archives hold the same path the original takes the copy with
 * the newer entry date, whatever the archive is called (legacy:259289). */
TEST(newer_archive_entry_wins) {
    ensure_clean_vfs();
    arc_dir_create();
    TestHPIEntry newer[] = { { "gamedata/sidedata.tdf", "patched sides", 2000 } };
    TestHPIEntry older[] = { { "gamedata/sidedata.tdf", "original side", 1000 } };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", newer, 1);
    w |= test_write_hpi("test_vfs_archives_tmp/zulu.hpi", older, 1);
    if (w != 0) { arc_dir_remove(); ASSERT_EQ_INT(0, w); return; }

    int rc = VFS_Init(ARC_DIR, NULL);
    void *data = NULL;
    uint32_t size = 0;
    int read_rc = VFS_ReadFile("gamedata/sidedata.tdf", &data, &size);
    char got[32];
    int n = (size < sizeof(got) - 1) ? (int)size : (int)sizeof(got) - 1;
    if (data && read_rc == 0) { memcpy(got, data, (size_t)n); got[n] = '\0'; }
    else got[0] = '\0';
    VFS_FreeBuffer(data);
    VFS_Shutdown();
    arc_dir_remove();
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(0, read_rc);
    ASSERT_EQ_STR("patched sides", got);
}

/* Same date, so the tie goes to the archive mounted first, which is the
 * first by name among the .hpi files. */
TEST(same_date_keeps_the_first_archive) {
    ensure_clean_vfs();
    arc_dir_create();
    TestHPIEntry first[] = { { "gamedata/sidedata.tdf", "first copy..", 1000 } };
    TestHPIEntry second[] = { { "gamedata/sidedata.tdf", "second copy.", 1000 } };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", first, 1);
    w |= test_write_hpi("test_vfs_archives_tmp/zulu.hpi", second, 1);
    if (w != 0) { arc_dir_remove(); ASSERT_EQ_INT(0, w); return; }

    int rc = VFS_Init(ARC_DIR, NULL);
    void *data = NULL;
    uint32_t size = 0;
    int read_rc = VFS_ReadFile("gamedata/sidedata.tdf", &data, &size);
    char got[32];
    int n = (size < sizeof(got) - 1) ? (int)size : (int)sizeof(got) - 1;
    if (data && read_rc == 0) { memcpy(got, data, (size_t)n); got[n] = '\0'; }
    else got[0] = '\0';
    VFS_FreeBuffer(data);
    VFS_Shutdown();
    arc_dir_remove();
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(0, read_rc);
    ASSERT_EQ_STR("first copy..", got);
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS_FreeBuffer
 * ═══════════════════════════════════════════════════════════════════ */

TEST(free_buffer_null_does_not_crash) {
    VFS_FreeBuffer(NULL);
}

/* ═══════════════════════════════════════════════════════════════════
 *  Main
 * ═══════════════════════════════════════════════════════════════════ */


/* ═══════════════════════════════════════════════════════════════════
 *  The data fingerprint
 *
 *  What the simulation reads, hashed in five groups so two players can
 *  tell before a match whether they would play the same game. How the
 *  files are packed, their case, their layout and their line ends must
 *  not move it. A changed stat or script byte must move its own group
 *  and no other.
 * ═══════════════════════════════════════════════════════════════════ */

static int fp_mount(const TestHPIEntry *a, int na, const TestHPIEntry *b, int nb,
                    TAK_DataFingerprint *out) {
    ensure_clean_vfs();
    arc_dir_create();
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", a, na);
    if (nb > 0) w |= test_write_hpi("test_vfs_archives_tmp/zulu.hpi", b, nb);
    int rc = w == 0 ? VFS_Init(ARC_DIR, NULL) : -1;
    if (rc == 0) rc = TAK_DataFingerprint_Compute(out);
    VFS_Shutdown();
    arc_dir_remove();
    return rc;
}

static const TestHPIEntry k_fp_base[] = {
    { "units/aramon.fbi", "[UNITINFO]\r\n{\r\n\tMaxDamage=900;\r\n}\r\n", 1000 },
    { "scripts/aramon.cob", "COB\x01\x02\r\n\x03", 1000 },
    { "gamedata/explosions/explosions.tdf", "[FIRE]\r\n{\r\n}\r\n", 1000 },
    { "features/trees/tree.tdf", "[TREE]\r\n{\r\n}\r\n", 1000 },
    { "ai/default.txt", "weight arasword 50\r\n", 1000 },
};

TEST(the_data_fingerprint_ignores_packing_case_and_line_ends) {
    TAK_DataFingerprint a, b;
    ASSERT_EQ_INT(0, fp_mount(k_fp_base, 5, NULL, 0, &a));
    for (int g = 0; g < TAK_DATA_GROUP_COUNT; g++) ASSERT_EQ_INT(1, a.files[g]);
    /* The same files split over two archives, in capitals, with bare
     * line ends in the text, and a sound and a picture beside them. */
    TestHPIEntry one[] = {
        { "AI/DEFAULT.TXT", "weight arasword 50\n", 1000 },
        { "Units/Aramon.FBI", "[UNITINFO]\n{\n\tMaxDamage=900;\n}\n", 1000 },
        { "sounds/whip.wav", "RIFF", 1000 },
    };
    TestHPIEntry two[] = {
        { "Features/Trees/Tree.tdf", "[TREE]\n{\n}\n", 1000 },
        { "GameData/Explosions/Explosions.TDF", "[FIRE]\n{\n}\n", 1000 },
        { "Scripts/Aramon.cob", "COB\x01\x02\r\n\x03", 1000 },
        { "textures/grass.jpg", "JFIF", 1000 },
    };
    ASSERT_EQ_INT(0, fp_mount(one, 3, two, 4, &b));
    for (int g = 0; g < TAK_DATA_GROUP_COUNT; g++)
        ASSERT(a.group[g] == b.group[g]);
    ASSERT(a.content == b.content);
    ASSERT(a.schema == b.schema);
    ASSERT(a.content != 0);
}

TEST(a_changed_stat_or_script_moves_its_own_group_only) {
    TAK_DataFingerprint base, stat, script;
    ASSERT_EQ_INT(0, fp_mount(k_fp_base, 5, NULL, 0, &base));
    TestHPIEntry s1[5], s2[5];
    memcpy(s1, k_fp_base, sizeof s1);
    memcpy(s2, k_fp_base, sizeof s2);
    s1[0].data = "[UNITINFO]\r\n{\r\n\tMaxDamage=901;\r\n}\r\n";
    /* A script is bytes: a carriage return in one is part of it. */
    s2[1].data = "COB\x01\x02\n\x03";
    ASSERT_EQ_INT(0, fp_mount(s1, 5, NULL, 0, &stat));
    ASSERT_EQ_INT(0, fp_mount(s2, 5, NULL, 0, &script));
    ASSERT(stat.group[TAK_DATA_GROUP_UNITS] != base.group[TAK_DATA_GROUP_UNITS]);
    ASSERT(script.group[TAK_DATA_GROUP_SCRIPTS] != base.group[TAK_DATA_GROUP_SCRIPTS]);
    for (int g = 0; g < TAK_DATA_GROUP_COUNT; g++) {
        if (g != TAK_DATA_GROUP_UNITS) ASSERT(stat.group[g] == base.group[g]);
        if (g != TAK_DATA_GROUP_SCRIPTS) ASSERT(script.group[g] == base.group[g]);
    }
    ASSERT(stat.content != base.content);
    ASSERT(script.content != base.content);
    ASSERT_EQ_STR("units", TAK_DataFingerprint_GroupName(TAK_DATA_GROUP_UNITS));
    ASSERT_EQ_STR("scripts", TAK_DataFingerprint_GroupName(TAK_DATA_GROUP_SCRIPTS));
}

/* A shot reads a unit's height, muzzle and aim point from its model, so
 * the model is in the units group, hashed as the bytes it is. */
TEST(a_changed_model_moves_the_units_group) {
    TestHPIEntry m1[6], m2[6], m3[6];
    memcpy(m1, k_fp_base, sizeof k_fp_base);
    memcpy(m2, k_fp_base, sizeof k_fp_base);
    memcpy(m3, k_fp_base, sizeof k_fp_base);
    TestHPIEntry model = { "objects3d/aramon.3do", "\x01\x00\r\n\x02", 1000, 5 };
    m1[5] = model;
    m2[5] = model;
    /* The same bytes but for a carriage return, which a text file loses. */
    m2[5].data = "\x01\x00\n\x02";
    m2[5].size = 4;
    m3[5] = model;
    m3[5].data = "\x01\x00\r\n\x03";
    TAK_DataFingerprint a, b, c;
    ASSERT_EQ_INT(0, fp_mount(m1, 6, NULL, 0, &a));
    ASSERT_EQ_INT(0, fp_mount(m2, 6, NULL, 0, &b));
    ASSERT_EQ_INT(0, fp_mount(m3, 6, NULL, 0, &c));
    ASSERT_EQ_INT(2, a.files[TAK_DATA_GROUP_UNITS]);
    ASSERT(b.group[TAK_DATA_GROUP_UNITS] != a.group[TAK_DATA_GROUP_UNITS]);
    ASSERT(c.group[TAK_DATA_GROUP_UNITS] != a.group[TAK_DATA_GROUP_UNITS]);
    for (int g = 0; g < TAK_DATA_GROUP_COUNT; g++)
        if (g != TAK_DATA_GROUP_UNITS) ASSERT(c.group[g] == a.group[g]);
    ASSERT(c.content != a.content);
}

static void write_text_file(const char *path, const char *text);

/* Game folder models stay out of the groups a match compares, and are
 * counted and hashed apart for replays. */
TEST(a_model_in_the_game_folder_leaves_the_groups_alone) {
    TestHPIEntry m[6];
    memcpy(m, k_fp_base, sizeof k_fp_base);
    TestHPIEntry model = { "objects3d/aramon.3do", "\x01\x00\x02", 1000, 3 };
    m[5] = model;
    TAK_DataFingerprint archive, loose;
    ASSERT_EQ_INT(0, fp_mount(m, 6, NULL, 0, &archive));
    ASSERT_EQ_INT(0, archive.loose_models);
    ASSERT(archive.loose_hash == 0);

    ensure_clean_vfs();
    arc_dir_create();
    tak_test_mkdir("test_vfs_archives_tmp/ObjectS3D");
    write_text_file("test_vfs_archives_tmp/ObjectS3D/Aramon.3do", "\x05\x06");
    write_text_file("test_vfs_archives_tmp/ObjectS3D/extra.3do", "\x04");
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", m, 6);
    int rc = w == 0 ? VFS_Init(ARC_DIR, NULL) : -1;
    if (rc == 0) rc = TAK_DataFingerprint_Compute(&loose);
    /* One the page adds later is counted when asked again. */
    write_text_file("test_vfs_archives_tmp/ObjectS3D/later.3do", "\x07");
    uint64_t later_hash = 0;
    int later = TAK_DataFingerprint_LooseModels(&later_hash);
    VFS_Shutdown();
    remove("test_vfs_archives_tmp/ObjectS3D/Aramon.3do");
    remove("test_vfs_archives_tmp/ObjectS3D/extra.3do");
    remove("test_vfs_archives_tmp/ObjectS3D/later.3do");
    tak_test_rmdir("test_vfs_archives_tmp/ObjectS3D");
    arc_dir_remove();
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(2, loose.loose_models);
    ASSERT(loose.loose_hash != 0);
    ASSERT_EQ_INT(3, later);
    ASSERT(later_hash != 0 && later_hash != loose.loose_hash);
    ASSERT_EQ_INT(archive.files[TAK_DATA_GROUP_UNITS], loose.files[TAK_DATA_GROUP_UNITS]);
    for (int g = 0; g < TAK_DATA_GROUP_COUNT; g++) ASSERT(loose.group[g] == archive.group[g]);
    ASSERT(loose.content == archive.content);
}

/* ═══════════════════════════════════════════════════════════════════
 *  Mods
 *
 *  A mod set mounts archives and folders over the game's own data. A
 *  mod's copy of a file wins whatever the dates say, a later mod wins
 *  over an earlier one, and a loose file in a mod folder wins over
 *  everything, so a modder edits a file and the game reads it.
 * ═══════════════════════════════════════════════════════════════════ */

static const char *MOD_ROOT = "test_vfs_mods_tmp";

static void write_text_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "wb");
    if (fp) { fwrite(text, 1, strlen(text), fp); fclose(fp); }
}

static void mod_root_remove(void) {
    remove("test_vfs_mods_tmp/Mods/one.hpi");
    remove("test_vfs_mods_tmp/Mods/two.hpi");
    remove("test_vfs_mods_tmp/Mods/My Mod/gamedata/sidedata.tdf");
    remove("test_vfs_mods_tmp/Mods/My Mod/gamedata/extra.tdf");
    remove("test_vfs_mods_tmp/Mods/My Mod/mod.tdf");
    tak_test_rmdir("test_vfs_mods_tmp/Mods/My Mod/gamedata");
    tak_test_rmdir("test_vfs_mods_tmp/Mods/My Mod");
    tak_test_rmdir("test_vfs_mods_tmp/Mods");
    remove("test_vfs_mods_tmp/TAKEnhanced/Presets/fixes.preset.json");
    remove("test_vfs_mods_tmp/TAKEnhanced/Presets/off.preset.json");
    tak_test_rmdir("test_vfs_mods_tmp/TAKEnhanced/Presets");
    tak_test_rmdir("test_vfs_mods_tmp/TAKEnhanced");
    tak_test_rmdir(MOD_ROOT);
}

static void mod_root_create(void) {
    mod_root_remove();
    tak_test_mkdir(MOD_ROOT);
    tak_test_mkdir("test_vfs_mods_tmp/Mods");
    tak_test_mkdir("test_vfs_mods_tmp/Mods/My Mod");
    tak_test_mkdir("test_vfs_mods_tmp/Mods/My Mod/gamedata");
    tak_test_mkdir("test_vfs_mods_tmp/TAKEnhanced");
    tak_test_mkdir("test_vfs_mods_tmp/TAKEnhanced/Presets");
}

static char vfs_read_str_buf[64];
static const char *vfs_read_str(const char *path) {
    void *data = NULL;
    uint32_t size = 0;
    vfs_read_str_buf[0] = '\0';
    if (VFS_ReadFile(path, &data, &size) == 0 && data) {
        uint32_t n = size < sizeof vfs_read_str_buf - 1 ? size : (uint32_t)sizeof vfs_read_str_buf - 1;
        memcpy(vfs_read_str_buf, data, n);
        vfs_read_str_buf[n] = '\0';
    }
    VFS_FreeBuffer(data);
    return vfs_read_str_buf;
}

TEST(a_mod_wins_over_the_game_and_a_later_mod_over_an_earlier_one) {
    ensure_clean_vfs();
    arc_dir_create();
    mod_root_create();
    TestHPIEntry game[] = { { "gamedata/sidedata.tdf", "the game, newest", 3000 } };
    TestHPIEntry one[] = { { "gamedata/sidedata.tdf", "mod one", 1000 },
                           { "units/one.fbi", "only in one", 1000 } };
    TestHPIEntry two[] = { { "gamedata/sidedata.tdf", "mod two", 1000 } };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", game, 1);
    w |= test_write_hpi("test_vfs_mods_tmp/Mods/one.hpi", one, 2);
    w |= test_write_hpi("test_vfs_mods_tmp/Mods/two.hpi", two, 1);
    const char *mods[] = { "test_vfs_mods_tmp/Mods/one.hpi", "test_vfs_mods_tmp/Mods/two.hpi" };
    char got_two[64], got_one[64], got_game[64], got_unit[64];
    int rc = -1, count = -1;
    if (w == 0) {
        VFS_SetModArchives(mods, 2);
        rc = VFS_Init(ARC_DIR, NULL);
        snprintf(got_two, sizeof got_two, "%s", vfs_read_str("gamedata/sidedata.tdf"));
        snprintf(got_unit, sizeof got_unit, "%s", vfs_read_str("units/one.fbi"));
        count = VFS_ModArchiveCount();
        char **paths = NULL;
        int n = 0;
        VFS_ListFiles("gamedata/*.tdf", &paths, &n);
        for (int i = 0; i < n; i++) tak_free(paths[i]);
        tak_free(paths);
        if (n != 1) count = -n;
        VFS_Shutdown();
        VFS_SetModArchives(mods, 1);
        VFS_Init(ARC_DIR, NULL);
        snprintf(got_one, sizeof got_one, "%s", vfs_read_str("gamedata/sidedata.tdf"));
        VFS_Shutdown();
        VFS_SetModArchives(NULL, 0);
        VFS_Init(ARC_DIR, NULL);
        snprintf(got_game, sizeof got_game, "%s", vfs_read_str("gamedata/sidedata.tdf"));
        VFS_Shutdown();
    }
    arc_dir_remove();
    mod_root_remove();
    ASSERT_EQ_INT(0, w);
    ASSERT_EQ_INT(0, rc);
    ASSERT_EQ_INT(2, count);
    ASSERT_EQ_STR("mod two", got_two);
    ASSERT_EQ_STR("only in one", got_unit);
    ASSERT_EQ_STR("mod one", got_one);
    ASSERT_EQ_STR("the game, newest", got_game);
}

TEST(a_loose_file_in_a_mod_folder_wins_over_everything) {
    ensure_clean_vfs();
    arc_dir_create();
    mod_root_create();
    TestHPIEntry game[] = { { "gamedata/sidedata.tdf", "the game", 1000 } };
    TestHPIEntry one[] = { { "gamedata/sidedata.tdf", "mod one", 1000 } };
    int w = test_write_hpi("test_vfs_archives_tmp/alpha.hpi", game, 1);
    w |= test_write_hpi("test_vfs_mods_tmp/Mods/one.hpi", one, 1);
    write_text_file("test_vfs_mods_tmp/Mods/My Mod/gamedata/sidedata.tdf", "edited by hand");
    write_text_file("test_vfs_mods_tmp/Mods/My Mod/gamedata/extra.tdf", "new file");
    const char *mods[] = { "test_vfs_mods_tmp/Mods/one.hpi", "test_vfs_mods_tmp/Mods/My Mod" };
    char got[64] = "", extra[64] = "";
    int listed = -1, exists = -1;
    if (w == 0) {
        VFS_SetModArchives(mods, 2);
        if (VFS_Init(ARC_DIR, NULL) == 0) {
            snprintf(got, sizeof got, "%s", vfs_read_str("gamedata/sidedata.tdf"));
            snprintf(extra, sizeof extra, "%s", vfs_read_str("gamedata/extra.tdf"));
            exists = VFS_FileExists("GameData/Extra.tdf");
            char **paths = NULL;
            int n = 0;
            VFS_ListFiles("gamedata/*.tdf", &paths, &n);
            listed = n;
            for (int i = 0; i < n; i++) tak_free(paths[i]);
            tak_free(paths);
        }
        VFS_Shutdown();
        VFS_SetModArchives(NULL, 0);
    }
    arc_dir_remove();
    mod_root_remove();
    ASSERT_EQ_INT(0, w);
    ASSERT_EQ_STR("edited by hand", got);
    ASSERT_EQ_STR("new file", extra);
    ASSERT_EQ_INT(0, exists);
    ASSERT_EQ_INT(2, listed);
}

/* The engine names a file by the archive it sits in, data/guis/x.gui for
 * guis/x.gui in data.hpi, and a folder mod keeps it at guis/x.gui. */
TEST(a_mod_folder_file_wins_under_its_archive_path) {
    ensure_clean_vfs();
    arc_dir_create();
    mod_root_create();
    TestHPIEntry game[] = { { "guis/side.gui", "the game", 1000 } };
    int w = test_write_hpi("test_vfs_archives_tmp/data.hpi", game, 1);
    tak_test_mkdir("test_vfs_mods_tmp/Mods/My Mod/guis");
    write_text_file("test_vfs_mods_tmp/Mods/My Mod/guis/side.gui", "the mod");
    const char *mods[] = { "test_vfs_mods_tmp/Mods/My Mod" };
    char got[64] = "";
    int exists = -1;
    if (w == 0) {
        VFS_SetModArchives(mods, 1);
        if (VFS_Init(ARC_DIR, NULL) == 0) {
            snprintf(got, sizeof got, "%s", vfs_read_str("data/guis/side.gui"));
            exists = VFS_FileExists("data/guis/side.gui");
        }
        VFS_Shutdown();
        VFS_SetModArchives(NULL, 0);
    }
    remove("test_vfs_mods_tmp/Mods/My Mod/guis/side.gui");
    tak_test_rmdir("test_vfs_mods_tmp/Mods/My Mod/guis");
    remove("test_vfs_archives_tmp/data.hpi");
    arc_dir_remove();
    mod_root_remove();
    ASSERT_EQ_INT(0, w);
    ASSERT_EQ_STR("the mod", got);
    ASSERT_EQ_INT(0, exists);
}

TEST(a_tak_enhanced_preset_reads_as_a_mod_set) {
    const char *json =
        "{ \"id\": \"tak-enhanced\", \"name\": \"TA:K Enhanced\", \"maxUnits\": 5000,\n"
        "  \"mods\": { \"enabled\": true, \"selectedMods\": [ \"TAK Enhanced.hpi\",\n"
        "      \"Elsin Fix.hpi\" ] },\n"
        "  \"customizableHpBars\": { \"enabled\": true } }";
    TAK_ModSet m;
    ASSERT_EQ_INT(0, TAK_ModSet_ParsePreset(json, strlen(json), "root/Mods", &m));
    ASSERT_EQ_STR("tak-enhanced", m.id);
    ASSERT_EQ_STR("TA:K Enhanced", m.name);
    ASSERT_EQ_INT(2, m.count);
    ASSERT_EQ_STR("root/Mods/TAK Enhanced.hpi", m.path[0]);
    ASSERT_EQ_STR("root/Mods/Elsin Fix.hpi", m.path[1]);
    /* Mods switched off is the game itself. */
    const char *off = "{ \"id\": \"vanilla\", \"mods\": { \"enabled\": false, \"selectedMods\": [] } }";
    ASSERT_EQ_INT(-1, TAK_ModSet_ParsePreset(off, strlen(off), "root/Mods", &m));
    /* A name that climbs out of the Mods folder is not taken. */
    const char *sneaky = "{ \"id\": \"x\", \"mods\": { \"enabled\": true, \"selectedMods\": [ \"../evil.hpi\" ] } }";
    ASSERT_EQ_INT(-1, TAK_ModSet_ParsePreset(sneaky, strlen(sneaky), "root/Mods", &m));
}

TEST(the_mod_root_lists_presets_and_folders) {
    mod_root_create();
    TestHPIEntry one[] = { { "units/one.fbi", "one", 1000 } };
    int w = test_write_hpi("test_vfs_mods_tmp/Mods/one.hpi", one, 1);
    write_text_file("test_vfs_mods_tmp/TAKEnhanced/Presets/fixes.preset.json",
        "{ \"id\": \"fixes\", \"name\": \"Fixes\", \"mods\": { \"enabled\": true,"
        " \"selectedMods\": [ \"one.hpi\", \"two.hpi\" ] } }");
    write_text_file("test_vfs_mods_tmp/TAKEnhanced/Presets/off.preset.json",
        "{ \"id\": \"vanilla\", \"name\": \"Vanilla\", \"mods\": { \"enabled\": false,"
        " \"selectedMods\": [] } }");
    write_text_file("test_vfs_mods_tmp/Mods/My Mod/mod.tdf",
        "[MOD]\r\n{\r\n\tname=My Mod;\r\n\tversion=2.1;\r\n}\r\n");
    TAK_ModSet sets[8];
    int n = TAK_ModSet_Scan(MOD_ROOT, sets, 8);
    const TAK_ModSet *fixes = TAK_ModSet_Find(sets, n, "fixes");
    const TAK_ModSet *mine = TAK_ModSet_Find(sets, n, "my-mod");
    int fixes_count = fixes ? fixes->count : -1, fixes_missing = fixes ? fixes->missing : -1;
    char mine_name[96] = "", mine_version[32] = "", mine_last[260] = "";
    int mine_count = -1;
    if (mine) {
        snprintf(mine_name, sizeof mine_name, "%s", mine->name);
        snprintf(mine_version, sizeof mine_version, "%s", mine->version);
        mine_count = mine->count;
        snprintf(mine_last, sizeof mine_last, "%s", mine->path[mine->count - 1]);
    }
    mod_root_remove();
    ASSERT_EQ_INT(0, w);
    ASSERT_EQ_INT(3, n);
    ASSERT_EQ_STR("vanilla", sets[0].id);
    ASSERT_NOT_NULL(fixes);
    ASSERT_EQ_INT(1, fixes_count);
    ASSERT_EQ_INT(1, fixes_missing);
    ASSERT_NOT_NULL(mine);
    ASSERT_EQ_STR("My Mod", mine_name);
    ASSERT_EQ_STR("2.1", mine_version);
    ASSERT_EQ_INT(1, mine_count);
    ASSERT_EQ_STR("test_vfs_mods_tmp/Mods/My Mod", mine_last);
}

int main(void) {
    TEST_SUITE("VFS_Init / VFS_Shutdown");
    RUN(init_null_game_dir_fails);
    RUN(init_nonexistent_dir_fails);
    RUN(init_dir_with_no_hpi_files_fails);
    RUN(init_with_an_empty_data_dir_is_init_with_none);
    RUN(init_valid_game_dir_succeeds);
    RUN(init_double_init_fails);
    RUN(shutdown_then_reinit_succeeds);
    RUN(shutdown_without_init_does_not_crash);
    RUN(is_initialized_follows_init_and_shutdown);

    TEST_SUITE("VFS_GetArchiveCount");
    RUN(archive_count_is_zero_before_init);
    RUN(archive_count_matches_hpi_files);
    RUN(archive_count_is_zero_after_shutdown);

    TEST_SUITE("VFS_FileExists");
    RUN(file_exists_returns_0_for_known_file);
    RUN(file_exists_returns_neg1_for_missing_file);
    RUN(file_exists_is_case_insensitive);
    RUN(file_exists_normalizes_backslashes);
    RUN(file_exists_null_path_returns_neg1);
    RUN(file_exists_without_init_returns_neg1);

    TEST_SUITE("VFS_ReadFile");
    RUN(readfile_reads_known_file);
    RUN(readfile_returns_neg1_for_missing_file);
    RUN(readfile_null_path_returns_neg1);
    RUN(readfile_without_init_returns_neg1);
    RUN(readfile_same_file_twice_gives_identical_data);
    RUN(readfile_returns_nonzero_size);

    TEST_SUITE("VFS_ListFiles");
    RUN(listfiles_finds_matching_files);
    RUN(listfiles_no_matches_returns_0_count);
    RUN(listfiles_deduplicates_across_archives);
    RUN(listfiles_null_pattern_returns_neg1);
    RUN(listfiles_without_init_returns_neg1);

    TEST_SUITE("Loose file fallback");
    RUN(loose_file_exists);
    RUN(loose_file_read);
    RUN(archive_takes_priority_over_loose);

    TEST_SUITE("Recursive loose directory");
    RUN(loose_file_nested_exists);
    RUN(loose_file_nested_read);
    RUN(loose_listfiles_finds_nested_files);
    RUN(loose_listfiles_walks_from_the_patterns_folder);

    TEST_SUITE("scan_directory (via VFS_Init)");
    RUN(scan_finds_all_hpi_files);
    RUN(scan_returns_full_paths);

    TEST_SUITE("Archive kinds and precedence");
    RUN(ufo_archives_are_mounted);
    RUN(kmp_map_packs_are_mounted);
    RUN(kmp_contents_outside_kmap_stay_invisible);
    RUN(newer_archive_entry_wins);
    RUN(same_date_keeps_the_first_archive);
    RUN(the_data_fingerprint_ignores_packing_case_and_line_ends);
    RUN(a_changed_stat_or_script_moves_its_own_group_only);
    RUN(a_changed_model_moves_the_units_group);
    RUN(a_model_in_the_game_folder_leaves_the_groups_alone);
    RUN(a_mod_wins_over_the_game_and_a_later_mod_over_an_earlier_one);
    RUN(a_loose_file_in_a_mod_folder_wins_over_everything);
    RUN(a_mod_folder_file_wins_under_its_archive_path);
    RUN(a_tak_enhanced_preset_reads_as_a_mod_set);
    RUN(the_mod_root_lists_presets_and_folders);

    TEST_SUITE("VFS_FreeBuffer");
    RUN(free_buffer_null_does_not_crash);

    TEST_REPORT();
}
