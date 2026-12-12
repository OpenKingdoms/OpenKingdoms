#ifndef TAK_PATHS_H
#define TAK_PATHS_H

#include <stddef.h>

/* One resolver for every file the game writes on the player's behalf:
 * options.cfg, saved games, and anything later that outlives a session.
 *
 * The preference directory is SDL's, built from "OpenKingdoms" as both
 * the organisation and the application, so it is doubled on disk. That
 * is left alone on purpose: changing it would orphan the options.cfg
 * players already have. See docs/notes/files.md.
 *
 * Separators are never assumed. SDL hands back a backslash path on
 * Windows and a forward slash path everywhere else, so anything this
 * module appends reuses whichever separator the directory already
 * carries and a composed path never mixes the two. */

/* The preference directory, always with a trailing separator. An
 * override wins, then --data-dir, then TAK_CONFIG_DIR in the
 * environment, then portable.ini beside the game, then the platform's
 * directory. A folder one of those names that cannot be made or written
 * is passed over for the platform's, and Paths_DataProblem says so. A
 * test build (TAK_TEST_BUILD, which CMake gives every test binary) never
 * takes the platform's and uses test_prefs/ under the working directory
 * instead. */
const char *Paths_PrefDir(void);

/* Portable mode: this file beside the game puts the player's files in
 * the folder its one line names, data=<folder>, relative to the game's
 * folder unless absolute, either separator on any system. No line, or
 * data=., is the game's folder itself. Our own addition: the original
 * kept everything in its install folder and had no choice to make. */
#define TAK_PORTABLE_FILE "portable.ini"

typedef enum PathsDataFrom {
    PATHS_DATA_PLATFORM = 0,   /* the system's per-user folder */
    PATHS_DATA_PORTABLE,       /* portable.ini */
    PATHS_DATA_ENV,            /* TAK_CONFIG_DIR */
    PATHS_DATA_ARG,            /* --data-dir */
    PATHS_DATA_OVERRIDE        /* Paths_SetOverride */
} PathsDataFrom;

PathsDataFrom Paths_DataFrom(void);

/* Why the folder asked for was not used, for the log and the screen,
 * or "" when nothing went wrong. */
#define TAK_PATHS_PROBLEM_MAX 1400
const char *Paths_DataProblem(void);

/* --data-dir: the folder for the player's files, relative to the
 * working directory unless absolute. NULL or "" clears it. */
void Paths_SetDataDirArg(const char *dir);

/* The folder portable.ini is looked for in, with its trailing
 * separator. NULL asks the platform again, which a test build never
 * does: a test names its own or there is none. */
void Paths_SetExeDir(const char *dir);

/* That folder into out, "" when there is none to look in: in a browser,
 * and in a test build that named none. */
void Paths_ExeDir(char *out, size_t cap);

/* The folder holding a macOS app bundle when `base` is inside one
 * ("/Games/OpenKingdoms.app/Contents/Resources/" gives "/Games/"), so
 * portable.ini sits beside the .app a player sees. Returns 1 when it
 * cut, 0 with `base` copied unchanged. Pure, so any system tests it. */
int Paths_BundleFolder(const char *base, char *out, size_t cap);

/* The saved game directory under it, created on first use. */
const char *Paths_SaveDir(void);

/* Where maps other players sent are kept, created on first use: maps
 * under the preference directory, and in a browser a folder beside the
 * game files the page keeps. Never the game folder itself. */
const char *Paths_ReceivedMapDir(void);

/* Full path of one save. Returns 0 on success, -1 when the slug is
 * unusable or the buffer is too small. A slug carrying a separator, a
 * drive colon or a parent reference is refused: the display name lives
 * inside the file, so the slug never has to be anything but a plain
 * file name. */
int Paths_SaveFile(const char *slug, char *out, size_t cap);

/* Point every path at `dir` instead of the platform default. NULL or
 * an empty string restores the default. Tests use this, and
 * Settings_SetDirectory is a thin wrapper over it. */
void Paths_SetOverride(const char *dir);

/* Where the resolved game directory is remembered between runs. */
#define TAK_SETTING_GAME_DIR "GameDirectory"

/* Does this directory hold the game's .hpi archives? */
int Paths_IsGameDir(const char *dir);

/* The first candidate that does. Returns 0 and fills `out`, or -1 and
 * leaves it empty. */
int Paths_PickGameDir(const char *const *candidates, int count,
                      char *out, size_t cap);

/* The player's own copy of the game. A shipped binary cannot carry the
 * path its build machine used, so this searches in order: `cli`, the
 * TAK_GAME_DIR environment variable, what was saved last run, what this
 * build was configured with, a `game` folder beside the binary, then the
 * usual install locations. Returns 0 and fills `out`. */
int Paths_ResolveGameDir(const char *cli, char *out, size_t cap);

/* The directory this run resolved to, for anything reading game content
 * off the disk rather than out of the archives. The compiled-in path
 * until main resolves one; NULL or empty puts that back. */
void Paths_SetGameDir(const char *dir);
const char *Paths_GameDir(void);

/* Tell the host that something under the preference directory changed.
 * A no-op on the desktop, where the write already reached the disk. In
 * the browser the write landed in a filesystem that dies with the tab,
 * so this asks the page to copy it out to origin private storage. */
void Paths_NotifyPrefWritten(void);
/* How many times that has been called, for a test of how often a
 * writer asks. */
unsigned Paths_NotifyCount(void);

/* Bring the saved games this machine holds into the filesystem the
 * game reads, and say whether that is still happening.
 *
 * On a desktop they are already there: the first does nothing and the
 * second always answers no. In a browser they live in origin private
 * storage, which can only be read a promise at a time, so the copy
 * runs while the dialog is open and the dialog waits for it.
 *
 * The page used to do this at boot, which charged every player the
 * price of every save they had ever made before the main menu drew,
 * whether or not they were going to load one. */
void Paths_BeginSaveSync(void);
int  Paths_SavesPending(void);

/* Answer the question above with `pending` instead of asking the host,
 * so a desktop test can drive the case only a browser reaches. -1 puts
 * it back to asking. */
void Paths_PretendSavesArePending(int pending);

#endif
