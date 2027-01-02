#include "tak_hpi.h"
#include "tak_util.h"
#include "tak_memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dirent.h>
#  include <fnmatch.h>
#endif

/* ═══════════════════════════════════════════════════════════════════
 *  Platform directory scanning
 *
 *  scan_directory  -- flat scan: returns all files matching an extension
 *  walk_directory  -- recursive scan: returns all files matching a glob
 *
 *  Both return an allocated array of full paths. Caller frees each
 *  string and the array itself.
 * ═══════════════════════════════════════════════════════════════════ */

/* Dynamic string array used by scan/walk helpers */
typedef struct FileList {
    char **paths;
    size_t count;
    size_t capacity;
} FileList;

static int filelist_init(FileList *fl, size_t initial_cap) {
    fl->paths = (char **)tak_malloc(sizeof(char *) * initial_cap);
    if (!fl->paths) return -1;
    fl->count = 0;
    fl->capacity = initial_cap;
    return 0;
}

static int filelist_push(FileList *fl, const char *path) {
    if (fl->count == fl->capacity) {
        size_t new_cap = fl->capacity * 2;
        char **tmp = (char **)tak_realloc(fl->paths, sizeof(char *) * new_cap);
        if (!tmp) return -1;
        fl->paths = tmp;
        fl->capacity = new_cap;
    }
    fl->paths[fl->count] = tak_strdup(path);
    if (!fl->paths[fl->count]) return -1;
    fl->count++;
    return 0;
}

static void filelist_free(FileList *fl) {
    for (size_t i = 0; i < fl->count; i++) tak_free(fl->paths[i]);
    tak_free(fl->paths);
    fl->paths = NULL;
    fl->count = 0;
    fl->capacity = 0;
}

static int has_extension(const char *name, const char *ext) {
    size_t name_len = strlen(name);
    size_t ext_len = strlen(ext);
    if (name_len < ext_len) return 0;
    return tak_strnicmp(name + name_len - ext_len, ext, ext_len) == 0;
}

/* Scan a single directory (non-recursive) for files with a given extension.
 * Returns 0 on success, -1 on failure.
 * On success, *out_files is a malloc'd array of strdup'd full paths,
 * and *out_count is the number of entries. Caller frees both. */
static int scan_directory(const char *dir, const char *extension,
                          char ***out_files, int *out_count) {
    FileList fl;
    if (filelist_init(&fl, 16) != 0) return -1;

#ifdef _WIN32
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof(pattern), "%s\\*", dir);

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        tak_free(fl.paths);
        return -1;
    }

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!has_extension(fd.cFileName, extension)) continue;

        char full_path[MAX_PATH];
        snprintf(full_path, sizeof(full_path), "%s\\%s", dir, fd.cFileName);
        if (filelist_push(&fl, full_path) != 0) {
            filelist_free(&fl);
            FindClose(h);
            return -1;
        }
    } while (FindNextFileA(h, &fd));

    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) { tak_free(fl.paths); return -1; }

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_type == DT_DIR) continue;
        if (!has_extension(ent->d_name, extension)) continue;

        char full_path[4096];
        snprintf(full_path, sizeof(full_path), "%s/%s", dir, ent->d_name);
        if (filelist_push(&fl, full_path) != 0) {
            filelist_free(&fl);
            closedir(d);
            return -1;
        }
    }

    closedir(d);
#endif

    *out_files = fl.paths;
    *out_count = (int)fl.count;
    return 0;
}

/* Walk a directory tree recursively, collecting all non-directory files
 * matching a glob pattern. Patterns WITHOUT a '/' match against the
 * leaf filename (historic behavior); patterns WITH a '/' match against
 * the path relative to the walk root — this is what makes
 * VFS_ListFiles("data/canbuild/x/*.tdf") work for loose files (the old
 * leaf-only match silently found nothing for subdirectory globs).
 * Case-insensitive. Returns 0 on success, -1 on failure. */
static uint64_t g_walked_dirs;

static int walk_directory_impl(const char *dir, const char *rel_prefix,
                               const char *glob_pattern, FileList *fl) {
    const int pattern_has_dir = (strchr(glob_pattern, '/') != NULL);
    g_walked_dirs++;
#ifdef _WIN32
    char search[MAX_PATH];
    snprintf(search, sizeof(search), "%s\\*", dir);

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(search, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0; /* empty or inaccessible */

    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;

        char full_path[MAX_PATH];
        snprintf(full_path, sizeof(full_path), "%s\\%s", dir, fd.cFileName);
        char rel_path[MAX_PATH];
        if (rel_prefix[0])
            snprintf(rel_path, sizeof(rel_path), "%s/%s", rel_prefix, fd.cFileName);
        else
            snprintf(rel_path, sizeof(rel_path), "%s", fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (walk_directory_impl(full_path, rel_path, glob_pattern, fl) != 0) {
                FindClose(h);
                return -1;
            }
        } else {
            char *norm = normalize_path(pattern_has_dir ? rel_path : fd.cFileName);
            if (norm) {
                if (glob_path_match(glob_pattern, norm)) {
                    if (filelist_push(fl, full_path) != 0) {
                        tak_free(norm);
                        FindClose(h);
                        return -1;
                    }
                }
                tak_free(norm);
            }
        }
    } while (FindNextFileA(h, &fd));

    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;

        char full_path[4096];
        snprintf(full_path, sizeof(full_path), "%s/%s", dir, ent->d_name);
        char rel_path[4096];
        if (rel_prefix[0])
            snprintf(rel_path, sizeof(rel_path), "%s/%s", rel_prefix, ent->d_name);
        else
            snprintf(rel_path, sizeof(rel_path), "%s", ent->d_name);

        struct stat st;
        if (stat(full_path, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            if (walk_directory_impl(full_path, rel_path, glob_pattern, fl) != 0) {
                closedir(d);
                return -1;
            }
        } else {
            char *norm = normalize_path(pattern_has_dir ? rel_path : ent->d_name);
            if (norm) {
                if (glob_path_match(glob_pattern, norm)) {
                    if (filelist_push(fl, full_path) != 0) {
                        tak_free(norm);
                        closedir(d);
                        return -1;
                    }
                }
                tak_free(norm);
            }
        }
    }

    closedir(d);
#endif

    return 0;
}

/* One directory entry of `dir` whose name matches `name` ignoring case,
 * copied into out. 0 when there is one. The extracted tree's own case
 * ("maps/Maps") need not match the pattern's. */
static int find_dir_entry_ci(const char *dir, const char *name,
                             char *out, size_t cap) {
#ifdef _WIN32
    char probe[MAX_PATH];
    snprintf(probe, sizeof(probe), "%s\\%s", dir, name);
    DWORD attr = GetFileAttributesA(probe);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return -1;
    snprintf(out, cap, "%s", name);
    return 0;
#else
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *ent;
    int rc = -1;
    while ((ent = readdir(d)) != NULL) {
        if (tak_stricmp(ent->d_name, name) == 0) {
            snprintf(out, cap, "%s", ent->d_name);
            rc = 0;
            break;
        }
    }
    closedir(d);
    return rc;
#endif
}

static int walk_directory(const char *dir, const char *glob_pattern, char ***out_files, int *out_count) {
    FileList fl;
    if (filelist_init(&fl, 32) != 0) return -1;

    /* A pattern with a directory in it only matches under its literal
     * leading folders ("data/canbuild/arabuild" in
     * "data/canbuild/arabuild/*.tdf"), so the walk starts there rather
     * than at the root of the whole extracted tree. */
    char start[4096], rel[4096];
    snprintf(start, sizeof(start), "%s", dir);
    rel[0] = '\0';
    if (strchr(glob_pattern, '/')) {
        const char *seg = glob_pattern;
        const char *slash;
        while ((slash = strchr(seg, '/')) != NULL) {
            char name[256];
            size_t n = (size_t)(slash - seg);
            if (n == 0 || n >= sizeof(name)) break;
            memcpy(name, seg, n);
            name[n] = '\0';
            if (strpbrk(name, "*?")) break;
            char actual[256];
            if (find_dir_entry_ci(start, name, actual, sizeof(actual)) != 0) {
                /* Nothing can match under a folder that is not there. */
                *out_files = fl.paths;
                *out_count = 0;
                return 0;
            }
            size_t sl = strlen(start), rl = strlen(rel);
#ifdef _WIN32
            snprintf(start + sl, sizeof(start) - sl, "\\%s", actual);
#else
            snprintf(start + sl, sizeof(start) - sl, "/%s", actual);
#endif
            snprintf(rel + rl, sizeof(rel) - rl, "%s%s", rl ? "/" : "", actual);
            seg = slash + 1;
        }
    }

    if (walk_directory_impl(start, rel, glob_pattern, &fl) != 0) {
        filelist_free(&fl);
        return -1;
    }

    *out_files = fl.paths;
    *out_count = (int)fl.count;
    return 0;
}

/* ═══════════════════════════════════════════════════════════════════
 *  VFS state
 * ═══════════════════════════════════════════════════════════════════ */

/* Mount groups, in the order the original mounts them. A map pack
 * only ever serves its kmap/ folder, so dropping one into Maps
 * cannot replace game data. */
typedef enum {
    VFS_ARCHIVE_HPI = 0,
    VFS_ARCHIVE_UFO = 1,
    VFS_ARCHIVE_KMP = 2,
    VFS_ARCHIVE_MOD = 3,
    /* A map pack another player sent, kept in the player's own folder.
     * It serves kmap/ alone, as a game folder pack does. */
    VFS_ARCHIVE_RECEIVED = 4
} VFSArchiveKind;

static int is_pack_kind(uint8_t kind) {
    return kind == VFS_ARCHIVE_KMP || kind == VFS_ARCHIVE_RECEIVED;
}

static char **archive_paths = NULL;
static uint8_t *archive_kinds = NULL;
static size_t total_archive_count = 0;
static HPIArchive **archives = NULL;
static char *local_dir = NULL;
/* The folder the game itself is in. Kept for the one reader
 * below, which is the only way a loose file there is found. */
static char *game_root = NULL;
static int vfs_initialized = 0;
static VFSMountFilter vfs_mount_filter = NULL;
/* Where received map packs are kept, mounted after the game's own. */
static char *received_dir = NULL;
static unsigned vfs_generation = 0;

void VFS_SetMountFilter(VFSMountFilter keep) {
    vfs_mount_filter = keep;
}

/* Drop the archives the mount filter turns away, keeping the order. */
static void vfs_filter_mounts(char **files, int *count) {
    if (!vfs_mount_filter || !files || !count) return;
    int kept = 0;
    for (int i = 0; i < *count; i++) {
        const char *base = files[i];
        for (const char *p = files[i]; *p; p++)
            if (*p == '/' || *p == '\\') base = p + 1;
        if (vfs_mount_filter(base)) files[kept++] = files[i];
        else tak_free(files[i]);
    }
    *count = kept;
}

/* The mod archives the next VFS_Init mounts over the game's own, in the
 * order their preset lists them. Kept across a shutdown, so a remount
 * brings the same mods back. */
static char **mod_pending = NULL;
static int mod_pending_count = 0;

void VFS_SetModArchives(const char *const *paths, int count) {
    for (int i = 0; i < mod_pending_count; i++) tak_free(mod_pending[i]);
    tak_free(mod_pending);
    mod_pending = NULL;
    mod_pending_count = 0;
    if (!paths || count <= 0) return;
    mod_pending = (char **)tak_calloc((size_t)count, sizeof(char *));
    if (!mod_pending) return;
    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        mod_pending[mod_pending_count] = tak_strdup(paths[i]);
        if (mod_pending[mod_pending_count]) mod_pending_count++;
    }
}

static int mod_dir_count_now(void);

int VFS_ModArchiveCount(void) {
    int n = mod_dir_count_now();
    for (size_t i = 0; i < total_archive_count; i++)
        if (archive_kinds[i] == VFS_ARCHIVE_MOD) n++;
    return n;
}

static int is_kmap_path(const char *path) {
    return path && tak_strnicmp(path, "kmap/", 5) == 0;
}

/* The archive holding the copy of the path the game should read, or
 * -1. The original keeps every mounted archive in one list and takes
 * the copy with the newer entry date, leaving the earlier mount in
 * place on a tie (legacy:259289). */
static int vfs_pick_archive(const char *path) {
    int best = -1;
    uint32_t best_date = 0;
    int kmap = is_kmap_path(path);
    for (size_t i = 0; i < total_archive_count; i++) {
        if (is_pack_kind(archive_kinds[i]) && !kmap) continue;
        uint32_t date = 0;
        if (!HPI_FindFile(archives[i], path, &date)) continue;
        /* A mod's copy beats the game's whatever the dates say, and a
         * later mod beats an earlier one, the way a preset stacks
         * them. */
        int mod = archive_kinds[i] == VFS_ARCHIVE_MOD;
        int best_mod = best >= 0 && archive_kinds[best] == VFS_ARCHIVE_MOD;
        if (best < 0 || (mod && !best_mod) || (mod && best_mod) ||
            (!mod && !best_mod && date > best_date)) {
            best = (int)i;
            best_date = date;
        }
    }
    return best;
}

static int path_cmp(const void *a, const void *b) {
    const char *sa = *(const char **)a;
    const char *sb = *(const char **)b;
    return tak_stricmp(sa, sb);
}

static int build_loose_path(char *buf, size_t buf_size,
                            const char *dir, const char *relative) {
    int n = snprintf(buf, buf_size, "%s/%s", dir, relative);
    return (n > 0 && (size_t)n < buf_size) ? 0 : -1;
}

#ifdef _WIN32
/* NTFS lookups already ignore case. */
#define vfs_fixup_case(path) ((void)(path))
#else
/* Case-insensitive path resolution for case-sensitive filesystems
 * (Linux, Emscripten MEMFS). Game data and code paths were authored on
 * Windows where case never mattered, so mixed-case references are
 * common. When the exact path misses, resolve each component against
 * the actual directory listing and rewrite the buffer in place —
 * case-insensitively equal names always have equal length, so the
 * rewrite never grows the string. */
static int vfs_fixup_case_r(char *path) {
    struct stat st;
    if (stat(path, &st) == 0) return 0;
    char *slash = strrchr(path, '/');
    if (!slash || slash == path) return -1;
    *slash = '\0';
    int parent_ok = vfs_fixup_case_r(path);
    if (parent_ok != 0) { *slash = '/'; return -1; }
    DIR *d = opendir(path);
    *slash = '/';
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d)) != NULL) {
        if (tak_stricmp(e->d_name, slash + 1) == 0) {
            strcpy(slash + 1, e->d_name);
            found = 0;
            break;
        }
    }
    closedir(d);
    return found;
}
static void vfs_fixup_case(char *path) { (void)vfs_fixup_case_r(path); }
#endif

/* ═══════════════════════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════════════════════ */

/* The mod folders the current mount reads loose files from, first to
 * last. A later folder beats an earlier one, and every folder beats the
 * archives, so a file a modder edits is the file the game reads. */
static char **mod_dirs = NULL;
static int mod_dir_count = 0;

static int mod_dir_count_now(void) { return mod_dir_count; }

static void mod_dirs_free(void) {
    for (int i = 0; i < mod_dir_count; i++) tak_free(mod_dirs[i]);
    tak_free(mod_dirs);
    mod_dirs = NULL;
    mod_dir_count = 0;
}

static int is_directory(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 && (st.st_mode & S_IFDIR);
}

static int loose_path_in(const char *dir, const char *path, char *full, size_t cap) {
    if (build_loose_path(full, cap, dir, path) != 0) return 0;
    vfs_fixup_case(full);
    struct stat st;
    return stat(full, &st) == 0 && !(st.st_mode & S_IFDIR);
}

static const char *strip_archive_prefix(const char *path, size_t *out_archive);

/* The mod folder holding this path, the last one first, as a full path.
 * A folder mod keeps files at their paths inside the archives, so
 * data/guis/x.gui is also looked for as guis/x.gui (docs/MODDING.md). */
static int mod_dir_find(const char *path, char *full, size_t cap) {
    const char *alt = strip_archive_prefix(path, NULL);
    for (int i = mod_dir_count; i-- > 0;)
        if (loose_path_in(mod_dirs[i], path, full, cap) ||
            (alt && loose_path_in(mod_dirs[i], alt, full, cap)))
            return 1;
    return 0;
}

static int read_whole(const char *full, void **out_data, uint32_t *out_size) {
    FILE *fp = fopen(full, "rb");
    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long len = ftell(fp);
    if (len < 0) { fclose(fp); return -1; }
    fseek(fp, 0, SEEK_SET);
    *out_size = (uint32_t)len;
    *out_data = tak_malloc(len ? (size_t)len : 1);
    if (!*out_data) { fclose(fp); return -1; }
    size_t nread = fread(*out_data, 1, (size_t)len, fp);
    fclose(fp);
    if (nread != (size_t)len) {
        tak_free(*out_data);
        *out_data = NULL;
        *out_size = 0;
        return -1;
    }
    return 0;
}

int VFS_Init(const char *game_dir, const char *loose_dir) {
    if (vfs_initialized) {
        fprintf(stderr, "VFS_Init called multiple times without shutdown!\n");
        return -1;
    }

    /* An empty string is no folder. Taken as one it becomes a loose
     * file root of "", and every listing walks the drive. */
    if (!game_dir || !game_dir[0]) return -1;
    game_root = tak_strdup(game_dir);
    if (!game_root) return -1;

    if (loose_dir && loose_dir[0]) {
        local_dir = tak_strdup(loose_dir);
        if (!local_dir) return -1;
    }

    /* A mod that is a folder is read loose, over everything else. */
    mod_dirs_free();
    if (mod_pending_count > 0)
        mod_dirs = (char **)tak_calloc((size_t)mod_pending_count, sizeof(char *));
    for (int m = 0; mod_dirs && m < mod_pending_count; m++) {
        if (!is_directory(mod_pending[m])) continue;
        mod_dirs[mod_dir_count] = tak_strdup(mod_pending[m]);
        if (mod_dirs[mod_dir_count]) mod_dir_count++;
    }

    /* Scan the game folder for .hpi then .ufo (flat, not recursive),
     * then its Maps folder for the .kmp map packs. That is the order
     * the original mounts them in (legacy:121111, legacy:121133,
     * legacy:167672), and the order decides ties below. */
    char **hpi_files = NULL;
    int hpi_count = 0;
    char **ufo_files = NULL;
    int ufo_count = 0;
    char **kmp_files = NULL;
    int kmp_count = 0;

    if (scan_directory(game_dir, ".hpi", &hpi_files, &hpi_count) != 0) {
        fprintf(stderr, "VFS_Init: cannot open game directory: %s\n", game_dir);
        tak_free(local_dir);
        tak_free(game_root);
        local_dir = NULL;
        game_root = NULL;
        return -1;
    }
    if (scan_directory(game_dir, ".ufo", &ufo_files, &ufo_count) != 0) {
        ufo_files = NULL;
        ufo_count = 0;
    }

    char maps_dir[4096];
    int maps_len = snprintf(maps_dir, sizeof(maps_dir), "%s/Maps", game_dir);
    if (maps_len > 0 && (size_t)maps_len < sizeof(maps_dir)) {
        vfs_fixup_case(maps_dir);
        if (scan_directory(maps_dir, ".kmp", &kmp_files, &kmp_count) != 0) {
            kmp_files = NULL;
            kmp_count = 0;
        }
    }

    vfs_filter_mounts(hpi_files, &hpi_count);
    vfs_filter_mounts(ufo_files, &ufo_count);
    vfs_filter_mounts(kmp_files, &kmp_count);

    if (hpi_count > 1) qsort(hpi_files, (size_t)hpi_count, sizeof(char *), path_cmp);
    if (ufo_count > 1) qsort(ufo_files, (size_t)ufo_count, sizeof(char *), path_cmp);
    if (kmp_count > 1) qsort(kmp_files, (size_t)kmp_count, sizeof(char *), path_cmp);

    /* Then the map packs other players sent, after the game's own. */
    char **recv_files = NULL;
    int recv_count = 0;
    if (received_dir && scan_directory(received_dir, ".kmp", &recv_files, &recv_count) != 0) {
        recv_files = NULL;
        recv_count = 0;
    }
    if (recv_count > 1) qsort(recv_files, (size_t)recv_count, sizeof(char *), path_cmp);
    /* Their slots come after the others, so they are merged in below. */
    if (recv_count > 0) {
        char **grown = (char **)tak_realloc(kmp_files, sizeof(char *) * (size_t)(kmp_count + recv_count));
        if (grown) {
            kmp_files = grown;
            for (int i = 0; i < recv_count; i++) kmp_files[kmp_count + i] = recv_files[i];
        } else {
            for (int i = 0; i < recv_count; i++) tak_free(recv_files[i]);
            recv_count = 0;
        }
        tak_free(recv_files);
    }

    total_archive_count = (size_t)(hpi_count + ufo_count + kmp_count + recv_count);
    size_t base_count = total_archive_count;

    if (total_archive_count == 0) {
        tak_free(hpi_files);
        tak_free(ufo_files);
        tak_free(kmp_files);
        if (!local_dir) {
            fprintf(stderr, "VFS_Init: no archives found in %s\n", game_dir);
            return -1;
        }
    } else {
        size_t cap = total_archive_count + (size_t)mod_pending_count;
        archive_paths = (char **)tak_malloc(sizeof(char *) * cap);
        archive_kinds = (uint8_t *)tak_calloc(cap, sizeof(uint8_t));
        archives = (HPIArchive **)tak_calloc(cap, sizeof(HPIArchive *));
        if (!archive_paths || !archive_kinds || !archives) {
            for (int i = 0; i < hpi_count; i++) tak_free(hpi_files[i]);
            for (int i = 0; i < ufo_count; i++) tak_free(ufo_files[i]);
            for (int i = 0; i < kmp_count + recv_count; i++) tak_free(kmp_files[i]);
            tak_free(hpi_files);
            tak_free(ufo_files);
            tak_free(kmp_files);
            total_archive_count = 0;
            goto fail;
        }

        size_t n = 0;
        for (int i = 0; i < hpi_count; i++, n++) {
            archive_paths[n] = hpi_files[i];
            archive_kinds[n] = VFS_ARCHIVE_HPI;
        }
        for (int i = 0; i < ufo_count; i++, n++) {
            archive_paths[n] = ufo_files[i];
            archive_kinds[n] = VFS_ARCHIVE_UFO;
        }
        for (int i = 0; i < kmp_count + recv_count; i++, n++) {
            archive_paths[n] = kmp_files[i];
            archive_kinds[n] = i < kmp_count ? VFS_ARCHIVE_KMP : VFS_ARCHIVE_RECEIVED;
        }
        tak_free(hpi_files);
        tak_free(ufo_files);
        tak_free(kmp_files);

        for (size_t i = 0; i < total_archive_count; i++) {
            archives[i] = HPI_OpenArchive(archive_paths[i]);
            if (!archives[i] && archive_kinds[i] == VFS_ARCHIVE_RECEIVED) {
                /* A received pack is the player's to lose, not the game's. */
                fprintf(stderr, "VFS_Init: received map pack left out: %s\n", archive_paths[i]);
                tak_free(archive_paths[i]);
                memmove(&archive_paths[i], &archive_paths[i + 1],
                        sizeof(char *) * (total_archive_count - i - 1));
                memmove(&archive_kinds[i], &archive_kinds[i + 1], total_archive_count - i - 1);
                total_archive_count--;
                base_count--;
                i--;
                continue;
            }
            if (!archives[i]) {
                fprintf(stderr, "VFS_Init: failed to open archive: %s\n",
                        archive_paths[i]);
                goto fail_archives;
            }
        }
        /* The mods go on last. One that will not open is left out
         * rather than stopping the game. */
        for (int m = 0; m < mod_pending_count; m++) {
            if (is_directory(mod_pending[m])) continue;
            HPIArchive *a = HPI_OpenArchive(mod_pending[m]);
            if (!a) {
                fprintf(stderr, "VFS_Init: mod archive left out: %s\n", mod_pending[m]);
                continue;
            }
            size_t i = total_archive_count;
            archive_paths[i] = tak_strdup(mod_pending[m]);
            archive_kinds[i] = VFS_ARCHIVE_MOD;
            archives[i] = a;
            total_archive_count++;
        }
        if (total_archive_count > base_count || mod_dir_count > 0)
            fprintf(stderr, "VFS_Init: %d mod archive(s) and %d mod folder(s) over the game's own\n",
                    (int)(total_archive_count - base_count), mod_dir_count);
    }

    vfs_initialized = 1;
    vfs_generation++;
    return 0;

fail_archives:
    for (size_t i = 0; i < total_archive_count; i++) {
        if (archives[i]) HPI_CloseArchive(archives[i]);
    }
    tak_free(archives);
    archives = NULL;

fail:
    for (size_t i = 0; archive_paths && i < total_archive_count; i++) {
        tak_free(archive_paths[i]);
    }
    tak_free(archive_paths);
    tak_free(archive_kinds);
    tak_free(archives);
    archive_paths = NULL;
    archive_kinds = NULL;
    archives = NULL;
    total_archive_count = 0;
    tak_free(local_dir);
    tak_free(game_root);
    local_dir = NULL;
    game_root = NULL;
    mod_dirs_free();
    vfs_initialized = 0;
    return -1;
}

void VFS_Shutdown(void) {
    if (!vfs_initialized) return;

    for (size_t i = 0; i < total_archive_count; i++) {
        if (archives && archives[i]) HPI_CloseArchive(archives[i]);
        if (archive_paths) tak_free(archive_paths[i]);
    }

    tak_free(archives);
    tak_free(archive_paths);
    tak_free(archive_kinds);
    tak_free(local_dir);
    tak_free(game_root);

    archives = NULL;
    archive_paths = NULL;
    archive_kinds = NULL;
    local_dir = NULL;
    game_root = NULL;
    total_archive_count = 0;
    mod_dirs_free();
    vfs_initialized = 0;
}

int VFS_IsInitialized(void) {
    return vfs_initialized;
}

unsigned VFS_Generation(void) {
    return vfs_generation;
}

int VFS_GetArchiveCount(void) {
    return (int)total_archive_count;
}

/* The loose dev tree is laid out as <archive name>/<path inside that
 * archive> (data/anims/x.gaf is anims/x.gaf inside data.hpi), and the
 * engine's paths follow that layout. Given such a path, return the
 * remainder after the archive-name component and the index of the archive
 * it names, or NULL when the first component names no loaded archive. */
static const char *strip_archive_prefix(const char *path, size_t *out_archive) {
    if (!path) return NULL;
    const char *slash = path;
    while (*slash && *slash != '/' && *slash != '\\') slash++;
    if (*slash == '\0' || slash == path) return NULL;
    size_t comp_len = (size_t)(slash - path);
    for (size_t i = 0; i < total_archive_count; i++) {
        if (is_pack_kind(archive_kinds[i])) continue;
        const char *base = archive_paths[i];
        for (const char *p = archive_paths[i]; *p; p++)
            if (*p == '/' || *p == '\\') base = p + 1;
        const char *dot = strrchr(base, '.');
        size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);
        if (stem_len == comp_len && tak_strnicmp(base, path, comp_len) == 0) {
            if (out_archive) *out_archive = i;
            return slash + 1;
        }
    }
    return NULL;
}

/* Bare file name, for archives whose contents the loose tree flattened
 * into a subdirectory by hand (maps.hpi keeps Elam.tnt at its root; the
 * dev tree has maps/Maps/Elam.tnt). */
static const char *bare_name(const char *path) {
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    return (base != path) ? base : NULL;
}

int VFS_FileExists(const char *path) {
    if (!path) return -1;
    if (!vfs_initialized) return -1;

    char mod_full[4096];
    if (mod_dir_find(path, mod_full, sizeof mod_full)) return 0;

    if (vfs_pick_archive(path) >= 0) return 0;

    if (local_dir) {
        char full[4096];
        if (build_loose_path(full, sizeof(full), local_dir, path) == 0) {
            vfs_fixup_case(full);
            struct stat st;
            if (stat(full, &st) == 0 && !(st.st_mode & S_IFDIR)) {
                return 0;
            }
        }
    }

    /* Last: the archives' own layout, so an archive-only session (the
     * browser) resolves. The loose tree keeps priority on a dev machine. */
    size_t owner = 0;
    const char *alt = strip_archive_prefix(path, &owner);
    if (alt) {
        if (vfs_pick_archive(alt) >= 0) return 0;
        const char *bare = bare_name(alt);
        if (bare && HPI_FileExists(archives[owner], bare)) return 0;
    }

    return -1;
}

/* A loose file under the folder the game is in, for content a
 * player put there themselves. Deliberately not part of VFS_ReadFile:
 * every path that resolves today has to keep resolving the same way,
 * and this only ever finds what nothing else would. */
static uint64_t g_read_calls;

uint64_t VFS_DebugReadCalls(void) { return g_read_calls; }
uint64_t VFS_DebugWalkedDirs(void) { return g_walked_dirs; }

int VFS_ReadGameFile(const char *relative, void **out_data, uint32_t *out_size) {
    g_read_calls++;
    if (!relative || !out_data || !out_size) return -1;
    if (!vfs_initialized || !game_root) return -1;
    *out_data = NULL;
    *out_size = 0;

    char full[4096];
    if (build_loose_path(full, sizeof(full), game_root, relative) != 0) return -1;
    vfs_fixup_case(full);
    FILE *fp = fopen(full, "rb");
    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long len = ftell(fp);
    if (len < 0 || len > (long)VFS_GAME_FILE_MAX) { fclose(fp); return -1; }
    rewind(fp);

    void *buf = tak_malloc((size_t)len ? (size_t)len : 1);
    if (!buf) { fclose(fp); return -1; }
    size_t got = fread(buf, 1, (size_t)len, fp);
    fclose(fp);
    if (got != (size_t)len) { tak_free(buf); return -1; }
    *out_data = buf;
    *out_size = (uint32_t)len;
    return 0;
}

int VFS_ListGameFiles(const char *folder, const char *extension,
                      char ***out_names, int *out_count) {
    if (!out_names || !out_count) return -1;
    *out_names = NULL;
    *out_count = 0;
    if (!vfs_initialized || !game_root || !folder || !extension) return -1;
    char actual[256], dir[4096];
    if (find_dir_entry_ci(game_root, folder, actual, sizeof(actual)) != 0) return 0;
    if (build_loose_path(dir, sizeof(dir), game_root, actual) != 0) return -1;
    char **paths = NULL;
    int n = 0;
    if (scan_directory(dir, extension, &paths, &n) != 0) return 0;
    /* The full paths become bare names, in place. */
    for (int i = 0; i < n; i++) {
        const char *leaf = paths[i];
        for (const char *c = paths[i]; *c; c++)
            if (*c == '/' || *c == '\\') leaf = c + 1;
        memmove(paths[i], leaf, strlen(leaf) + 1);
    }
    *out_names = paths;
    *out_count = n;
    return 0;
}

int VFS_ReadFile(const char *path, void **out_data, uint32_t *out_size) {
    g_read_calls++;
    if (!path || !out_data || !out_size) return -1;
    if (!vfs_initialized) return -1;

    char mod_full[4096];
    if (mod_dir_find(path, mod_full, sizeof mod_full))
        return read_whole(mod_full, out_data, out_size);

    int hit = vfs_pick_archive(path);
    if (hit >= 0) return HPI_ReadFile(archives[hit], path, out_data, out_size);

    if (local_dir) {
        char full[4096];
        if (build_loose_path(full, sizeof(full), local_dir, path) == 0) {
            vfs_fixup_case(full);
            FILE *fp = fopen(full, "rb");
            if (fp) {
                fseek(fp, 0, SEEK_END);
                long len = ftell(fp);
                if (len < 0) { fclose(fp); return -1; }
                fseek(fp, 0, SEEK_SET);

                *out_size = (uint32_t)len;
                *out_data = tak_malloc(*out_size);
                if (!*out_data) { fclose(fp); return -1; }

                size_t nread = fread(*out_data, 1, *out_size, fp);
                fclose(fp);

                if (nread != *out_size) {
                    tak_free(*out_data);
                    *out_data = NULL;
                    *out_size = 0;
                    return -1;
                }
                return 0;
            }
        }
    }

    /* Last: the archives' own layout (see VFS_FileExists). */
    size_t owner = 0;
    const char *alt = strip_archive_prefix(path, &owner);
    if (alt) {
        int alt_hit = vfs_pick_archive(alt);
        if (alt_hit >= 0)
            return HPI_ReadFile(archives[alt_hit], alt, out_data, out_size);
        const char *bare = bare_name(alt);
        if (bare && HPI_FileExists(archives[owner], bare)) {
            return HPI_ReadFile(archives[owner], bare, out_data, out_size);
        }
    }

    return -1;
}

/* The files under a loose folder matching the pattern, added to the
 * list unless it already holds them. -1 when memory runs out. */
static int list_loose_into(const char *dir, const char *pattern,
                           char ***io_result, size_t *io_count, size_t *io_cap) {
    char *norm_pattern = normalize_path(pattern);
    if (!norm_pattern) return 0;
    char **loose_files = NULL;
    int loose_count = 0;
    int rc = 0;
    if (walk_directory(dir, norm_pattern, &loose_files, &loose_count) == 0) {
        size_t dir_len = strlen(dir);
        for (int i = 0; i < loose_count; i++) {
            const char *rel = loose_files[i];
            if (strncmp(rel, dir, dir_len) == 0) {
                rel += dir_len;
                if (*rel == '/' || *rel == '\\') rel++;
            }
            char *norm_rel = rc == 0 ? normalize_path(rel) : NULL;
            int duplicate = norm_rel == NULL;
            for (size_t k = 0; !duplicate && k < *io_count; k++)
                if (tak_stricmp((*io_result)[k], norm_rel) == 0) duplicate = 1;
            if (!duplicate) {
                if (*io_count == *io_cap) {
                    size_t new_cap = *io_cap * 2;
                    char **tmp = (char **)tak_realloc(*io_result, sizeof(char *) * new_cap);
                    if (!tmp) { tak_free(norm_rel); norm_rel = NULL; rc = -1; }
                    else { *io_result = tmp; *io_cap = new_cap; }
                }
                if (norm_rel) (*io_result)[(*io_count)++] = norm_rel;
            } else {
                tak_free(norm_rel);
            }
            tak_free(loose_files[i]);
        }
        tak_free(loose_files);
    }
    tak_free(norm_pattern);
    return rc;
}

int VFS_ListFiles(const char *pattern, char ***out_paths, int *out_count) {
    if (!pattern || !out_paths || !out_count) return -1;
    if (!vfs_initialized) return -1;

    *out_paths = NULL;
    *out_count = 0;

    size_t capacity = 64;
    size_t count = 0;
    char **result = (char **)tak_malloc(sizeof(char *) * capacity);
    if (!result) return -1;

    /* Mod folders first, the last one first, so their copies lead. */
    for (int m = mod_dir_count; m-- > 0;) {
        if (list_loose_into(mod_dirs[m], pattern, &result, &count, &capacity) != 0)
            goto fail;
    }

    /* Search archives (last-loaded first for priority) */
    int kmap_pattern = is_kmap_path(pattern);
    for (size_t i = total_archive_count; i-- > 0;) {
        if (is_pack_kind(archive_kinds[i]) && !kmap_pattern) continue;
        char **arc_paths = NULL;
        int arc_count = 0;
        if (HPI_ListFiles(archives[i], pattern, &arc_paths, &arc_count) != 0)
            continue;

        for (int j = 0; j < arc_count; j++) {
            int duplicate = 0;
            for (size_t k = 0; k < count; k++) {
                if (tak_stricmp(result[k], arc_paths[j]) == 0) {
                    duplicate = 1;
                    break;
                }
            }

            if (!duplicate) {
                if (count == capacity) {
                    size_t new_cap = capacity * 2;
                    char **tmp = (char **)tak_realloc(result, sizeof(char *) * new_cap);
                    if (!tmp) goto fail;
                    result = tmp;
                    capacity = new_cap;
                }
                result[count] = tak_strdup(arc_paths[j]);
                if (!result[count]) goto fail;
                count++;
            }

            tak_free(arc_paths[j]);
        }
        tak_free(arc_paths);
    }

    if (local_dir && list_loose_into(local_dir, pattern, &result, &count, &capacity) != 0)
        goto fail;

    /* Last resort, when neither the archives nor the loose tree matched:
     * list in the archives' own layout (see strip_archive_prefix) and hand
     * the paths back in the form the caller asked for, so a later read
     * resolves the same way. Only then, so a dev tree stays authoritative.
     * Two passes: the pattern with the archive-name component stripped
     * across all archives, then its bare-name form inside the named
     * archive (for hand-flattened trees such as maps/Maps). */
    size_t owner = 0;
    const char *alt_pattern = (count == 0) ? strip_archive_prefix(pattern, &owner) : NULL;
    for (int pass = 0; alt_pattern && pass < 2 && count == 0; pass++) {
        const char *pat = (pass == 0) ? alt_pattern : bare_name(alt_pattern);
        if (!pat) break;
        /* Prefix to restore: everything of the request before `pat`. */
        size_t prefix_len = (pass == 0) ? (size_t)(alt_pattern - pattern)
                                        : (size_t)(pat - pattern);
        for (size_t i = total_archive_count; i-- > 0;) {
            if (pass == 1 && i != owner) continue;
            if (is_pack_kind(archive_kinds[i])) continue;
            char **arc_paths = NULL;
            int arc_count = 0;
            if (HPI_ListFiles(archives[i], pat, &arc_paths, &arc_count) != 0)
                continue;

            for (int j = 0; j < arc_count; j++) {
                /* Bare-name pass: only root-level records. */
                if (pass == 1 && strchr(arc_paths[j], '/')) { tak_free(arc_paths[j]); continue; }
                size_t n = prefix_len + strlen(arc_paths[j]) + 1;
                char *withp = (char *)tak_malloc(n);
                if (withp) {
                    memcpy(withp, pattern, prefix_len);
                    memcpy(withp + prefix_len, arc_paths[j], n - prefix_len);
                }
                int duplicate = (withp == NULL);
                for (size_t k = 0; !duplicate && k < count; k++) {
                    if (tak_stricmp(result[k], withp) == 0) duplicate = 1;
                }
                if (!duplicate) {
                    if (count == capacity) {
                        size_t new_cap = capacity * 2;
                        char **tmp = (char **)tak_realloc(result, sizeof(char *) * new_cap);
                        if (!tmp) { tak_free(withp); goto fail; }
                        result = tmp;
                        capacity = new_cap;
                    }
                    result[count++] = withp;
                } else {
                    tak_free(withp);
                }
                tak_free(arc_paths[j]);
            }
            tak_free(arc_paths);
        }
    }

    if (count == 0) {
        tak_free(result);
        *out_paths = NULL;
        *out_count = 0;
        return 0;
    }

    *out_paths = result;
    *out_count = (int)count;
    return 0;

fail:
    for (size_t i = 0; i < count; i++) tak_free(result[i]);
    tak_free(result);
    *out_paths = NULL;
    *out_count = 0;
    return -1;
}

void VFS_FreeBuffer(void *data) {
    tak_free(data);
}

/* ── Received map packs and where a file comes from ─────────────────── */

void VFS_SetReceivedMapDir(const char *dir) {
    tak_free(received_dir);
    received_dir = NULL;
    if (!dir || !dir[0]) return;
    received_dir = tak_strdup(dir);
    /* scan_directory adds its own separator. */
    size_t n = received_dir ? strlen(received_dir) : 0;
    while (n > 1 && (received_dir[n - 1] == '/' || received_dir[n - 1] == '\\'))
        received_dir[--n] = '\0';
}

static int received_slot(const char *path) {
    for (size_t i = 0; i < total_archive_count; i++)
        if (archive_kinds[i] == VFS_ARCHIVE_RECEIVED && tak_stricmp(archive_paths[i], path) == 0)
            return (int)i;
    return -1;
}

int VFS_DropMapPack(const char *path) {
    if (!vfs_initialized || !path) return -1;
    int i = received_slot(path);
    if (i < 0) return -1;
    HPI_CloseArchive(archives[i]);
    tak_free(archive_paths[i]);
    size_t after = total_archive_count - (size_t)i - 1;
    memmove(&archives[i], &archives[i + 1], sizeof(archives[0]) * after);
    memmove(&archive_paths[i], &archive_paths[i + 1], sizeof(archive_paths[0]) * after);
    memmove(&archive_kinds[i], &archive_kinds[i + 1], after);
    total_archive_count--;
    return 0;
}

int VFS_AddMapPack(const char *path) {
    if (!vfs_initialized || !path || !path[0]) return -1;
    (void)VFS_DropMapPack(path);
    HPIArchive *a = HPI_OpenArchive(path);
    if (!a) return -1;
    size_t n = total_archive_count + 1;
    char **paths = (char **)tak_realloc(archive_paths, sizeof(char *) * n);
    if (paths) archive_paths = paths;
    uint8_t *kinds = (uint8_t *)tak_realloc(archive_kinds, n);
    if (kinds) archive_kinds = kinds;
    HPIArchive **arcs = (HPIArchive **)tak_realloc(archives, sizeof(HPIArchive *) * n);
    if (arcs) archives = arcs;
    char *copy = tak_strdup(path);
    if (!paths || !kinds || !arcs || !copy) {
        tak_free(copy);
        HPI_CloseArchive(a);
        return -1;
    }
    /* Last of the packs, before the mods. */
    size_t at = 0;
    while (at < total_archive_count && archive_kinds[at] != VFS_ARCHIVE_MOD) at++;
    size_t after = total_archive_count - at;
    memmove(&archives[at + 1], &archives[at], sizeof(archives[0]) * after);
    memmove(&archive_paths[at + 1], &archive_paths[at], sizeof(archive_paths[0]) * after);
    memmove(&archive_kinds[at + 1], &archive_kinds[at], after);
    archives[at] = a;
    archive_paths[at] = copy;
    archive_kinds[at] = VFS_ARCHIVE_RECEIVED;
    total_archive_count = n;
    return 0;
}

static int origin_of_archive(size_t i, char *archive, size_t cap) {
    if (archive && cap) {
        const char *base = archive_paths[i];
        for (const char *p = archive_paths[i]; *p; p++)
            if (*p == '/' || *p == '\\') base = p + 1;
        snprintf(archive, cap, "%s", base);
    }
    switch (archive_kinds[i]) {
    case VFS_ARCHIVE_HPI:      return VFS_ORIGIN_GAME;
    case VFS_ARCHIVE_UFO:      return VFS_ORIGIN_ADDED;
    case VFS_ARCHIVE_KMP:      return VFS_ORIGIN_MAP_PACK;
    case VFS_ARCHIVE_RECEIVED: return VFS_ORIGIN_RECEIVED;
    default:                   return VFS_ORIGIN_MOD;
    }
}

int VFS_FileOrigin(const char *path, char *archive, size_t cap) {
    if (archive && cap) archive[0] = '\0';
    if (!path || !vfs_initialized) return VFS_ORIGIN_NONE;
    /* The order VFS_ReadFile takes them in. */
    char full[4096];
    if (mod_dir_find(path, full, sizeof full)) return VFS_ORIGIN_MOD;
    int hit = vfs_pick_archive(path);
    if (hit >= 0) return origin_of_archive((size_t)hit, archive, cap);
    if (local_dir && build_loose_path(full, sizeof(full), local_dir, path) == 0) {
        vfs_fixup_case(full);
        struct stat st;
        if (stat(full, &st) == 0 && !(st.st_mode & S_IFDIR)) return VFS_ORIGIN_LOOSE;
    }
    size_t owner = 0;
    const char *alt = strip_archive_prefix(path, &owner);
    if (alt) {
        int alt_hit = vfs_pick_archive(alt);
        if (alt_hit >= 0) return origin_of_archive((size_t)alt_hit, archive, cap);
        const char *bare = bare_name(alt);
        if (bare && HPI_FileExists(archives[owner], bare))
            return origin_of_archive(owner, archive, cap);
    }
    return VFS_ORIGIN_NONE;
}
