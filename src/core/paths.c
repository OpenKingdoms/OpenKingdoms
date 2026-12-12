#include "tak_paths.h"
#include "tak_settings.h"
#include "tak_util.h"

#include <SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <sys/types.h>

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
#  include <process.h>
#  define tak_mkdir(p) _mkdir(p)
#  define tak_getpid() _getpid()
#else
#  include <unistd.h>
#  define tak_getpid() getpid()
#  include <sys/stat.h>
#  include <sys/types.h>
#  define tak_mkdir(p) mkdir(p, 0755)
#endif

#ifdef __EMSCRIPTEN__
#  include <emscripten.h>
#endif

#define PATHS_DIR_MAX  1024
#define PATHS_SUB_MAX  1100

static char s_pref[PATHS_DIR_MAX];
static char s_save[PATHS_SUB_MAX];
static char s_maps[PATHS_SUB_MAX];

/* What chose s_pref, and why a folder asked for was passed over. */
static PathsDataFrom s_from;
static char s_problem[TAK_PATHS_PROBLEM_MAX];
static char s_arg[PATHS_DIR_MAX];     /* --data-dir */
static char s_exe[PATHS_DIR_MAX];     /* a test's stand-in for the game's folder */
static int  s_exe_set;

#ifdef _WIN32
#  define NATIVE_SEP '\\'
#else
#  define NATIVE_SEP '/'
#endif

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

#ifdef _WIN32
/* SDL and a UTF-8 portable.ini speak UTF-8, and the C runtime's narrow
 * calls speak the ANSI code page, so a name like Jos\xc3\xa9 is made
 * the latter's. Left alone when it is not UTF-8 or will not fit. */
static void to_runtime_chars(char *s, size_t cap) {
    int ascii = 1;
    for (const char *c = s; *c; c++) if ((unsigned char)*c >= 0x80) ascii = 0;
    if (ascii || GetACP() == CP_UTF8) return;
    wchar_t wide[PATHS_DIR_MAX];
    char narrow[PATHS_DIR_MAX];
    BOOL lossy = FALSE;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, wide, PATHS_DIR_MAX)) return;
    int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wide, -1, narrow,
                                (int)sizeof narrow, NULL, &lossy);
    if (n > 0 && !lossy && (size_t)n <= cap) memcpy(s, narrow, (size_t)n);
}
#else
static void to_runtime_chars(char *s, size_t cap) { (void)s; (void)cap; }
#endif

int Paths_BundleFolder(const char *base, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!base) return 0;
    snprintf(out, cap, "%s", base);
    /* The first component named <something>.app that is the last one or
     * is followed by Contents: the bundle a player sees in the Finder. */
    size_t n = strlen(out);
    size_t comp = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && !is_sep(out[i])) continue;
        size_t len = i - comp;
        if (len > 4 && tak_strnicmp(out + i - 4, ".app", 4) == 0) {
            const char *rest = out + i;
            while (*rest && is_sep(*rest)) rest++;
            if (!*rest || (tak_strnicmp(rest, "Contents", 8) == 0 &&
                           (!rest[8] || is_sep(rest[8])))) {
                out[comp] = '\0';
                if (!out[0]) snprintf(out, cap, "./");
                return 1;
            }
        }
        comp = i + 1;
    }
    return 0;
}

/* The folder portable.ini is looked for in, with its trailing
 * separator, or "" when there is none to look in. */
static void exe_dir(char *out, size_t cap) {
    out[0] = '\0';
    if (s_exe_set) {
        snprintf(out, cap, "%s", s_exe);
    } else {
#if !defined(TAK_TEST_BUILD) && !defined(__EMSCRIPTEN__)
        /* A test binary looks beside itself only when a test says so,
         * and a browser keeps the player's files in the page. */
        char *base = SDL_GetBasePath();
        if (base) {
#  ifdef __APPLE__
            /* Inside an app bundle SDL answers Contents/Resources. */
            Paths_BundleFolder(base, out, cap);
#  else
            snprintf(out, cap, "%s", base);
#  endif
            SDL_free(base);
            to_runtime_chars(out, cap);
        }
#endif
    }
    ensure_trailing_sep(out, cap);
}

static int is_absolute(const char *p) {
    if (is_sep(p[0])) return 1;
#ifdef _WIN32
    if (isalpha((unsigned char)p[0]) && p[1] == ':') return 1;
#endif
    return 0;
}

/* Either separator becomes this platform's, "." components go, and
 * runs of separators fold to one except a UNC path's leading pair. */
static void tidy_path(char *p) {
    size_t n = strlen(p), r = 0, w = 0;
    for (size_t i = 0; i < n; i++) if (is_sep(p[i])) p[i] = NATIVE_SEP;
#ifdef _WIN32
    if (n >= 2 && p[1] == ':') { w = r = 2; }
    else if (n >= 2 && p[0] == NATIVE_SEP && p[1] == NATIVE_SEP) { w = r = 2; }
#endif
    if (r < n && p[r] == NATIVE_SEP) { p[w++] = p[r++]; }
    size_t root = w;
    while (r < n) {
        size_t s = r;
        while (r < n && p[r] != NATIVE_SEP) r++;
        size_t len = r - s;
        if (r < n) r++;
        if (len == 0 || (len == 1 && p[s] == '.')) continue;
        if (w > root) p[w++] = NATIVE_SEP;
        memmove(p + w, p + s, len);
        w += len;
    }
    p[w] = '\0';
}

/* `path` as a folder, relative ones under `base` and ~ the home
 * folder. On Windows \x is on the game's own drive and C:x is C:\x,
 * never wherever that drive's current folder is. -1 when too long. */
static int resolve_under(const char *base, const char *path, char *out, size_t cap) {
    char raw[PATHS_DIR_MAX];
    int n;
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
#else
    const char *home = getenv("HOME");
#endif
    if (path[0] == '~' && (!path[1] || is_sep(path[1])) && home && home[0]) {
        n = snprintf(raw, sizeof raw, "%s/%s", home, path[1] ? path + 2 : "");
#ifdef _WIN32
    } else if (is_sep(path[0]) && !is_sep(path[1]) && base[0] && base[1] == ':') {
        n = snprintf(raw, sizeof raw, "%c:%s", base[0], path);
    } else if (isalpha((unsigned char)path[0]) && path[1] == ':' && path[2] && !is_sep(path[2])) {
        n = snprintf(raw, sizeof raw, "%c:\\%s", path[0], path + 2);
#endif
    } else if (path[0] && is_absolute(path)) {
        n = snprintf(raw, sizeof raw, "%s", path);
    } else {
        n = snprintf(raw, sizeof raw, "%s%s", base, path);
    }
    if (n < 0 || (size_t)n >= sizeof raw) return -1;
    tidy_path(raw);
    if (!raw[0]) snprintf(raw, sizeof raw, ".");
    if (strlen(raw) + 2 > cap || strlen(raw) + 2 > sizeof raw) return -1;
    snprintf(out, cap, "%s", raw);
    size_t k = strlen(out);
    if (!is_sep(out[k - 1])) { out[k] = NATIVE_SEP; out[k + 1] = '\0'; }
    return 0;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = '\0';
    return s;
}


/* UTF-16 as Windows PowerShell writes it, to UTF-8, in place. */
static size_t from_utf16(unsigned char *b, size_t n, int big) {
    size_t w = 0;
    for (size_t i = 2; i + 1 < n; i += 2) {
        unsigned u = big ? (unsigned)(b[i] << 8 | b[i + 1]) : (unsigned)(b[i] | b[i + 1] << 8);
        if (u >= 0xD800 && u < 0xE000) u = '?';
        if (u < 0x80) b[w++] = (unsigned char)u;
        else if (u < 0x800) { b[w++] = (unsigned char)(0xC0 | u >> 6); b[w++] = (unsigned char)(0x80 | (u & 0x3F)); }
        else if (w + 3 <= i) {
            b[w++] = (unsigned char)(0xE0 | u >> 12);
            b[w++] = (unsigned char)(0x80 | ((u >> 6) & 0x3F));
            b[w++] = (unsigned char)(0x80 | (u & 0x3F));
        }
    }
    b[w] = '\0';
    return w;
}

/* portable.ini in `dir`: 0 when there is none, 1 with the folder its
 * data= line names in `value` ("" for the game's own), -1 when it
 * cannot be read and -2 when it holds lines but no data= line, which
 * is a file someone meant and got wrong. Blank, [section], # and ;
 * lines are skipped, and so is a " ;" or " #" comment after a value. */
static int read_portable(const char *dir, char *value, size_t cap) {
    char path[PATHS_SUB_MAX];
    value[0] = '\0';
    if (!dir[0]) return 0;
    snprintf(path, sizeof path, "%s%s", dir, TAK_PORTABLE_FILE);
    struct stat st;
    if (stat(path, &st) != 0) {
        /* Explorer hides the .txt Notepad adds. */
        snprintf(path, sizeof path, "%s%s.txt", dir, TAK_PORTABLE_FILE);
        return stat(path, &st) == 0 ? -3 : 0;
    }
    if ((st.st_mode & S_IFMT) != S_IFREG || st.st_size > 16384) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    static unsigned char buf[16384 + 4];
    size_t n = fread(buf, 1, sizeof buf - 4, f);
    int bad = ferror(f);
    fclose(f);
    if (bad) return -1;
    buf[n] = '\0';
    char *text = (char *)buf;
    if (n >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) n = from_utf16(buf, n, 0);
    else if (n >= 2 && buf[0] == 0xFE && buf[1] == 0xFF) n = from_utf16(buf, n, 1);
    else if (n >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) text += 3;
    int lines = 0, found = 0;
    for (char *line = text; line; ) {
        char *next = strpbrk(line, "\r\n");
        if (next) *next++ = '\0';
        char *s = trim(line);
        line = next;
        if (!s[0] || s[0] == '#' || s[0] == ';' || s[0] == '[') continue;
        lines++;
        char *eq = strchr(s, '=');
        if (!eq || found) continue;
        *eq = '\0';
        if (tak_stricmp(trim(s), "data") != 0) continue;
        char *v = trim(eq + 1);
        for (char *c = v; *c; c++) {
            if ((*c == ';' || *c == '#') && c > v && (c[-1] == ' ' || c[-1] == '\t')) { *c = '\0'; break; }
        }
        v = trim(v);
        size_t len = strlen(v);
        if (len >= 2 && v[0] == '"' && v[len - 1] == '"') { v[len - 1] = '\0'; v++; }
        if (strlen(v) >= cap) return -1;
        snprintf(value, cap, "%s", v);
        found = 1;
    }
    if (!found && lines > 0) return -2;
    return 1;
}

/* Can a file be made in `dir`? The folder is made first if missing. */
static int dir_usable(const char *dir) {
    char probe[PATHS_SUB_MAX];
    int n = snprintf(probe, sizeof probe, "%s.openkingdoms-write-check-%d", dir, (int)tak_getpid());
    if (n < 0 || (size_t)n >= sizeof probe) return 0;
    make_dirs(dir);
    FILE *f = fopen(probe, "wb");
    if (!f) return 0;
    int ok = fputc('k', f) != EOF;
    if (fclose(f) != 0) ok = 0;
    remove(probe);
    return ok;
}

static void platform_dir(void) {
#ifdef TAK_TEST_BUILD
    /* The platform's answer is the player's own options.cfg, so a test
     * binary never asks for it. */
    snprintf(s_pref, sizeof(s_pref), "test_prefs/");
    make_dirs(s_pref);
#else
    char *pref = SDL_GetPrefPath("OpenKingdoms", "OpenKingdoms");
    if (pref) {
        snprintf(s_pref, sizeof(s_pref), "%s", pref);
        SDL_free(pref);
        to_runtime_chars(s_pref, sizeof s_pref);
    } else {
        snprintf(s_pref, sizeof(s_pref), "./");
    }
    ensure_trailing_sep(s_pref, sizeof(s_pref));
#endif
}

/* --data-dir, then TAK_CONFIG_DIR, then portable.ini beside the game,
 * then the platform's folder. A folder asked for that cannot be written
 * is said out loud and passed over, never written past. */
static void resolve_pref(void) {
    char want[PATHS_DIR_MAX];
    const char *who = NULL;
    int ok = 0;
    want[0] = '\0';
    s_problem[0] = '\0';
    const char *env = getenv("TAK_CONFIG_DIR");
    if (s_arg[0]) {
        char arg[PATHS_DIR_MAX];
        snprintf(arg, sizeof arg, "%s", s_arg);
        to_runtime_chars(arg, sizeof arg);
        who = "--data-dir";
        s_from = PATHS_DATA_ARG;
        ok = resolve_under("", arg, want, sizeof want) == 0;
        if (!ok) snprintf(want, sizeof want, "%s", arg);
    } else if (env && env[0]) {
        /* Taken as written, as it always was, and never traded for the
         * player's own folder: a scripted run must leave that alone. */
        s_from = PATHS_DATA_ENV;
        snprintf(s_pref, sizeof s_pref, "%s", env);
        ensure_trailing_sep(s_pref, sizeof s_pref);
        make_dirs(s_pref);
        return;
    } else {
        char dir[PATHS_DIR_MAX], value[PATHS_DIR_MAX];
        exe_dir(dir, sizeof dir);
        int got = read_portable(dir, value, sizeof value);
        if (got == -1) {
            snprintf(s_problem, sizeof s_problem, "%s is beside the game but could "
                     "not be read, so your saves and settings are in the usual "
                     "folder this time.", TAK_PORTABLE_FILE);
        } else if (got == -2) {
            snprintf(s_problem, sizeof s_problem, "%s is beside the game but has no "
                     "data= line, so your saves and settings are in the usual "
                     "folder this time.", TAK_PORTABLE_FILE);
        } else if (got == -3) {
            snprintf(s_problem, sizeof s_problem, "%s.txt is beside the game. Name "
                     "it %s to keep your saves and settings with the game. They "
                     "are in the usual folder this time.", TAK_PORTABLE_FILE,
                     TAK_PORTABLE_FILE);
        } else if (got > 0) {
            who = TAK_PORTABLE_FILE;
            s_from = PATHS_DATA_PORTABLE;
            to_runtime_chars(value, sizeof value);
            ok = resolve_under(dir, value, want, sizeof want) == 0;
            if (!ok) snprintf(want, sizeof want, "%s%s", dir, value);
        }
    }
    if (who && ok && dir_usable(want)) {
        snprintf(s_pref, sizeof s_pref, "%s", want);
        return;
    }
    if (who) {
        /* Short enough for the game's one button box. */
        char shown[64];
        size_t n = strlen(want);
        if (n < sizeof shown) {
            snprintf(shown, sizeof shown, "%s", want);
        } else {
            size_t tail = n - 40;
            while (tail < n && ((unsigned char)want[tail] & 0xC0) == 0x80) tail++;
            snprintf(shown, sizeof shown, "...%s", want + tail);
        }
        snprintf(s_problem, sizeof s_problem,
                 "Your saves and settings could not go where %s says:\n%s\n"
                 "They are in the usual folder this time.", who, shown);
    }
    s_from = PATHS_DATA_PLATFORM;
    platform_dir();
    if (who) {
        fprintf(stderr, "Files: %s names %s, which could not be made or "
                "written to. Saves and settings go to %s instead.\n",
                who, want, s_pref);
    } else if (s_problem[0]) {
        fprintf(stderr, "Files: %s Using %s\n", s_problem, s_pref);
    }
}

const char *Paths_PrefDir(void) {
    if (!s_pref[0]) resolve_pref();
    return s_pref;
}

PathsDataFrom Paths_DataFrom(void) {
    (void)Paths_PrefDir();
    return s_from;
}

const char *Paths_DataProblem(void) {
    (void)Paths_PrefDir();
    return s_problem;
}

static void forget_resolved(void) {
    s_pref[0] = '\0';
    s_save[0] = '\0';
    s_maps[0] = '\0';
}

void Paths_SetDataDirArg(const char *dir) {
    snprintf(s_arg, sizeof s_arg, "%s", dir ? dir : "");
    forget_resolved();
}

void Paths_SetExeDir(const char *dir) {
    s_exe_set = dir != NULL;
    snprintf(s_exe, sizeof s_exe, "%s", dir ? dir : "");
    forget_resolved();
}

void Paths_ExeDir(char *out, size_t cap) {
    if (!out || cap == 0) return;
    exe_dir(out, cap);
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
    forget_resolved();
    if (dir && dir[0]) {
        snprintf(s_pref, sizeof(s_pref), "%s", dir);
        ensure_trailing_sep(s_pref, sizeof(s_pref));
        s_from = PATHS_DATA_OVERRIDE;
        s_problem[0] = '\0';
    }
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
