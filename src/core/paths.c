#include "tak_paths.h"
#include "tak_settings.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <dirent.h>
#endif

/* What this build was configured with: a developer's tree has one, a
 * release build has none. */
#ifndef TAK_GAME_DIR
#  define TAK_GAME_DIR ""
#endif

#ifdef _WIN32
#  include <direct.h>
#  define tak_mkdir(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#  define tak_mkdir(p) mkdir(p, 0755)
#endif

#ifdef __EMSCRIPTEN__
#  include <emscripten.h>
#endif

/* The folder under the organisation's. The game's is OpenKingdoms. The
 * okengine library names its own, so a host never shares the game's
 * options.cfg. */
#ifndef TAK_PREF_APP
#  define TAK_PREF_APP "OpenKingdoms"
#endif

#define PATHS_DIR_MAX  1024
#define PATHS_SUB_MAX  1100

static char s_pref[PATHS_DIR_MAX];
static char s_save[PATHS_SUB_MAX];
static char s_maps[PATHS_SUB_MAX];

static int is_sep(char c) { return c == '/' || c == '\\'; }

/* The separator this directory already uses. Falls back to a forward
 * slash, which every platform including Windows accepts. */
static char dir_sep(const char *dir) {
    size_t n = dir ? strlen(dir) : 0;
    while (n > 0) {
        char c = dir[--n];
        if (is_sep(c)) return c;
    }
    return '/';
}

static void ensure_trailing_sep(char *dir, size_t cap) {
    size_t n = strlen(dir);
    if (n == 0 || n + 2 > cap) return;
    if (is_sep(dir[n - 1])) return;
    dir[n] = dir_sep(dir);
    dir[n + 1] = '\0';
}

/* Create every component of `path`, ignoring failures on components
 * that already exist. An override can name a directory that is not
 * there yet, and a save is not worth losing to a missing parent. */
static void make_dirs(const char *path) {
    char buf[PATHS_SUB_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) return;
    memcpy(buf, path, n + 1);
    for (size_t i = 0; i < n; i++) {
        if (!is_sep(buf[i]) || i == 0) continue;
        /* Skip the root of a Windows drive or a UNC share. */
        if (i == 2 && buf[1] == ':') continue;
        if (is_sep(buf[i - 1])) continue;
        char saved = buf[i];
        buf[i] = '\0';
        tak_mkdir(buf);
        buf[i] = saved;
    }
    tak_mkdir(buf);
}

const char *Paths_PrefDir(void) {
    if (s_pref[0]) return s_pref;
    const char *env = getenv("TAK_CONFIG_DIR");
    if (env && env[0]) {
        snprintf(s_pref, sizeof(s_pref), "%s", env);
        ensure_trailing_sep(s_pref, sizeof(s_pref));
        make_dirs(s_pref);
        return s_pref;
    }
#ifdef TAK_TEST_BUILD
    /* The platform's answer is the player's own options.cfg, so a test
     * binary never asks for it. */
    snprintf(s_pref, sizeof(s_pref), "test_prefs/");
    make_dirs(s_pref);
#else
    char *pref = SDL_GetPrefPath("OpenKingdoms", TAK_PREF_APP);
    if (pref) {
        snprintf(s_pref, sizeof(s_pref), "%s", pref);
        SDL_free(pref);
    } else {
        snprintf(s_pref, sizeof(s_pref), "./");
    }
    ensure_trailing_sep(s_pref, sizeof(s_pref));
#endif
    return s_pref;
}

const char *Paths_SaveDir(void) {
    if (s_save[0]) return s_save;
    const char *pref = Paths_PrefDir();
    char sep = dir_sep(pref);
    snprintf(s_save, sizeof(s_save), "%ssaves%c", pref, sep);
    make_dirs(s_save);
    return s_save;
}

const char *Paths_ReceivedMapDir(void) {
    if (s_maps[0]) return s_maps;
#ifdef __EMSCRIPTEN__
    /* Beside the game files the page keeps, so it is kept with them. */
    snprintf(s_maps, sizeof(s_maps), "/game/Received/");
#else
    const char *pref = Paths_PrefDir();
    char sep = dir_sep(pref);
    snprintf(s_maps, sizeof(s_maps), "%smaps%c", pref, sep);
#endif
    make_dirs(s_maps);
    return s_maps;
}

int Paths_SaveFile(const char *slug, char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!slug || !slug[0]) return -1;
    for (const char *p = slug; *p; p++) {
        if (is_sep(*p) || *p == ':') return -1;
    }
    if (strstr(slug, "..")) return -1;
    int n = snprintf(out, cap, "%s%s.oksave", Paths_SaveDir(), slug);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int ends_with_hpi(const char *name) {
    size_t n = name ? strlen(name) : 0;
    if (n < 4) return 0;
    const char *e = name + n - 4;
    return (e[0] == '.') &&
           (e[1] == 'h' || e[1] == 'H') &&
           (e[2] == 'p' || e[2] == 'P') &&
           (e[3] == 'i' || e[3] == 'I');
}

int Paths_IsGameDir(const char *dir) {
    if (!dir || !dir[0]) return 0;
#ifdef _WIN32
    char pattern[PATHS_SUB_MAX];
    if (snprintf(pattern, sizeof(pattern), "%s/*.hpi", dir) < 0) return 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FindClose(h);
    return 1;
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    struct dirent *ent;
    while (!found && (ent = readdir(d)) != NULL) {
        if (ends_with_hpi(ent->d_name)) found = 1;
    }
    closedir(d);
    return found;
#endif
}

int Paths_PickGameDir(const char *const *candidates, int count,
                      char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!candidates) return -1;
    for (int i = 0; i < count; i++) {
        if (!candidates[i] || !candidates[i][0]) continue;
        if (!Paths_IsGameDir(candidates[i])) continue;
        snprintf(out, cap, "%s", candidates[i]);
        return 0;
    }
    return -1;
}

int Paths_ResolveGameDir(const char *cli, char *out, size_t cap) {
    char beside[PATHS_SUB_MAX];
    beside[0] = '\0';
    char *base = SDL_GetBasePath();
    if (base) {
        snprintf(beside, sizeof(beside), "%sgame", base);
        SDL_free(base);
    }
    /* The usual places a copy sits. Anywhere else is named once and
     * remembered. */
    char home_games[PATHS_SUB_MAX];
    char home_wine[PATHS_SUB_MAX];
    home_games[0] = home_wine[0] = '\0';
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = getenv("USERPROFILE");
    if (home && home[0]) {
        snprintf(home_games, sizeof(home_games),
                 "%s/Games/Total Annihilation Kingdoms", home);
        snprintf(home_wine, sizeof(home_wine),
                 "%s/.wine/drive_c/GOG Games/Total Annihilation Kingdoms", home);
    }
    const char *cands[] = {
        cli,
        getenv("TAK_GAME_DIR"),
        Settings_GetStr(TAK_SETTING_GAME_DIR, ""),
        TAK_GAME_DIR,
        beside,
        "C:/GOG Games/Total Annihilation Kingdoms",
        "C:/Program Files (x86)/GOG Galaxy/Games/Total Annihilation Kingdoms",
        "C:/Program Files (x86)/Cavedog/Total Annihilation Kingdoms",
        home_games,
        home_wine,
    };
    return Paths_PickGameDir(cands, (int)(sizeof(cands) / sizeof(cands[0])),
                             out, cap);
}

static char s_game[PATHS_SUB_MAX] = TAK_GAME_DIR;

void Paths_SetGameDir(const char *dir) {
    snprintf(s_game, sizeof(s_game), "%s", (dir && dir[0]) ? dir : TAK_GAME_DIR);
}

const char *Paths_GameDir(void) { return s_game; }

void Paths_SetOverride(const char *dir) {
    if (dir && dir[0]) {
        snprintf(s_pref, sizeof(s_pref), "%s", dir);
        ensure_trailing_sep(s_pref, sizeof(s_pref));
    } else {
        s_pref[0] = '\0';
    }
    s_save[0] = '\0';
    s_maps[0] = '\0';
}

#ifdef __EMSCRIPTEN__
/* EM_JS is C calling out to the page, so nothing has to be added to
 * the exported runtime methods. The page installs Module.syncPrefs
 * when origin private storage is available and leaves it undefined
 * otherwise, which is the private window case. */
EM_JS(void, paths_sync_prefs, (void), {
    if (typeof Module !== 'undefined' && Module.syncPrefs) Module.syncPrefs();
});
#endif

static unsigned s_notify_count;

unsigned Paths_NotifyCount(void) { return s_notify_count; }

void Paths_NotifyPrefWritten(void) {
    s_notify_count++;
#ifdef __EMSCRIPTEN__
    paths_sync_prefs();
#endif
}

#ifdef __EMSCRIPTEN__
EM_JS(void, paths_begin_save_sync, (void), {
    if (typeof Module !== 'undefined' && Module.restoreSaves) Module.restoreSaves();
});

EM_JS(int, paths_saves_pending, (void), {
    if (typeof Module === 'undefined') return 0;
    return Module.savesPending ? 1 : 0;
});
#endif

void Paths_BeginSaveSync(void) {
#ifdef __EMSCRIPTEN__
    paths_begin_save_sync();
#endif
}

static int s_pretend_pending = -1;   /* -1 means ask the host */

void Paths_PretendSavesArePending(int pending) {
    s_pretend_pending = pending < 0 ? -1 : (pending ? 1 : 0);
}

int Paths_SavesPending(void) {
    if (s_pretend_pending >= 0) return s_pretend_pending;
#ifdef __EMSCRIPTEN__
    return paths_saves_pending();
#else
    return 0;
#endif
}
