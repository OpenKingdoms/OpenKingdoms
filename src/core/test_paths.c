/* Where the game writes the player's own files.
 *
 * Data free, so CI runs it. Everything happens under a scratch
 * directory beside the test binary. */

#include "tak_paths.h"
#include "tak_rules.h"
#include "tak_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#  include <direct.h>
#endif

/* The clip lookup, from the player's build with no decoder. The lookup
 * is the same either way, and CI has no decoder. */
#undef TAK_HAVE_FFMPEG
#include "../render/bink_player.c"

#define ASSERT(x) do { \
    if (!(x)) { \
        fprintf(stderr, "ASSERT failed at %s:%d: %s\n", __FILE__, __LINE__, #x); \
        return 1; \
    } \
} while (0)

#define ASSERT_STR(exp, got) do { \
    const char *_e = (exp); \
    const char *_g = (got); \
    if (strcmp(_e, _g) != 0) { \
        fprintf(stderr, "ASSERT_STR failed at %s:%d:\n  expected \"%s\"\n  got      \"%s\"\n", \
                __FILE__, __LINE__, _e, _g); \
        return 1; \
    } \
} while (0)

static int is_dir(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (st.st_mode & S_IFMT) == S_IFDIR;
}

static int has_char(const char *s, char c) { return strchr(s, c) != NULL; }

/* A composed path must never mix separators. SDL hands back a
 * backslash path on Windows, so anything appended with a hardcoded
 * forward slash produces a path that is half one and half the
 * other, which is exactly what the option file path looks like today. */
static int mixed_separators(const char *s) {
    return has_char(s, '/') && has_char(s, '\\');
}

static int test_override_forward_slashes(void) {
    Paths_SetOverride("test_paths_scratch/fwd");
    ASSERT_STR("test_paths_scratch/fwd/saves/", Paths_SaveDir());
    ASSERT(!mixed_separators(Paths_SaveDir()));

    /* A trailing separator is not doubled. */
    Paths_SetOverride("test_paths_scratch/fwd/");
    ASSERT_STR("test_paths_scratch/fwd/saves/", Paths_SaveDir());
    return 0;
}

#ifdef _WIN32
static int test_override_backslashes(void) {
    Paths_SetOverride("test_paths_scratch\\bwd");
    ASSERT_STR("test_paths_scratch\\bwd\\saves\\", Paths_SaveDir());
    ASSERT(!mixed_separators(Paths_SaveDir()));

    char file[512];
    ASSERT(Paths_SaveFile("kingsmarch", file, sizeof(file)) == 0);
    ASSERT_STR("test_paths_scratch\\bwd\\saves\\kingsmarch.oksave", file);
    ASSERT(!mixed_separators(file));

    Settings_SetDirectory("test_paths_scratch\\bwd");
    ASSERT_STR("test_paths_scratch\\bwd\\options.cfg", Settings_FilePath());
    ASSERT(!mixed_separators(Settings_FilePath()));
    return 0;
}
#endif

static int test_save_dir_is_created(void) {
    Paths_SetOverride("test_paths_scratch/made/deeper");
    const char *dir = Paths_SaveDir();
    ASSERT(is_dir(dir));
    ASSERT(is_dir("test_paths_scratch/made"));
    return 0;
}

static int test_save_file(void) {
    Paths_SetOverride("test_paths_scratch/files");
    char file[512];

    ASSERT(Paths_SaveFile("autosave1", file, sizeof(file)) == 0);
    ASSERT_STR("test_paths_scratch/files/saves/autosave1.oksave", file);

    /* The display name lives inside the file, so a slug never needs a
     * separator, a drive or a parent reference. */
    ASSERT(Paths_SaveFile("../escape", file, sizeof(file)) == -1);
    ASSERT_STR("", file);
    ASSERT(Paths_SaveFile("sub/dir", file, sizeof(file)) == -1);
    ASSERT(Paths_SaveFile("sub\\dir", file, sizeof(file)) == -1);
    ASSERT(Paths_SaveFile("C:evil", file, sizeof(file)) == -1);
    ASSERT(Paths_SaveFile("", file, sizeof(file)) == -1);
    ASSERT(Paths_SaveFile(NULL, file, sizeof(file)) == -1);

    /* Too small a buffer reports failure rather than a truncated path. */
    char tiny[8];
    ASSERT(Paths_SaveFile("autosave1", tiny, sizeof(tiny)) == -1);
    ASSERT_STR("", tiny);
    return 0;
}

static int test_settings_override_still_works(void) {
    Settings_SetDirectory("test_paths_scratch/cfg");
    ASSERT_STR("test_paths_scratch/cfg/options.cfg", Settings_FilePath());

    /* Settings and saves resolve against the same override. */
    ASSERT_STR("test_paths_scratch/cfg/saves/", Paths_SaveDir());

    /* A write really lands there and reads back. */
    Settings_SetInt("DisplayDamageBars", 1);
    ASSERT(Paths_SaveDir() != NULL);   /* creates the tree */
    ASSERT(Settings_Save() == 0);
    struct stat st;
    ASSERT(stat("test_paths_scratch/cfg/options.cfg", &st) == 0);
    return 0;
}

/* The store holds text as well as numbers, because a player name has
 * to survive a restart and the device token a rejoin is recognised by
 * will have to as well. The file is key=value lines either way, so a
 * value that happens to look like a number must still come back as a
 * number and one that does not must come back as its text. */
static int test_settings_hold_text_as_well_as_numbers(void) {
    Settings_SetDirectory("test_paths_scratch/text");
    remove(Settings_FilePath());

    Settings_SetStr("PlayerName", "42nd Regiment");
    Settings_SetInt("DisplayDamageBars", 1);
    ASSERT(Paths_SaveDir() != NULL);   /* creates the tree */
    ASSERT(Settings_Save() == 0);

    /* Forget both, then read the file back. */
    Settings_SetStr("PlayerName", "");
    Settings_SetInt("DisplayDamageBars", 0);
    ASSERT(Settings_Load() == 0);
    ASSERT_STR("42nd Regiment", Settings_GetStr("PlayerName", ""));
    ASSERT(Settings_GetInt("DisplayDamageBars", 0) == 1);

    /* A number asked for as text, and text asked for as a number, get
     * the default rather than a reinterpretation of the bytes. */
    ASSERT_STR("none", Settings_GetStr("DisplayDamageBars", "none"));
    ASSERT(Settings_GetInt("PlayerName", -7) == -7);

    /* One line per setting. A value carrying a newline would read back
     * as a second key, so it is refused rather than written. */
    Settings_SetStr("PlayerName", "one\ntwo");
    ASSERT_STR("42nd Regiment", Settings_GetStr("PlayerName", ""));

    Settings_SetDirectory(NULL);
    return 0;
}

/* A lobby keeps its Custom enhancements as a spec, so every set the
 * registry can make reads back whole and names the same set. */
static int test_settings_keep_every_enhancement_spec(void) {
    for (uint32_t m = 0; m < (1u << TAK_ENH_ID_END); m++) {
        char spec[128];
        TAK_Rules_Format(m, spec, sizeof spec);
        Settings_SetStr("Skirmish.Enhancements", spec);
        uint32_t back = 0;
        ASSERT_STR(spec, Settings_GetStr("Skirmish.Enhancements", ""));
        ASSERT(TAK_Rules_Parse(Settings_GetStr("Skirmish.Enhancements", ""), &back, NULL, 0) == 0);
        ASSERT(back == m);
    }
    return 0;
}

static int test_platform_default_restored(void) {
    Settings_SetDirectory(NULL);
    const char *pref = Paths_PrefDir();
    ASSERT(pref != NULL);
    size_t n = strlen(pref);
    ASSERT(n > 0);
    ASSERT(pref[n - 1] == '/' || pref[n - 1] == '\\');
    ASSERT(!mixed_separators(pref));
    return 0;
}

/* Set or clear TAK_CONFIG_DIR through the C runtime, which is what
 * getenv reads. */
static void set_config_env(const char *value) {
#ifdef _WIN32
    _putenv_s("TAK_CONFIG_DIR", value ? value : "");
#else
    if (value) setenv("TAK_CONFIG_DIR", value, 1);
    else unsetenv("TAK_CONFIG_DIR");
#endif
}

static char s_env_was[1024];
static int  s_env_had;

static void save_config_env(void) {
    const char *v = getenv("TAK_CONFIG_DIR");
    s_env_had = v != NULL;
    snprintf(s_env_was, sizeof(s_env_was), "%s", v ? v : "");
}

static void restore_config_env(void) {
    set_config_env(s_env_had ? s_env_was : NULL);
    Settings_SetDirectory(NULL);
}

static int is_absolute(const char *p) {
    if (p[0] == '/' || p[0] == '\\') return 1;
    return p[0] && p[1] == ':';
}

/* TAK_CONFIG_DIR names the preference directory when nothing in the
 * process has overridden it, and the directory is made if missing. */
static int test_config_dir_from_environment(void) {
    save_config_env();
    set_config_env("test_paths_scratch/envprefs");
    Settings_SetDirectory(NULL);
    ASSERT_STR("test_paths_scratch/envprefs/", Paths_PrefDir());
    ASSERT(is_dir("test_paths_scratch/envprefs"));
    ASSERT_STR("test_paths_scratch/envprefs/options.cfg", Settings_FilePath());
    ASSERT_STR("test_paths_scratch/envprefs/saves/", Paths_SaveDir());

    /* An override set by the process still wins over the environment. */
    Settings_SetDirectory("test_paths_scratch/cfg");
    ASSERT_STR("test_paths_scratch/cfg/options.cfg", Settings_FilePath());
    restore_config_env();
    return 0;
}

/* A test binary never resolves the player's own preference directory,
 * not even with nothing in the environment, because that is the real
 * options.cfg a test would rewrite. It falls back to a folder under the
 * directory it runs in. */
static int test_test_build_never_reaches_player_prefs(void) {
    save_config_env();
    set_config_env(NULL);
    Settings_SetDirectory(NULL);
    const char *pref = Paths_PrefDir();
    ASSERT(!is_absolute(pref));
    ASSERT_STR("test_prefs/", pref);
    ASSERT(is_dir("test_prefs"));
    ASSERT_STR("test_prefs/options.cfg", Settings_FilePath());
    restore_config_env();
    return 0;
}

/* The game directory a shipped binary has to find at run time. */
static int scratch_mkdir(const char *path) {
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

static int scratch_touch(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fclose(f);
    return 0;
}

static int test_game_dir_search(void) {
    scratch_mkdir("test_paths_scratch");
    scratch_mkdir("test_paths_scratch/empty");
    scratch_mkdir("test_paths_scratch/install");
    /* A folder with no archives is not the game's folder. */
    ASSERT(scratch_touch("test_paths_scratch/empty/readme.txt") == 0);
    ASSERT(scratch_touch("test_paths_scratch/install/totala1.hpi") == 0);

    ASSERT(!Paths_IsGameDir(""));
    ASSERT(!Paths_IsGameDir("test_paths_scratch/nowhere"));
    ASSERT(!Paths_IsGameDir("test_paths_scratch/empty"));
    ASSERT(Paths_IsGameDir("test_paths_scratch/install"));

    /* The first candidate holding archives wins. */
    const char *cands[4] = { "", "test_paths_scratch/nowhere",
                             "test_paths_scratch/empty",
                             "test_paths_scratch/install" };
    char out[512];
    ASSERT(Paths_PickGameDir(cands, 4, out, sizeof out) == 0);
    ASSERT_STR("test_paths_scratch/install", out);

    /* Nothing found leaves no half answer behind. */
    ASSERT(Paths_PickGameDir(cands, 3, out, sizeof out) != 0);
    ASSERT_STR("", out);
    return 0;
}

/* ── portable.ini and --data-dir (#590) ── */

#ifdef _WIN32
#  define SEP '\\'
#  include <direct.h>
#  define test_getcwd _getcwd
#else
#  include <unistd.h>
#  define SEP '/'
#  define test_getcwd getcwd
#endif

/* `s` with either separator turned into this system's. */
static const char *native(const char *s) {
    static char buf[4][1024];
    static int at;
    char *out = buf[at++ & 3];
    snprintf(out, 1024, "%s", s);
    for (char *c = out; *c; c++) if (*c == '/' || *c == '\\') *c = SEP;
    return out;
}

static int is_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (st.st_mode & S_IFMT) == S_IFREG;
}

#define GAME "test_paths_scratch/game/"

static int write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fputs(text, f);
    return fclose(f);
}

/* A game folder holding portable.ini with `text`, and the paths module
 * asked again as if the game had just started there. */
static int portable_with(const char *text) {
    scratch_mkdir("test_paths_scratch");
    scratch_mkdir("test_paths_scratch/game");
    if (text && write_text(GAME TAK_PORTABLE_FILE, text) != 0) return -1;
    if (!text) remove(GAME TAK_PORTABLE_FILE);
    Settings_SetDirectory(NULL);
    Paths_SetExeDir(GAME);
    return 0;
}

static void portable_done(void) {
    remove(GAME TAK_PORTABLE_FILE);
    Paths_SetExeDir(NULL);
    Paths_SetDataDirArg(NULL);
    restore_config_env();
}

static int test_portable_relative_either_separator(void) {
    save_config_env();
    set_config_env(NULL);

    ASSERT(portable_with("data=.\\saves-here\\inner\n") == 0);
    ASSERT_STR(native(GAME "saves-here/inner/"), Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_PORTABLE);
    ASSERT_STR("", Paths_DataProblem());
    ASSERT(is_dir(GAME "saves-here/inner"));
    ASSERT_STR(native(GAME "saves-here/inner/saves/"), Paths_SaveDir());
    ASSERT_STR(native(GAME "saves-here/inner/options.cfg"), Settings_FilePath());
    ASSERT(!mixed_separators(Paths_SaveDir()));

    ASSERT(portable_with("data=./fwd/inner") == 0);
    ASSERT_STR(native(GAME "fwd/inner/"), Paths_PrefDir());

    /* What is written there is what the next start reads. */
    Settings_SetStr("PlayerName", "Portable Pat");
    ASSERT(Settings_Save() == 0);
    ASSERT(is_file(GAME "fwd/inner/options.cfg"));
    Settings_SetStr("PlayerName", "");
    ASSERT(portable_with("data=./fwd/inner") == 0);
    ASSERT(Settings_Load() == 0);
    ASSERT_STR("Portable Pat", Settings_GetStr("PlayerName", ""));
    Settings_SetStr("PlayerName", "");
    portable_done();
    return 0;
}

static int test_portable_game_folder_itself(void) {
    save_config_env();
    set_config_env(NULL);
    const char *texts[] = {
        "", "data=.", "data=", "data=.\\", "  DATA = ./  \r\n",
        "\xEF\xBB\xBF# kept with the game\n[portable]\n; nothing else\ndata=.\n",
    };
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) {
        ASSERT(portable_with(texts[i]) == 0);
        ASSERT_STR(native(GAME), Paths_PrefDir());
        ASSERT(Paths_DataFrom() == PATHS_DATA_PORTABLE);
    }
    /* Quotes, spaces, a comment after the value, a home folder. */
    ASSERT(portable_with("data = \"My Saves\"\n") == 0);
    ASSERT_STR(native(GAME "My Saves/"), Paths_PrefDir());
    ASSERT(portable_with("data=kept ; mine\n") == 0);
    ASSERT_STR(native(GAME "kept/"), Paths_PrefDir());
    /* ~ is the home folder, here a scratch one so nothing lands in the
     * real home. */
#ifdef _WIN32
    const char *home_var = "USERPROFILE";
#else
    const char *home_var = "HOME";
#endif
    char home_was[1024], fake[900], want[1000];
    const char *hv = getenv(home_var);
    int had_home = hv != NULL;
    snprintf(home_was, sizeof home_was, "%s", hv ? hv : "");
    ASSERT(test_getcwd(fake, 700) != NULL);
    strcat(fake, "/test_paths_scratch/fakehome");
#ifdef _WIN32
    _putenv_s(home_var, fake);
#else
    setenv(home_var, fake, 1);
#endif
    ASSERT(portable_with("data=~/Kept Here\n") == 0);
    snprintf(want, sizeof want, "%s/Kept Here/", fake);
    ASSERT_STR(native(want), Paths_PrefDir());
#ifdef _WIN32
    _putenv_s(home_var, had_home ? home_was : "");
#else
    if (had_home) setenv(home_var, home_was, 1); else unsetenv(home_var);
#endif

    /* Windows PowerShell 5.1 writes UTF-16 with a byte order mark. */
    scratch_mkdir("test_paths_scratch");
    scratch_mkdir("test_paths_scratch/game");
    static const unsigned char wide[] = { 0xFF, 0xFE, 'd', 0, 'a', 0, 't', 0, 'a', 0, '=', 0,
                                          'w', 0, 'i', 0, 'd', 0, 'e', 0, '\r', 0, '\n', 0 };
    FILE *f = fopen(GAME TAK_PORTABLE_FILE, "wb");
    ASSERT(f != NULL);
    fwrite(wide, 1, sizeof wide, f);
    fclose(f);
    Paths_SetExeDir(GAME);
    ASSERT_STR(native(GAME "wide/"), Paths_PrefDir());
    portable_done();
    return 0;
}

/* A file someone meant and got wrong is said, never a junk folder. */
static int test_portable_misread_is_said(void) {
    save_config_env();
    set_config_env(NULL);
    const char *texts[] = {
        "ECHO is on.\r\n",          /* echo > portable.ini in cmd */
        ".\\saves\n",               /* no data= */
        "dir=D:\\Games\n",
        "{\\rtf1\\ansi data saves}\n",
    };
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) {
        ASSERT(portable_with(texts[i]) == 0);
        ASSERT_STR("test_prefs/", Paths_PrefDir());
        ASSERT(Paths_DataFrom() == PATHS_DATA_PLATFORM);
        ASSERT(strstr(Paths_DataProblem(), "no data= line") != NULL);
    }
    /* Explorer hides the .txt Notepad puts on the end. */
    ASSERT(portable_with(NULL) == 0);
    ASSERT(write_text(GAME TAK_PORTABLE_FILE ".txt", "data=.\n") == 0);
    Paths_SetExeDir(GAME);
    ASSERT_STR("test_prefs/", Paths_PrefDir());
    ASSERT(strstr(Paths_DataProblem(), ".txt") != NULL);
    remove(GAME TAK_PORTABLE_FILE ".txt");
    portable_done();
    return 0;
}

static int test_portable_absolute(void) {
    save_config_env();
    set_config_env(NULL);
    char cwd[700], abs[800], text[900];
    ASSERT(test_getcwd(cwd, sizeof cwd) != NULL);
    snprintf(abs, sizeof abs, "%s/test_paths_scratch/abs place", cwd);
    snprintf(text, sizeof text, "data=%s\n", abs);
    ASSERT(portable_with(text) == 0);
    char want[820];
    snprintf(want, sizeof want, "%s/", native(abs));
    ASSERT_STR(native(want), Paths_PrefDir());
    ASSERT(is_dir(abs));
    portable_done();
    return 0;
}

/* A folder that cannot be made: its parent is a file. The game says so
 * and keeps the player's files in the usual place rather than nowhere. */
static int test_portable_unwritable_falls_back(void) {
    save_config_env();
    set_config_env(NULL);
    ASSERT(portable_with("data=blocker/inside\n") == 0);
    ASSERT(write_text(GAME "blocker", "not a folder") == 0);
    Paths_SetExeDir(GAME);
    ASSERT_STR("test_prefs/", Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_PLATFORM);
    ASSERT(strstr(Paths_DataProblem(), TAK_PORTABLE_FILE) != NULL);
    ASSERT(strstr(Paths_DataProblem(), "blocker") != NULL);
    ASSERT(is_file(GAME "blocker"));
    ASSERT_STR("test_prefs/saves/", Paths_SaveDir());

    /* --data-dir the same way, named as itself. */
    Paths_SetDataDirArg(GAME "blocker\\inside");
    ASSERT_STR("test_prefs/", Paths_PrefDir());
    ASSERT(strstr(Paths_DataProblem(), "--data-dir") != NULL);
    remove(GAME "blocker");
    portable_done();

    /* No portable.ini is no problem. */
    save_config_env();
    set_config_env(NULL);
    ASSERT(portable_with(NULL) == 0);
    ASSERT_STR("test_prefs/", Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_PLATFORM);
    ASSERT_STR("", Paths_DataProblem());
    portable_done();
    return 0;
}

/* --data-dir over TAK_CONFIG_DIR over portable.ini. */
static int test_data_dir_argument_wins(void) {
    save_config_env();
    set_config_env(NULL);
    ASSERT(portable_with("data=fromini") == 0);
    Paths_SetDataDirArg("test_paths_scratch/cli\\sub");
    ASSERT_STR(native("test_paths_scratch/cli/sub/"), Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_ARG);
    ASSERT(is_dir("test_paths_scratch/cli/sub"));

    set_config_env("test_paths_scratch/envwins");
    Paths_SetDataDirArg("test_paths_scratch/cli/sub");
    ASSERT(Paths_DataFrom() == PATHS_DATA_ARG);

    /* TAK_CONFIG_DIR is never traded for the player's own folder, even
     * when it cannot be written: a scripted run must leave that alone. */
    Paths_SetDataDirArg(NULL);
    ASSERT(write_text(GAME "blocker", "not a folder") == 0);
    set_config_env(GAME "blocker/env");
    Paths_SetExeDir(GAME);
    ASSERT_STR(GAME "blocker/env/", Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_ENV);
    remove(GAME "blocker");
    set_config_env("test_paths_scratch/envwins");
    Paths_SetDataDirArg("test_paths_scratch/cli/sub");
    Paths_SetDataDirArg(NULL);
    ASSERT_STR("test_paths_scratch/envwins/", Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_ENV);
    set_config_env(NULL);
    Paths_SetExeDir(GAME);
    ASSERT_STR(native(GAME "fromini/"), Paths_PrefDir());
    ASSERT(Paths_DataFrom() == PATHS_DATA_PORTABLE);
    portable_done();
    return 0;
}

/* On a Mac the folder beside the .app, never inside the bundle. */
static int test_bundle_folder(void) {
    char out[256];
    ASSERT(Paths_BundleFolder("/Users/p/Games/OpenKingdoms.app/Contents/Resources/", out, sizeof out) == 1);
    ASSERT_STR("/Users/p/Games/", out);
    ASSERT(Paths_BundleFolder("/Users/p/Games/OpenKingdoms.app/Contents/MacOS/", out, sizeof out) == 1);
    ASSERT_STR("/Users/p/Games/", out);
    ASSERT(Paths_BundleFolder("/Users/p/Games/OpenKingdoms.app/", out, sizeof out) == 1);
    ASSERT_STR("/Users/p/Games/", out);
    ASSERT(Paths_BundleFolder("/Users/p/Games/OPENKINGDOMS.APP/Contents/MacOS", out, sizeof out) == 1);
    ASSERT_STR("/Users/p/Games/", out);
    ASSERT(Paths_BundleFolder("/Users/p/Games/OpenKingdoms/", out, sizeof out) == 0);
    ASSERT_STR("/Users/p/Games/OpenKingdoms/", out);
    ASSERT(Paths_BundleFolder("/Users/p/My.apps/OpenKingdoms/", out, sizeof out) == 0);
    ASSERT(Paths_BundleFolder("/Users/p/Old.app.bak/OpenKingdoms/", out, sizeof out) == 0);
    ASSERT(Paths_BundleFolder("/Users/p/Tools.app/Other/", out, sizeof out) == 0);
    ASSERT_STR("/Users/p/Tools.app/Other/", out);
    return 0;
}

/* ── clip names, from the screen suite (#545) ── */

/* The browser mounts each clip under its lower cased name and an
 * install spells them in capitals, so the lookup tries the case both
 * ways. An empty file stands in for the clip: only the open is asked. */
static int test_bink_clip_lookup_forgives_the_names_case(void) {
    scratch_mkdir("test_paths_scratch");
    scratch_mkdir("test_paths_scratch/clipcase");
    scratch_mkdir("test_paths_scratch/clipcase/Movies");
    ASSERT(scratch_touch("test_paths_scratch/clipcase/Movies/logo.bik") == 0);
    Paths_SetGameDir("test_paths_scratch/clipcase");
    char path[1024];
    int lower = find_clip("Movies/logo.bik", path, sizeof path);
    int upper = find_clip("Movies/LOGO.BIK", path, sizeof path);
    int mixed = find_clip("Movies/Logo.bik", path, sizeof path);
    int other = find_clip("Movies/intro.bik", path, sizeof path);
    Paths_SetGameDir(NULL);
    remove("test_paths_scratch/clipcase/Movies/logo.bik");
    ASSERT(lower == 1);
    ASSERT(upper == 1);
    ASSERT(mixed == 1);
    ASSERT(other == 0);
    return 0;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } cases[] = {
        { "override_forward_slashes",     test_override_forward_slashes },
#ifdef _WIN32
        { "override_backslashes",         test_override_backslashes },
#endif
        { "save_dir_is_created",          test_save_dir_is_created },
        { "save_file",                    test_save_file },
        { "settings_override_still_works", test_settings_override_still_works },
        { "settings_hold_text",           test_settings_hold_text_as_well_as_numbers },
        { "settings_keep_enhancements",   test_settings_keep_every_enhancement_spec },
        { "platform_default_restored",    test_platform_default_restored },
        { "config_dir_from_environment",  test_config_dir_from_environment },
        { "test_build_keeps_off_prefs",   test_test_build_never_reaches_player_prefs },
        { "game_dir_search",              test_game_dir_search },
        { "portable_relative_either_sep", test_portable_relative_either_separator },
        { "portable_game_folder_itself",  test_portable_game_folder_itself },
        { "portable_absolute",            test_portable_absolute },
        { "portable_misread_is_said",     test_portable_misread_is_said },
        { "portable_unwritable_falls_back", test_portable_unwritable_falls_back },
        { "data_dir_argument_wins",       test_data_dir_argument_wins },
        { "bundle_folder",                test_bundle_folder },
        { "bink_clip_lookup_forgives_the_names_case",
          test_bink_clip_lookup_forgives_the_names_case },
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int rc = cases[i].fn();
        printf("%-32s %s\n", cases[i].name, rc == 0 ? "ok" : "FAILED");
        failed += rc;
    }
    if (failed) {
        fprintf(stderr, "test_paths: %d case(s) failed\n", failed);
        return 1;
    }
    printf("test_paths: all cases passed\n");
    return 0;
}
