/* The jukebox (jukebox.h): playlist folders under music/ beside the executable, scanned and decoded
 * whole-track by a worker thread, mixed into the field audio by JukeboxMix on the host thread.
 *
 * Two custom assignment systems persist in music/jukebox.ini (never dojo.ini: its parser caps values
 * at 127 chars and the exe's save rewrites only known keys):
 *   SCREEN    per-screen/per-stage picks (Menu, Select shared + per-mode, 14 stages)
 *   GAMEMODE  per-game-mode picks plus a General (Play Everywhere) pool
 * Each target is UNSET (fall through to the legacy per-context folders, then vanilla XA), CUSTOM
 * (its song list), VANILLA (disc XA, no fallback) or MUTE (silence). Track identifiers are
 * music-relative paths ("tracks/rock/song.mp3", "menu/theme.mp3", "stage/17/x.mp3"), so identical
 * file names in different folders never collide; missing files are skipped at resolve time and the
 * saved entries are retained. The master toggle (settings jukebox_enabled, default off = Vanilla)
 * outranks everything; the global Muted state (persisted here) only pauses custom playback.
 *
 * Contexts are resolved from the game state / play mode / stage id, never from XA track ids (every
 * select screen shares XA track 9, and the menu, Story/Link/POV combat are silent in vanilla).
 * While a custom track is audible (or a target is MUTEd, or an auto-advance decode is pending) the
 * XA CD gain is zeroed (xa.c); the disc stream state machine advances regardless. Everything here
 * is host-only state: no simulation, RAM-mirror or save-state involvement. */

#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
#include "stb_vorbis.h" /* Ogg Vorbis decoding (single-file, this TU only) */
#include "neaacdec.h" /* FAAD2 AAC decoding for .m4a (src/faad2, LGPLv2) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "jukebox.h"
#include "settings.h"
#include "spu.h"    /* SPU_SAMPLE_RATE */
#include "cdrom.h"  /* CdAudioSetGain */
#include "overlay.h" /* OverlayToast, OverlayIsOpen */

/* Game-state and play-mode values, mirroring decomp/include/game_state.h (the host does not include
 * decomp headers). */
enum {
    JB_GS_INIT_COMBAT = 1, JB_GS_UPDATE_COMBAT = 2, JB_GS_INIT_OPENING = 3, JB_GS_UPDATE_OPENING = 4,
    JB_GS_INIT_MAIN_MENU = 7, JB_GS_UPDATE_MAIN_MENU = 8, JB_GS_INIT_CHARACTER_SELECT = 9,
    JB_GS_UPDATE_CHARACTER_SELECT = 10, JB_GS_INIT_BATTLE_REPLAY = 17, JB_GS_UPDATE_BATTLE_REPLAY = 18,
    JB_GS_INIT_VICTORY_SCENE = 19, JB_GS_UPDATE_VICTORY_SCENE = 20,
    JB_GS_INIT_LINK_LOBBY = 21, JB_GS_UPDATE_LINK_LOBBY = 22,
    JB_GS_INIT_CONTINUE_SCREEN = 27, JB_GS_UPDATE_CONTINUE_SCREEN = 28,
    JB_GS_INIT_OPTIONS_MENU = 23, JB_GS_UPDATE_OPTIONS_MENU = 24, JB_GS_INIT_ANALOG_MENU = 45,
    JB_GS_UPDATE_ANALOG_MENU = 46, JB_GS_INIT_MOVIE_THEATER = 49, JB_GS_UPDATE_MOVIE_THEATER = 50
};
enum { JB_PM_STORY = 0, JB_PM_VS = 1, JB_PM_PRACTICE = 2, JB_PM_SLASH = 3, JB_PM_LINK = 4 };

enum { JB_CTX_NONE = 0, JB_CTX_MENU = 1, JB_CTX_SELECT = 2, JB_CTX_STAGE = 3 };

#define JB_MAX_TRACKS 4096
#define JB_PATH_MAX 512
#define JB_NAME_MAX 256

/* A scanned list of music-relative track identifiers ("menu/x.mp3"), sorted. */
typedef struct JbList {
    char **files;
    int count;
} JbList;

typedef struct JbStageList {
    char name[JB_NAME_MAX]; /* subfolder name under music/stage/ */
    JbList list;
} JbStageList;

typedef struct JbAssign {
    int state; /* JB_STATE_* */
    int order; /* JB_ORDER_* */
    int repeat; /* JB_REPEAT_* */
    int restart; /* JB_RESTART_*: 1 = restart the track on context change, 0 = resume it */
    char **tracks;
    int count;
} JbAssign;

typedef struct JbSlot {
    int16_t *pcm;
    uint64_t frames; /* per channel */
    int channels;
    int rate;
    int ready;
} JbSlot;

static const int sStageIds[14] = {17, 24, 25, 14, 16, 19, 12, 15, 18, 10, 20, 11, 13, 21};
static const char *const sStageDisplay[14] = {
    "Yagura Point", "Yahiro Road", "Underground Grotto", "Bamboo Thicket", "Cherry Blossom Grove",
    "Dozaemon Moat", "Executioner's Cove", "Meikyokan", "Deserted Castle", "Castle Grounds", "Dojo",
    "Helipad", "Graveyard", "Warriors Dwelling"};

static SDL_Mutex *sMutex;
static SDL_Condition *sCond;
static SDL_Thread *sThread;
static int sShutdown;
static int sWantScan, sWantDecode;
static char sMusicDir[JB_PATH_MAX];

/* Scanned playlists (rebuilt by the worker on scan; swapped under sMutex). */
static JbList sMenuList, sSelectShared, sSelectMode[5], sLibrary;
static JbStageList *sStageLists;
static int sStageListCount;
static char (*sPlaylists)[JB_NAME_MAX]; /* music/tracks/ subfolder names, sorted */
static int sPlaylistCount;
static int sScanGeneration, sSeenScanGeneration;

/* Assignments and master-custom-mode state (persisted in music/jukebox.ini). */
static JbAssign sAssign[JB_TARGET_COUNT];
static int sCustomMode; /* JB_SYSTEM_* */
static int sAssignGeneration, sSeenAssignGeneration;

/* Playback state (host only). */
static int sEnabled, sVolume = 80, sShuffle, sPaused; /* sPaused is the persisted global Muted */
static int sPlayThroughNone; /* keep custom playback going through round-end NONE contexts */
static int sCtxKind = -1, sCtxKey, sCtxSub, sCtxPm;    /* sub: select play mode / stage id */
static char sCtxName[48] = "—";
static char sTrackPath[JB_PATH_MAX]; /* full path of the requested track */
static int sCurIndex = -1;           /* index into the resolved effective list */
static JbSlot sSlots[2];
static int sActiveSlot = -1, sPendingSlot = -1, sPendingReady;
static char sPendingPath[JB_PATH_MAX];
static uint64_t sPosFixed; /* 16.16 fixed-point source frame position */
static uint32_t sRng = 1;

/* The resolved effective playback list for the current context. */
static int sResState = JB_STATE_UNSET, sResOrder, sResRepeat = JB_REPEAT_ONE, sResRestart = 1;
static const char **sEffIds;
static int sEffCount;
static char **sEffScratch;
static int sEffScratchCap;
static int sExhausted, sWantAdvance, sAdvancePending, sDecodeFailed, sAdvanceSteps;
static char sLastToastId[JB_PATH_MAX];
static Uint64 sLastToastTick;

static uint32_t JbRand(void)
{
    sRng ^= sRng << 13;
    sRng ^= sRng >> 17;
    sRng ^= sRng << 5;
    return sRng;
}

static const char *JbBasename(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *back = strrchr(path, '\\');
    if (back && (!slash || back > slash)) {
        slash = back;
    }
    return slash ? slash + 1 : path;
}

static int JbStageIndex(int stageId)
{
    int i;
    for (i = 0; i < 14; i++) {
        if (sStageIds[i] == stageId) {
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ scanning */

/* One playlist from a music-relative directory: identifiers are "<relDir>/<base>". */
static JbList JbScanDir(const char *relDir)
{
    JbList list;
    char dir[JB_PATH_MAX];
    char **entries;
    int count = 0, i;
    memset(&list, 0, sizeof(list));
    snprintf(dir, sizeof(dir), "%s%s", sMusicDir, relDir);
    {
        static const char *const patterns[4] = {"*.mp3", "*.m4a", "*.ogg", "*.wav"};
        int ext;
        list.files = (char **)SDL_malloc(sizeof(char *) * JB_MAX_TRACKS);
        for (ext = 0; ext < 4; ext++) {
            entries = SDL_GlobDirectory(dir, patterns[ext], SDL_GLOB_CASEINSENSITIVE, &count);
            if (!entries) {
                continue;
            }
            for (i = 0; i < count && list.count < JB_MAX_TRACKS; i++) {
                const char *base = JbBasename(entries[i]);
                size_t need;
                if (!base[0]) {
                    continue;
                }
                need = strlen(relDir) + strlen(base) + 1;
                if (need > JB_NAME_MAX) {
                    continue;
                }
                list.files[list.count] = (char *)SDL_malloc(need);
                snprintf(list.files[list.count], need, "%s%s", relDir, base);
                list.count++;
            }
            SDL_free(entries);
            entries = NULL;
        }
        if (!list.files) {
            return list;
        }
    }
    for (i = 1; i < list.count; i++) { /* insertion sort: lists are small */
        char *key = list.files[i];
        int j = i - 1;
        while (j >= 0 && strcmp(list.files[j], key) > 0) {
            list.files[j + 1] = list.files[j];
            j--;
        }
        list.files[j + 1] = key;
    }
    return list;
}

static void JbFreeList(JbList *list)
{
    int i;
    for (i = 0; i < list->count; i++) {
        SDL_free(list->files[i]);
    }
    SDL_free(list->files);
    memset(list, 0, sizeof(*list));
}

static int JbCmpStr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Runs on the worker thread: rebuild every playlist, then swap them in under the lock. */
static void JbScanAll(void)
{
    static const char *const modeDirs[5] = {"story", "vs", "practice", "slash", "link"};
    JbList menu, shared, modes[5], library;
    JbStageList *stages = NULL;
    char (*playlists)[JB_NAME_MAX] = NULL;
    int stageCount = 0, stageCap = 0, playlistCount = 0, i;
    char buf[JB_PATH_MAX];
    char **entries;
    int count = 0;

    memset(&library, 0, sizeof(library));
    menu = JbScanDir("menu/");
    shared = JbScanDir("select/");
    for (i = 0; i < 5; i++) {
        snprintf(buf, sizeof(buf), "select/%s/", modeDirs[i]);
        modes[i] = JbScanDir(buf);
    }

    /* Legacy stage subfolders (numeric or named), as before. */
    snprintf(buf, sizeof(buf), "%sstage/", sMusicDir);
    entries = SDL_GlobDirectory(buf, "*", 0, &count);
    if (entries) {
        for (i = 0; i < count; i++) {
            char subRel[JB_PATH_MAX], subFull[JB_PATH_MAX];
            SDL_PathInfo info;
            const char *entry = entries[i];
            const char *name = JbBasename(entry);
            if (strncmp(entry, buf, strlen(buf)) == 0) {
                snprintf(subFull, sizeof(subFull), "%s", entry);
                snprintf(subRel, sizeof(subRel), "stage/%s/", name);
            } else {
                snprintf(subFull, sizeof(subFull), "%s%s", buf, entry);
                snprintf(subRel, sizeof(subRel), "stage/%s/", name);
            }
            if (!SDL_GetPathInfo(subFull, &info) || info.type != SDL_PATHTYPE_DIRECTORY) {
                continue;
            }
            if (stageCount == stageCap) {
                stageCap = stageCap ? stageCap * 2 : 8;
                stages = (JbStageList *)SDL_realloc(stages, sizeof(JbStageList) * stageCap);
            }
            snprintf(stages[stageCount].name, sizeof(stages[stageCount].name), "%s", name);
            stages[stageCount].list = JbScanDir(subRel);
            stageCount++;
        }
        SDL_free(entries);
        entries = NULL;
    }

    /* Central library: mp3s under music/tracks/<playlist>/, identifiers "tracks/<playlist>/<file>". */
    snprintf(buf, sizeof(buf), "%stracks/", sMusicDir);
    entries = SDL_GlobDirectory(buf, "*", 0, &count);
    if (entries) {
        /* collect playlist folder names first, sorted */
        char (*names)[JB_NAME_MAX] = NULL;
        int nameCount = 0, nameCap = 0;
        for (i = 0; i < count; i++) {
            char subFull[JB_PATH_MAX];
            SDL_PathInfo info;
            const char *entry = entries[i];
            if (strncmp(entry, buf, strlen(buf)) == 0) {
                snprintf(subFull, sizeof(subFull), "%s", entry);
            } else {
                snprintf(subFull, sizeof(subFull), "%s%s", buf, entry);
            }
            if (!SDL_GetPathInfo(subFull, &info) || info.type != SDL_PATHTYPE_DIRECTORY) {
                continue;
            }
            if (nameCount == nameCap) {
                nameCap = nameCap ? nameCap * 2 : 8;
                names = (char (*)[JB_NAME_MAX])SDL_realloc(names, sizeof(*names) * nameCap);
            }
            snprintf(names[nameCount], sizeof(names[nameCount]), "%s", JbBasename(entry));
            nameCount++;
        }
        SDL_free(entries);
        entries = NULL;
        /* sort playlist names (insertion sort, small) */
        for (i = 1; i < nameCount; i++) {
            char key[JB_NAME_MAX];
            int j = i - 1;
            snprintf(key, sizeof(key), "%s", names[i]);
            while (j >= 0 && strcmp(names[j], key) > 0) {
                snprintf(names[j + 1], sizeof(names[j + 1]), "%s", names[j]);
                j--;
            }
            snprintf(names[j + 1], sizeof(names[j + 1]), "%s", key);
        }
        playlists = names;
        {
            int kept = 0;
            for (i = 0; i < nameCount; i++) {
                char rel[JB_PATH_MAX];
                JbList pl;
                int k;
                snprintf(rel, sizeof(rel), "tracks/%s/", names[i]);
                pl = JbScanDir(rel);
                if (pl.count == 0) {
                    SDL_free(pl.files); /* empty/non-audio folder: not a playlist */
                    continue;
                }
                if (kept != i) {
                    snprintf(playlists[kept], sizeof(playlists[kept]), "%s", names[i]);
                }
                for (k = 0; k < pl.count && library.count < JB_MAX_TRACKS; k++) {
                    if (!library.files) {
                        library.files = (char **)SDL_malloc(sizeof(char *) * JB_MAX_TRACKS);
                    }
                    library.files[library.count++] = pl.files[k];
                }
                /* the playlist's own array is dropped; its strings moved into the library */
                SDL_free(pl.files);
                kept++;
            }
            playlistCount = kept;
        }
        /* playlists visited in sorted order with sorted files: the library is sorted by id */
    }

    SDL_LockMutex(sMutex);
    JbFreeList(&sMenuList);
    JbFreeList(&sSelectShared);
    for (i = 0; i < 5; i++) {
        JbFreeList(&sSelectMode[i]);
    }
    JbFreeList(&sLibrary);
    for (i = 0; i < sStageListCount; i++) {
        JbFreeList(&sStageLists[i].list);
    }
    SDL_free(sStageLists);
    SDL_free(sPlaylists);
    sMenuList = menu;
    sSelectShared = shared;
    for (i = 0; i < 5; i++) {
        sSelectMode[i] = modes[i];
    }
    sLibrary = library;
    sStageLists = stages;
    sStageListCount = stageCount;
    sPlaylists = playlists;
    sPlaylistCount = playlistCount;
    sScanGeneration++;
    SDL_UnlockMutex(sMutex);
    fprintf(stderr, "jukebox: scanned %s (menu %d, select %d, stage folders %d, library %d in %d playlists)\n",
            sMusicDir, menu.count, shared.count, stageCount, library.count, playlistCount);
}

/* ----------------------------------------------------------------- ini file */

static void JbTargetSection(int target, char *buf, size_t size)
{
    static const char *const selectModes[5] = {"story", "vs", "practice", "slash", "link"};
    int stageIdx;
    if (target == 0) {
        snprintf(buf, size, "menu");
    } else if (target == 1) {
        snprintf(buf, size, "select");
    } else if (target >= 2 && target <= 6) {
        snprintf(buf, size, "select_%s", selectModes[target - 2]);
    } else if (target >= 7 && target <= 20) {
        snprintf(buf, size, "stage_%d", sStageIds[target - 7]);
    } else if (target == JB_TARGET_FIRST_GAMEMODE) {
        snprintf(buf, size, "general");
    } else if (target > JB_TARGET_FIRST_GAMEMODE && target < JB_TARGET_COUNT) {
        snprintf(buf, size, "mode_%s", selectModes[target - JB_TARGET_FIRST_GAMEMODE - 1]);
    } else {
        snprintf(buf, size, "unknown");
    }
    (void)stageIdx;
}

static int JbTargetForSection(const char *section)
{
    char buf[64];
    int t;
    for (t = 0; t < JB_TARGET_COUNT; t++) {
        JbTargetSection(t, buf, sizeof(buf));
        if (strcmp(buf, section) == 0) {
            return t;
        }
    }
    return -1;
}

static void JbAssignAdd(JbAssign *a, const char *trackId)
{
    if (a->count >= JB_MAX_TRACKS) {
        return;
    }
    a->tracks = (char **)SDL_realloc(a->tracks, sizeof(char *) * (a->count + 1));
    a->tracks[a->count] = SDL_strdup(trackId);
    a->count++;
}

static void JbAssignClear(JbAssign *a)
{
    int i;
    for (i = 0; i < a->count; i++) {
        SDL_free(a->tracks[i]);
    }
    SDL_free(a->tracks);
    a->tracks = NULL;
    a->count = 0;
}

static void JbLoadAssignments(void)
{
    char path[JB_PATH_MAX], line[512], section[64] = "";
    FILE *f;
    int target = -1;
    snprintf(path, sizeof(path), "%sjukebox.ini", sMusicDir);
    f = fopen(path, "r");
    if (!f) {
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *eq, *key, *value;
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ')) {
            line[--n] = 0;
        }
        key = line;
        while (*key == ' ' || *key == '\t') {
            key++;
        }
        if (!*key || *key == ';' || *key == '#') {
            continue;
        }
        if (key[0] == '[') {
            char *close = strchr(key, ']');
            if (close) {
                *close = 0;
                snprintf(section, sizeof(section), "%s", key + 1);
                target = strcmp(section, "master") == 0 ? -2 : JbTargetForSection(section);
            }
            continue;
        }
        eq = strchr(key, '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        value = eq + 1;
        while (*value == ' ' || *value == '\t') {
            value++;
        }
        /* trim trailing space of the key ("track = x") */
        {
            char *end = key + strlen(key);
            while (end > key && (end[-1] == ' ' || end[-1] == '\t')) {
                *--end = 0;
            }
        }
        if (target == -2) {
            if (strcmp(key, "custom_mode") == 0) {
                sCustomMode = strcmp(value, "gamemode") == 0 ? JB_SYSTEM_GAMEMODE : JB_SYSTEM_SCREEN;
            } else if (strcmp(key, "muted") == 0) {
                sPaused = atoi(value) != 0;
            } else if (strcmp(key, "play_through_none") == 0) {
                sPlayThroughNone = atoi(value) != 0;
            }
        } else if (target >= 0) {
            JbAssign *a = &sAssign[target];
            if (strcmp(key, "state") == 0) {
                a->state = strcmp(value, "vanilla") == 0 ? JB_STATE_VANILLA
                           : strcmp(value, "mute") == 0 ? JB_STATE_MUTE
                           : strcmp(value, "custom") == 0 ? JB_STATE_CUSTOM
                                                            : JB_STATE_UNSET;
            } else if (strcmp(key, "order") == 0) {
                a->order = strcmp(value, "shuffle") == 0 ? JB_ORDER_SHUFFLE : JB_ORDER_SEQUENTIAL;
            } else if (strcmp(key, "restart") == 0) {
                a->restart = atoi(value) != 0;
            } else if (strcmp(key, "repeat") == 0) {
                a->repeat = strcmp(value, "all") == 0 ? JB_REPEAT_ALL
                            : strcmp(value, "through") == 0 ? JB_REPEAT_THROUGH
                                                             : JB_REPEAT_ONE;
            } else if (strcmp(key, "track") == 0 && value[0]) {
                JbAssignAdd(a, value);
                if (a->state == JB_STATE_UNSET) {
                    a->state = JB_STATE_CUSTOM;
                }
            }
        }
    }
    fclose(f);
}

static void JbSaveAssignments(void)
{
    static const char *const stateNames[4] = {"unset", "custom", "vanilla", "mute"};
    static const char *const repeatNames[3] = {"one", "all", "through"};
    char path[JB_PATH_MAX], section[64];
    FILE *f;
    int t, i;
    snprintf(path, sizeof(path), "%sjukebox.ini", sMusicDir);
    f = fopen(path, "w");
    if (!f) {
        return;
    }
    fprintf(f, "; Jukebox assignments (written by the F1 jukebox page). Track ids are music-relative.\n");
    fprintf(f, "[master]\ncustom_mode = %s\nmuted = %d\nplay_through_none = %d\n",
            sCustomMode == JB_SYSTEM_GAMEMODE ? "gamemode" : "screen", sPaused ? 1 : 0,
            sPlayThroughNone ? 1 : 0);
    for (t = 0; t < JB_TARGET_COUNT; t++) {
        JbAssign *a = &sAssign[t];
        if (a->state == JB_STATE_UNSET && a->count == 0) {
            continue;
        }
        JbTargetSection(t, section, sizeof(section));
        fprintf(f, "\n[%s]\nstate = %s\norder = %s\nrepeat = %s\nrestart = %d\n", section,
                stateNames[a->state], a->order == JB_ORDER_SHUFFLE ? "shuffle" : "sequential",
                repeatNames[a->repeat], a->restart ? 1 : 0);
        for (i = 0; i < a->count; i++) {
            fprintf(f, "track = %s\n", a->tracks[i]);
        }
    }
    fclose(f);
}

/* ------------------------------------------------------------------ decode */

/* Reads a whole file into memory (worker thread only). SDL_LoadFile, not fopen: on Windows the
 * CRT's fopen goes through the ANSI codepage and cannot open track paths with non-ANSI characters
 * (e.g. Japanese file names), while SDL opens them as UTF-8/wide paths. The buffer is SDL_malloc'd,
 * matching every SDL_free below. */
static unsigned char *JbReadFile(const char *path, size_t *sizeOut)
{
    size_t size = 0;
    unsigned char *data = (unsigned char *)SDL_LoadFile(path, &size);
    if (!data) {
        return NULL;
    }
    *sizeOut = size;
    return data;
}

/* --------------------------------------------------------------- decoding */

/* The decoders below all fill the same contract (fresh interleaved s16 PCM, frames per channel,
 * channels, rate) for the worker's slots; NULL means unsupported/corrupt and the caller falls back
 * (previous track keeps playing, or vanilla XA when nothing is installed). */

static int16_t *JbDecodeMp3(const unsigned char *data, size_t size, uint64_t *framesOut,
                            int *channelsOut, int *rateOut)
{
    drmp3 mp3;
    uint64_t total, got = 0;
    int16_t *pcm;

    if (!drmp3_init_memory(&mp3, data, size, NULL)) {
        return NULL;
    }
    total = drmp3_get_pcm_frame_count(&mp3);
    if (total == 0 || total > (uint64_t)1 << 27) {
        drmp3_uninit(&mp3);
        return NULL;
    }
    pcm = (int16_t *)SDL_malloc((size_t)(total * mp3.channels) * sizeof(int16_t));
    if (pcm) {
        while (got < total) {
            uint64_t n = drmp3_read_pcm_frames_s16(&mp3, total - got, pcm + got * mp3.channels);
            if (!n) {
                break;
            }
            got += n;
        }
    }
    *channelsOut = (int)mp3.channels;
    *rateOut = (int)mp3.sampleRate;
    drmp3_uninit(&mp3);
    if (!pcm || got == 0) {
        SDL_free(pcm);
        return NULL;
    }
    *framesOut = got;
    return pcm;
}

static uint16_t JbRd16le(const unsigned char *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t JbRd32le(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* RIFF/WAVE: PCM (8/16/24/32-bit) and IEEE float (32/64-bit), any channel count (the mixer takes
 * the first two). A-law/mu-law and extensible GUIDs beyond the SubFormat tag word are rejected. */
static int16_t *JbDecodeWav(const unsigned char *data, size_t size, uint64_t *framesOut,
                            int *channelsOut, int *rateOut)
{
    size_t pos = 12, pcmSize = 0;
    const unsigned char *pcmData = NULL;
    unsigned fmtTag = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    int haveFmt = 0;
    uint64_t frames, i;
    size_t blockAlign, totalSamples;
    int16_t *pcm;

    if (size < 12 || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0) {
        return NULL;
    }
    while (pos + 8 <= size) {
        const unsigned char *id = data + pos;
        uint32_t chunkSize = JbRd32le(data + pos + 4);
        size_t body = pos + 8;
        size_t avail = body < size ? size - body : 0;
        size_t take = chunkSize < avail ? chunkSize : avail;
        if (memcmp(id, "fmt ", 4) == 0) {
            if (take >= 16) {
                fmtTag = JbRd16le(data + body);
                channels = JbRd16le(data + body + 2);
                rate = JbRd32le(data + body + 4);
                bits = JbRd16le(data + body + 14);
                if (fmtTag == 0xfffe && take >= 40) {
                    fmtTag = JbRd16le(data + body + 24); /* SubFormat low word */
                }
                haveFmt = 1;
            }
        } else if (memcmp(id, "data", 4) == 0) {
            pcmData = data + body;
            pcmSize = take;
            if (haveFmt) {
                break;
            }
        }
        if ((uint64_t)chunkSize > (uint64_t)size) {
            break; /* corrupt: chunk sizes are bounded by the file */
        }
        pos = body + chunkSize + (chunkSize & 1);
    }
    if (!haveFmt || !pcmData || !channels || channels > 8 || !rate) {
        return NULL;
    }
    if (!((fmtTag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) ||
          (fmtTag == 3 && (bits == 32 || bits == 64)))) {
        return NULL;
    }
    blockAlign = (size_t)channels * (bits / 8);
    frames = pcmSize / blockAlign;
    if (frames == 0 || frames > ((uint64_t)1 << 27)) {
        return NULL;
    }
    totalSamples = (size_t)(frames * channels);
    pcm = (int16_t *)SDL_malloc(totalSamples * sizeof(int16_t));
    if (!pcm) {
        return NULL;
    }
    for (i = 0; i < totalSamples; i++) {
        const unsigned char *p = pcmData + (size_t)i * (bits / 8);
        int32_t v;
        if (fmtTag == 3) {
            double f = bits == 32 ? (double)*(const float *)p : *(const double *)p;
            if (f > 1.0) {
                f = 1.0;
            } else if (f < -1.0) {
                f = -1.0;
            }
            v = (int32_t)(f * 32767.0);
        } else if (bits == 8) {
            v = ((int32_t)p[0] - 128) << 8;
        } else if (bits == 16) {
            v = (int16_t)JbRd16le(p);
        } else if (bits == 24) {
            v = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16));
            if (v & 0x800000) {
                v -= 0x1000000;
            }
            v >>= 8;
        } else {
            v = (int32_t)JbRd32le(p) >> 16;
        }
        pcm[i] = (int16_t)v;
    }
    *framesOut = frames;
    *channelsOut = (int)channels;
    *rateOut = (int)rate;
    return pcm;
}

/* Ogg Vorbis via stb_vorbis (Opus streams fail to open and fall back). Unknown length up front:
 * decode into a growing buffer under the same frame cap as MP3. */
static int16_t *JbDecodeOgg(const unsigned char *data, size_t size, uint64_t *framesOut,
                            int *channelsOut, int *rateOut)
{
    int error = 0;
    stb_vorbis *v = stb_vorbis_open_memory(data, (int)size, &error, NULL);
    stb_vorbis_info info;
    int16_t *pcm = NULL;
    uint64_t frames = 0, capFrames = 0;

    if (!v) {
        return NULL;
    }
    info = stb_vorbis_get_info(v);
    if (info.channels <= 0 || info.sample_rate <= 0) {
        stb_vorbis_close(v);
        return NULL;
    }
    for (;;) {
        int n;
        if (frames + 8192 > capFrames) {
            uint64_t newCap = capFrames ? capFrames * 2 : 65536;
            int16_t *nb;
            if (newCap > ((uint64_t)1 << 27)) {
                SDL_free(pcm);
                stb_vorbis_close(v);
                return NULL;
            }
            nb = (int16_t *)SDL_realloc(pcm, (size_t)(newCap * info.channels) * sizeof(int16_t));
            if (!nb) {
                SDL_free(pcm);
                stb_vorbis_close(v);
                return NULL;
            }
            pcm = nb;
            capFrames = newCap;
        }
        n = stb_vorbis_get_samples_short_interleaved(v, info.channels,
                                                     pcm + (size_t)(frames * info.channels),
                                                     8192 * info.channels);
        if (n <= 0) {
            break;
        }
        frames += (uint64_t)n;
    }
    stb_vorbis_close(v);
    if (!pcm || frames == 0) {
        SDL_free(pcm);
        return NULL;
    }
    *framesOut = frames;
    *channelsOut = info.channels;
    *rateOut = (int)info.sample_rate;
    return pcm;
}

static uint16_t JbRd16be(const unsigned char *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t JbRd32be(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t JbRd64be(const unsigned char *p)
{
    return ((uint64_t)JbRd32be(p) << 32) | (uint64_t)JbRd32be(p + 4);
}

/* Finds a box of the given type in [start, end); on hit returns its content range (after the
 * 8/16-byte size+type header). Any malformed size fails the whole search. */
static int JbMp4Find(const unsigned char *data, size_t size, size_t start, size_t end,
                     const char type[4], size_t *contentOff, size_t *contentEnd)
{
    size_t pos = start;
    if (end > size) {
        end = size;
    }
    while (pos + 8 <= end) {
        uint32_t sz32 = JbRd32be(data + pos);
        uint64_t boxSize;
        size_t hdr = 8;
        if (sz32 == 1) {
            if (pos + 16 > end) {
                return 0;
            }
            boxSize = JbRd64be(data + pos + 8);
            hdr = 16;
        } else if (sz32 == 0) {
            boxSize = end - pos;
        } else {
            boxSize = sz32;
        }
        if (boxSize < hdr || pos + boxSize > end) {
            return 0;
        }
        if (memcmp(data + pos + 4, type, 4) == 0) {
            *contentOff = pos + hdr;
            *contentEnd = pos + (size_t)boxSize;
            return 1;
        }
        pos += (size_t)boxSize;
    }
    return 0;
}

/* Reads an expandable descriptor length (7-bit groups, high bit continues). */
static int JbMp4DescLen(const unsigned char *data, size_t size, size_t *pos, size_t end, uint32_t *len)
{
    uint32_t value = 0;
    int i;
    for (i = 0; i < 4; i++) {
        unsigned char b;
        if (*pos >= end || *pos >= size) {
            return 0;
        }
        b = data[(*pos)++];
        value = (value << 7) | (b & 0x7f);
        if (!(b & 0x80)) {
            *len = value;
            return 1;
        }
    }
    return 0;
}

/* .m4a: a bounds-checked MP4 demuxer (first soun trak's sample table) feeding FAAD2. ALAC,
 * fragmented MP4 (any top-level moof) and missing/invalid esds are rejected to the XA fallback. */
static int16_t *JbDecodeM4a(const unsigned char *data, size_t size, uint64_t *framesOut,
                            int *channelsOut, int *rateOut)
{
    size_t moovO, moovE, trakO, trakE, mdiaO, mdiaE, minfO, minfE, stblO, stblE;
    size_t stsdO, stsdE, stszO, stszE, stscO, stscE, offO, offE, esdsO, esdsE;
    size_t pos, entryOff, entryEnd, p;
    uint32_t sampleCount, fixedSize = 0, chunkCount, stscCount;
    uint64_t *chunkOffsets = NULL, *sampleOffsets = NULL;
    uint32_t *sampleSizes = NULL, *stsc = NULL;
    unsigned char asc[64];
    uint32_t ascLen = 0;
    int mp4aChannels = 0, mp4aRate = 0, is64 = 0, found = 0;
    NeAACDecHandle dec = NULL;
    int16_t *pcm = NULL;
    uint64_t frames = 0, capFrames = 0;
    uint32_t sampleIdx;

    /* Fragmented MP4 (any top-level moof) is rejected up front. */
    for (pos = 0; pos + 8 <= size;) {
        uint32_t sz32 = JbRd32be(data + pos);
        uint64_t boxSize;
        size_t hdr = 8;
        if (memcmp(data + pos + 4, "moof", 4) == 0) {
            return NULL;
        }
        if (sz32 == 1) {
            if (pos + 16 > size) {
                return NULL;
            }
            boxSize = JbRd64be(data + pos + 8);
            hdr = 16;
        } else if (sz32 == 0) {
            boxSize = size - pos;
        } else {
            boxSize = sz32;
        }
        (void)hdr;
        if (boxSize < 8 || pos + boxSize > size) {
            return NULL;
        }
        pos += (size_t)boxSize;
    }

    if (!JbMp4Find(data, size, 0, size, "moov", &moovO, &moovE)) {
        return NULL;
    }
    /* First trak whose mdia/hdlr is 'soun'. */
    for (pos = moovO; JbMp4Find(data, size, pos, moovE, "trak", &trakO, &trakE);) {
        size_t hdlrO, hdlrE;
        size_t next = trakE;
        if (JbMp4Find(data, size, trakO, trakE, "mdia", &mdiaO, &mdiaE) &&
            JbMp4Find(data, size, mdiaO, mdiaE, "hdlr", &hdlrO, &hdlrE) &&
            hdlrE - hdlrO >= 12 && memcmp(data + hdlrO + 8, "soun", 4) == 0) {
            found = 1;
            break;
        }
        pos = next;
        if (pos >= moovE) {
            break;
        }
    }
    if (!found || !JbMp4Find(data, size, mdiaO, mdiaE, "minf", &minfO, &minfE) ||
        !JbMp4Find(data, size, minfO, minfE, "stbl", &stblO, &stblE)) {
        return NULL;
    }

    /* stsd: first entry must be mp4a; capture channels/rate and the esds AudioSpecificConfig. */
    if (!JbMp4Find(data, size, stblO, stblE, "stsd", &stsdO, &stsdE) || stsdE - stsdO < 16) {
        return NULL;
    }
    entryOff = stsdO + 8;
    if (entryOff + 8 > stsdE) {
        return NULL;
    }
    {
        uint32_t entrySize = JbRd32be(data + entryOff);
        if (entrySize < 36 || entryOff + entrySize > stsdE ||
            memcmp(data + entryOff + 4, "mp4a", 4) != 0) {
            return NULL; /* ALAC and everything else: fallback */
        }
        entryEnd = entryOff + entrySize;
        mp4aChannels = JbRd16be(data + entryOff + 24);
        mp4aRate = (int)(JbRd32be(data + entryOff + 32) >> 16);
    }
    if (!JbMp4Find(data, size, entryOff + 36, entryEnd, "esds", &esdsO, &esdsE)) {
        return NULL;
    }
    /* esds: fullbox header, then 0x03 (ES) -> 0x04 (decoder config, 13-byte head) -> 0x05 (ASC). */
    p = esdsO + 4;
    if (p >= esdsE || data[p++] != 0x03) {
        return NULL;
    }
    {
        uint32_t len;
        unsigned char flags;
        if (!JbMp4DescLen(data, size, &p, esdsE, &len) || p + 3 > esdsE) {
            return NULL;
        }
        p += 2; /* ES_ID */
        flags = data[p++];
        if (flags & 0x80) {
            p += 2; /* dependsOn_ES_ID */
        }
        if (flags & 0x40) {
            if (p >= esdsE) {
                return NULL;
            }
            p += 1 + data[p];
        }
        if (flags & 0x20) {
            p += 2; /* OCR_ES_ID */
        }
        if (p >= esdsE || data[p++] != 0x04 || !JbMp4DescLen(data, size, &p, esdsE, &len)) {
            return NULL;
        }
        p += 13;
        if (p >= esdsE || data[p++] != 0x05 || !JbMp4DescLen(data, size, &p, esdsE, &len)) {
            return NULL;
        }
        if (len == 0 || len > sizeof(asc) || p + len > esdsE) {
            return NULL;
        }
        memcpy(asc, data + p, len);
        ascLen = len;
    }

    /* Sample tables. */
    if (!JbMp4Find(data, size, stblO, stblE, "stsz", &stszO, &stszE) || stszE - stszO < 12) {
        return NULL;
    }
    fixedSize = JbRd32be(data + stszO + 4);
    sampleCount = JbRd32be(data + stszO + 8);
    if (sampleCount == 0 || sampleCount > (1u << 22)) {
        return NULL;
    }
    if (fixedSize == 0 && (uint64_t)stszE - (stszO + 12) < (uint64_t)sampleCount * 4) {
        return NULL;
    }
    if (!JbMp4Find(data, size, stblO, stblE, "stsc", &stscO, &stscE) || stscE - stscO < 8) {
        return NULL;
    }
    stscCount = JbRd32be(data + stscO + 4);
    if (stscCount == 0 || stscCount > (1u << 20) ||
        (uint64_t)stscE - (stscO + 8) < (uint64_t)stscCount * 12) {
        return NULL;
    }
    stsc = (uint32_t *)SDL_malloc((size_t)stscCount * 3 * sizeof(uint32_t));
    for (pos = 0; pos < stscCount; pos++) {
        stsc[pos * 3 + 0] = JbRd32be(data + stscO + 8 + pos * 12);
        stsc[pos * 3 + 1] = JbRd32be(data + stscO + 8 + pos * 12 + 4);
        stsc[pos * 3 + 2] = JbRd32be(data + stscO + 8 + pos * 12 + 8);
    }
    if (JbMp4Find(data, size, stblO, stblE, "co64", &offO, &offE)) {
        is64 = 1;
    } else if (!JbMp4Find(data, size, stblO, stblE, "stco", &offO, &offE)) {
        SDL_free(stsc);
        return NULL;
    }
    if (offE - offO < 8) {
        SDL_free(stsc);
        return NULL;
    }
    chunkCount = JbRd32be(data + offO + 4);
    if (chunkCount == 0 || chunkCount > (1u << 22) ||
        (uint64_t)offE - (offO + 8) < (uint64_t)chunkCount * (is64 ? 8 : 4)) {
        SDL_free(stsc);
        return NULL;
    }
    chunkOffsets = (uint64_t *)SDL_malloc((size_t)chunkCount * sizeof(uint64_t));
    sampleOffsets = (uint64_t *)SDL_malloc((size_t)sampleCount * sizeof(uint64_t));
    sampleSizes = (uint32_t *)SDL_malloc((size_t)sampleCount * sizeof(uint32_t));
    if (!chunkOffsets || !sampleOffsets || !sampleSizes) {
        SDL_free(stsc);
        SDL_free(chunkOffsets);
        SDL_free(sampleOffsets);
        SDL_free(sampleSizes);
        return NULL;
    }
    {
        uint32_t ci;
        for (ci = 0; ci < chunkCount; ci++) {
            chunkOffsets[ci] = is64 ? JbRd64be(data + offO + 8 + (size_t)ci * 8)
                                    : (uint64_t)JbRd32be(data + offO + 8 + (size_t)ci * 4);
        }
    }
    sampleIdx = 0;
    {
        uint32_t ci, e;
        for (ci = 1; ci <= chunkCount && sampleIdx < sampleCount; ci++) {
            uint32_t spc = 0;
            uint64_t at = chunkOffsets[ci - 1];
            for (e = 0; e < stscCount; e++) {
                if (stsc[e * 3 + 0] <= ci) {
                    spc = stsc[e * 3 + 1];
                }
            }
            {
                uint32_t s;
                for (s = 0; s < spc && sampleIdx < sampleCount; s++, sampleIdx++) {
                    uint32_t sz = fixedSize ? fixedSize
                                             : JbRd32be(data + stszO + 12 + (size_t)sampleIdx * 4);
                    if (sz == 0 || at + sz > size) {
                        SDL_free(stsc);
                        SDL_free(chunkOffsets);
                        SDL_free(sampleOffsets);
                        SDL_free(sampleSizes);
                        return NULL;
                    }
                    sampleOffsets[sampleIdx] = at;
                    sampleSizes[sampleIdx] = sz;
                    at += sz;
                }
            }
        }
    }
    SDL_free(stsc);
    SDL_free(chunkOffsets);
    if (sampleIdx != sampleCount) {
        SDL_free(sampleOffsets);
        SDL_free(sampleSizes);
        return NULL;
    }

    /* Decode with FAAD2 (raw AAC frames, config from esds). */
    dec = NeAACDecOpen();
    if (!dec) {
        SDL_free(sampleOffsets);
        SDL_free(sampleSizes);
        return NULL;
    }
    {
        unsigned long sr = 0;
        unsigned char chn = 0;
        if (NeAACDecInit2(dec, asc, ascLen, &sr, &chn) < 0) {
            NeAACDecClose(dec);
            SDL_free(sampleOffsets);
            SDL_free(sampleSizes);
            return NULL;
        }
        if (sr) {
            mp4aRate = (int)sr;
        }
        if (chn) {
            mp4aChannels = chn;
        }
    }
    {
        uint32_t si;
        int decodeChannels = mp4aChannels > 0 ? mp4aChannels : 2;
        int decodeRate = mp4aRate;
        for (si = 0; si < sampleCount; si++) {
            NeAACDecFrameInfo info;
            void *out = NeAACDecDecode(dec, &info,
                                       (unsigned char *)(data + sampleOffsets[si]),
                                       sampleSizes[si]);
            uint64_t here;
            if (info.error || !out || info.samples == 0 || info.channels <= 0) {
                continue;
            }
            here = info.samples / info.channels;
            if (frames + here > ((uint64_t)1 << 27)) {
                SDL_free(pcm);
                NeAACDecClose(dec);
                SDL_free(sampleOffsets);
                SDL_free(sampleSizes);
                return NULL;
            }
            if (frames + here > capFrames) {
                uint64_t newCap = capFrames ? capFrames : 65536;
                int16_t *nb;
                while (newCap < frames + here) {
                    newCap *= 2;
                }
                nb = (int16_t *)SDL_realloc(pcm, (size_t)(newCap * info.channels) * sizeof(int16_t));
                if (!nb) {
                    SDL_free(pcm);
                    NeAACDecClose(dec);
                    SDL_free(sampleOffsets);
                    SDL_free(sampleSizes);
                    return NULL;
                }
                pcm = nb;
                capFrames = newCap;
            }
            memcpy(pcm + (size_t)(frames * info.channels), out,
                   (size_t)info.samples * sizeof(int16_t));
            decodeChannels = info.channels;
            decodeRate = (int)info.samplerate;
            frames += here;
        }
        NeAACDecClose(dec);
        SDL_free(sampleOffsets);
        SDL_free(sampleSizes);
        if (!pcm || frames == 0) {
            SDL_free(pcm);
            return NULL;
        }
        *framesOut = frames;
        *channelsOut = decodeChannels;
        *rateOut = decodeRate;
        return pcm;
    }
}

static int JbHasSuffixCi(const char *path, const char *suffix)
{
    size_t lp = strlen(path), ls = strlen(suffix), i;
    if (lp < ls) {
        return 0;
    }
    for (i = 0; i < ls; i++) {
        char a = path[lp - ls + i], b = suffix[i];
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = (char)(b - 'A' + 'a');
        }
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

/* Decodes one file whole into a fresh PCM buffer (worker thread only). Magic bytes decide the
 * decoder (RIFF, OggS, ftyp at offset 4, else MP3 frame sync); the extension is the fallback for
 * anything unrecognized, so misnamed files still decode. A 256 MB size guard bounds memory. */
static int16_t *JbDecodeFile(const char *path, uint64_t *framesOut, int *channelsOut, int *rateOut)
{
    SDL_PathInfo info;
    unsigned char *data;
    size_t size = 0;
    int16_t *pcm = NULL;

    if (!SDL_GetPathInfo(path, &info) || info.size > (Uint64)256 * 1024 * 1024) {
        return NULL;
    }
    data = JbReadFile(path, &size);
    if (!data) {
        return NULL;
    }
    if (size >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WAVE", 4) == 0) {
        pcm = JbDecodeWav(data, size, framesOut, channelsOut, rateOut);
    } else if (size >= 4 && memcmp(data, "OggS", 4) == 0) {
        pcm = JbDecodeOgg(data, size, framesOut, channelsOut, rateOut);
    } else if (size >= 8 && memcmp(data + 4, "ftyp", 4) == 0) {
        pcm = JbDecodeM4a(data, size, framesOut, channelsOut, rateOut);
    } else if (size >= 2 && data[0] == 0xff && (data[1] & 0xe0) == 0xe0) {
        pcm = JbDecodeMp3(data, size, framesOut, channelsOut, rateOut);
    } else if (JbHasSuffixCi(path, ".wav")) {
        pcm = JbDecodeWav(data, size, framesOut, channelsOut, rateOut);
    } else if (JbHasSuffixCi(path, ".ogg")) {
        pcm = JbDecodeOgg(data, size, framesOut, channelsOut, rateOut);
    } else if (JbHasSuffixCi(path, ".m4a") || JbHasSuffixCi(path, ".mp4")) {
        pcm = JbDecodeM4a(data, size, framesOut, channelsOut, rateOut);
    } else if (JbHasSuffixCi(path, ".mp3")) {
        pcm = JbDecodeMp3(data, size, framesOut, channelsOut, rateOut);
    }
    SDL_free(data);
    return pcm;
}

/* Worker thread: scans on request, decodes the requested track into the inactive slot. */
static int JbWorker(void *arg)
{
    (void)arg;
    for (;;) {
        char path[JB_PATH_MAX];
        int doScan = 0, doDecode = 0;
        SDL_LockMutex(sMutex);
        while (!sShutdown && !sWantScan && !sWantDecode) {
            SDL_WaitCondition(sCond, sMutex);
        }
        if (sShutdown) {
            SDL_UnlockMutex(sMutex);
            break;
        }
        if (sWantScan) {
            sWantScan = 0;
            doScan = 1;
        }
        if (sWantDecode) {
            snprintf(path, sizeof(path), "%s", sPendingPath);
            sWantDecode = 0;
            doDecode = 1;
        }
        SDL_UnlockMutex(sMutex);

        if (doScan) {
            JbScanAll();
        }
        if (doDecode) {
            int16_t *pcm;
            uint64_t frames = 0;
            int channels = 0, rate = 0, target;
            SDL_LockMutex(sMutex);
            target = sActiveSlot == 0 ? 1 : 0;
            SDL_UnlockMutex(sMutex);
            pcm = JbDecodeFile(path, &frames, &channels, &rate);
            if (pcm) {
                SDL_LockMutex(sMutex);
                if (strcmp(sPendingPath, path) == 0 && !sShutdown) {
                    SDL_free(sSlots[target].pcm);
                    sSlots[target].pcm = pcm;
                    sSlots[target].frames = frames;
                    sSlots[target].channels = channels;
                    sSlots[target].rate = rate;
                    sSlots[target].ready = 1;
                    sPendingSlot = target;
                    sPendingReady = 1;
                    pcm = NULL;
                }
                SDL_UnlockMutex(sMutex);
            } else {
                /* Decode failed while still wanted: let the update thread skip to the next track. */
                SDL_LockMutex(sMutex);
                if (strcmp(sPendingPath, path) == 0) {
                    sDecodeFailed = 1;
                }
                SDL_UnlockMutex(sMutex);
            }
            SDL_free(pcm);
        }
    }
    return 0;
}

/* Folder aliases for a stage id (the numeric folder name is tried first). */
static const struct { int id; const char *names[4]; } sStageNameMap[] = {
    {10, {"castle_grounds", "castle", NULL, NULL}},
    {11, {"helipad", NULL, NULL, NULL}},
    {12, {"executioners", "executioner_cove", "executioners_cove", NULL}},
    {13, {"graveyard", NULL, NULL, NULL}},
    {14, {"bamboo", "bamboo_thicket", NULL, NULL}},
    {15, {"meikyokan", NULL, NULL, NULL}},
    {16, {"cherry", "cherry_blossom", "cherry_blossom_grove", NULL}},
    {17, {"yagura", "yagura_point", NULL, NULL}},
    {18, {"deserted", "deserted_castle", NULL, NULL}},
    {19, {"moat", "dozaemon", "dozaemon_moat", NULL}},
    {20, {"dojo", "slash", NULL, NULL}},
    {21, {"warriors", "warriors_dwelling", NULL, NULL}},
    {24, {"yahiro", "yahiro_road", NULL, NULL}},
    {25, {"grotto", "underground_grotto", NULL, NULL}},
};

/* The legacy folder playlist for a context under the lock; NULL when none (vanilla audio). */
static JbList *JbLegacyLocked(int kind, int sub)
{
    int i, j;
    char numeric[16];
    if (kind == JB_CTX_MENU) {
        return &sMenuList;
    }
    if (kind == JB_CTX_SELECT) {
        if (sub >= 0 && sub < 5 && sSelectMode[sub].count > 0) {
            return &sSelectMode[sub];
        }
        return &sSelectShared;
    }
    if (kind == JB_CTX_STAGE) {
        snprintf(numeric, sizeof(numeric), "%d", sub);
        for (i = 0; i < sStageListCount; i++) {
            if (strcmp(sStageLists[i].name, numeric) == 0) {
                return &sStageLists[i].list;
            }
        }
        for (i = 0; i < (int)(sizeof(sStageNameMap) / sizeof(sStageNameMap[0])); i++) {
            if (sStageNameMap[i].id != sub) {
                continue;
            }
            for (j = 0; sStageNameMap[i].names[j]; j++) {
                int k;
                for (k = 0; k < sStageListCount; k++) {
                    if (strcmp(sStageLists[k].name, sStageNameMap[i].names[j]) == 0) {
                        return &sStageLists[k].list;
                    }
                }
            }
        }
        return NULL;
    }
    return NULL;
}

static int JbFileExists(const char *trackId)
{
    char path[JB_PATH_MAX];
    SDL_PathInfo info;
    snprintf(path, sizeof(path), "%s%s", sMusicDir, trackId);
    return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE;
}

/* Resolves the effective playback list for a context (the lock held): the active custom system's
 * assignments first (VANILLA/MUTE short-circuit; CUSTOM with every file missing falls through),
 * then the legacy folders. Sets sResState/sResOrder/sResRepeat/sEffIds/sEffCount. */
static void JbResolvePlaybackLocked(int kind, int sub, int pm)
{
    int chain[2], nchain = 0, ci;

    sResState = JB_STATE_UNSET;
    sResOrder = sShuffle ? JB_ORDER_SHUFFLE : JB_ORDER_SEQUENTIAL;
    sResRepeat = JB_REPEAT_ONE;
    sResRestart = JB_RESTART_RESTART; /* legacy folders keep today's restart-on-change behavior */
    sEffIds = NULL;
    sEffCount = 0;
    if (kind == JB_CTX_NONE) {
        return;
    }
    if (sCustomMode == JB_SYSTEM_SCREEN) {
        if (kind == JB_CTX_MENU) {
            chain[nchain++] = 0;
        } else if (kind == JB_CTX_SELECT) {
            chain[nchain++] = 2 + (sub >= 0 && sub < 5 ? sub : JB_PM_STORY);
            chain[nchain++] = 1;
        } else {
            int si = JbStageIndex(sub);
            if (si >= 0) {
                chain[nchain++] = 7 + si;
            }
        }
    } else {
        if (kind == JB_CTX_MENU) {
            chain[nchain++] = JB_TARGET_FIRST_GAMEMODE;
        } else {
            chain[nchain++] = JB_TARGET_FIRST_GAMEMODE + 1 + (pm >= 0 && pm < 5 ? pm : JB_PM_STORY);
            chain[nchain++] = JB_TARGET_FIRST_GAMEMODE;
        }
    }
    for (ci = 0; ci < nchain; ci++) {
        JbAssign *a = &sAssign[chain[ci]];
        int i, found = 0;
        if (a->state == JB_STATE_VANILLA) {
            sResState = JB_STATE_VANILLA;
            return;
        }
        if (a->state == JB_STATE_MUTE) {
            sResState = JB_STATE_MUTE;
            return;
        }
        if (a->state == JB_STATE_CUSTOM && a->count > 0) {
            for (i = 0; i < a->count; i++) {
                if (!JbFileExists(a->tracks[i])) {
                    continue;
                }
                if (found == sEffScratchCap) {
                    sEffScratchCap = sEffScratchCap ? sEffScratchCap * 2 : 64;
                    sEffScratch = (char **)SDL_realloc(sEffScratch,
                                                       sizeof(char *) * sEffScratchCap);
                }
                sEffScratch[found++] = a->tracks[i];
            }
            if (found > 0) {
                sResState = JB_STATE_CUSTOM;
                sResOrder = a->order;
                sResRepeat = a->repeat;
                sResRestart = a->restart;
                sEffIds = (const char **)sEffScratch;
                sEffCount = found;
                return;
            }
            /* every assigned file missing: fall through to the next layer */
        }
    }
    {
        JbList *legacy = JbLegacyLocked(kind, sub);
        if (legacy && legacy->count > 0) {
            sResState = JB_STATE_CUSTOM;
            sEffIds = (const char **)legacy->files;
            sEffCount = legacy->count;
        }
    }
}

static void JbResolveContext(int gameState, int playMode, int stageId,
                             int *kind, int *key, int *sub, char *name, size_t nameSize)
{
    static const char *const selectNames[5] = {
        "Select (Story)", "Select (VS)", "Select (Practice)", "Select (Slash)", "Select (Link)"};
    int pm = playMode >= 0 && playMode < 5 ? playMode : JB_PM_STORY;
    *kind = JB_CTX_NONE;
    *key = 0;
    *sub = -1;
    snprintf(name, nameSize, "—");
    if (gameState == JB_GS_INIT_CHARACTER_SELECT || gameState == JB_GS_UPDATE_CHARACTER_SELECT) {
        *kind = JB_CTX_SELECT;
        *sub = pm;
        *key = 100 + pm;
        snprintf(name, nameSize, "%s", selectNames[pm]);
    } else if (gameState == JB_GS_INIT_COMBAT || gameState == JB_GS_UPDATE_COMBAT ||
               /* Battle replay, victory scene and the continue prompt are the aftermath of the bout
                * just fought on stageId: keep resolving that stage (same key as combat, so no
                * context change fires at round boundaries) and a per-stage assignment -- CUSTOM,
                * MUTE or VANILLA alike -- carries straight through until the next real context,
                * instead of dropping to vanilla XA for the whole inter-round sequence. */
               gameState == JB_GS_INIT_BATTLE_REPLAY || gameState == JB_GS_UPDATE_BATTLE_REPLAY ||
               gameState == JB_GS_INIT_VICTORY_SCENE || gameState == JB_GS_UPDATE_VICTORY_SCENE ||
               gameState == JB_GS_INIT_CONTINUE_SCREEN || gameState == JB_GS_UPDATE_CONTINUE_SCREEN) {
        *kind = JB_CTX_STAGE;
        *sub = stageId;
        /* In Game-mode assignments a combat context is keyed by play mode, so a General/mode
         * pool persists across stage changes (portals, open world) until re-selected. */
        *key = sCustomMode == JB_SYSTEM_GAMEMODE ? 300 + pm : 200 + stageId;
        snprintf(name, nameSize, "Stage %d", stageId);
    } else if (gameState == JB_GS_INIT_OPENING || gameState == JB_GS_UPDATE_OPENING ||
               gameState == JB_GS_INIT_MAIN_MENU || gameState == JB_GS_UPDATE_MAIN_MENU ||
               gameState == JB_GS_INIT_OPTIONS_MENU || gameState == JB_GS_UPDATE_OPTIONS_MENU ||
               gameState == JB_GS_INIT_ANALOG_MENU || gameState == JB_GS_UPDATE_ANALOG_MENU ||
               gameState == JB_GS_INIT_MOVIE_THEATER || gameState == JB_GS_UPDATE_MOVIE_THEATER ||
               gameState == JB_GS_INIT_LINK_LOBBY || gameState == JB_GS_UPDATE_LINK_LOBBY) {
        *kind = JB_CTX_MENU;
        snprintf(name, nameSize, "Menu");
    }
}

/* Picks an entry index: sequential is always the first, shuffle a random other-than-current. */
static int JbPickEntry(int count, int current, int order)
{
    int idx;
    if (count <= 0) {
        return -1;
    }
    if (order != JB_ORDER_SHUFFLE || count == 1) {
        return 0;
    }
    do {
        idx = (int)(JbRand() % (uint32_t)count);
    } while (idx == current);
    return idx;
}

/* Queues a decode of effective-list index (the lock held). */
static void JbRequestEffLocked(int index)
{
    snprintf(sTrackPath, sizeof(sTrackPath), "%s%s", sMusicDir, sEffIds[index]);
    snprintf(sPendingPath, sizeof(sPendingPath), "%s", sTrackPath);
    sCurIndex = index;
    sWantDecode = 1;
    SDL_SignalCondition(sCond);
}

static void JbToastFor(const char *fullPath)
{
    const char *rel = fullPath;
    char disp[JB_PATH_MAX], text[160];
    Uint64 now;
    size_t prefixLen = strlen(sMusicDir);
    if (strncmp(fullPath, sMusicDir, prefixLen) == 0) {
        rel = fullPath + prefixLen;
    }
    if (strncmp(rel, "tracks/", 7) == 0) {
        rel += 7;
    }
    snprintf(disp, sizeof(disp), "%s", rel);
    now = SDL_GetTicksNS();
    /* Fire only on an actual song change: re-entering a context (or Repeat-One restarting) with the
     * track that was already last toasted/attempted stays silent, however much time has passed. */
    if (strcmp(disp, sLastToastId) == 0) {
        return;
    }
    {
        int rapid = sLastToastId[0] && now - sLastToastTick < 500000ull;
        snprintf(sLastToastId, sizeof(sLastToastId), "%s", disp);
        sLastToastTick = now;
        if (rapid || OverlayIsOpen()) {
            return; /* rapid hop, or the Now Playing row already shows it */
        }
    }
    snprintf(text, sizeof(text), "Now playing: %s", disp);
    OverlayToast(text);
}

/* Installs a freshly decoded track (the lock held). Also called from Mix/GetStatus so the overlay
 * status is right while the game waits under the open menu (fields do not advance there). */
static void JbApplyPendingLocked(void)
{
    int old;
    if (!sPendingReady || sPendingSlot < 0) {
        return;
    }
    old = sActiveSlot;
    sActiveSlot = sPendingSlot;
    sPendingSlot = -1;
    sPendingReady = 0;
    sAdvancePending = 0;
    sPosFixed = 0;
    if (old >= 0 && old != sActiveSlot) {
        SDL_free(sSlots[old].pcm);
        sSlots[old].pcm = NULL;
        sSlots[old].ready = 0;
    }
    if (sEnabled && !sPaused && !sExhausted && sResState == JB_STATE_CUSTOM) {
        JbToastFor(sTrackPath);
    }
}

static int JbAudibleLocked(void)
{
    return sEnabled && !sPaused && !sExhausted && sResState == JB_STATE_CUSTOM &&
           sActiveSlot >= 0 && sSlots[sActiveSlot].ready;
}

/* Whether the XA (disc) contribution should be ducked to silence this field. */
static int JbDuckLocked(void)
{
    if (!sEnabled || (sCtxKind == JB_CTX_NONE && !sPlayThroughNone)) {
        return 0;
    }
    if (sResState == JB_STATE_MUTE) {
        return 1;
    }
    if (sPaused || sExhausted) {
        return 0;
    }
    return sResState == JB_STATE_CUSTOM && sEffCount > 0;
}

/* Re-resolves playback after a scan/assignment rebuild (the lock held): keeps the current track
 * when it is still in the effective list (updating its index), else stops and re-picks. */
static void JbReresolveLocked(void)
{
    char keptPath[JB_PATH_MAX];
    int i, kept = 0;
    snprintf(keptPath, sizeof(keptPath), "%s", sTrackPath);
    JbResolvePlaybackLocked(sCtxKind, sCtxSub, sCtxPm);
    if (!keptPath[0] || sResState != JB_STATE_CUSTOM) {
        return;
    }
    for (i = 0; i < sEffCount; i++) {
        char path[JB_PATH_MAX];
        snprintf(path, sizeof(path), "%s%s", sMusicDir, sEffIds[i]);
        if (strcmp(path, keptPath) == 0) {
            sCurIndex = i;
            kept = 1;
            break;
        }
    }
    if (!kept) {
        sActiveSlot = -1;
        sExhausted = 0;
        sAdvanceSteps = 0;
        if (sEnabled && sEffCount > 0) {
            JbRequestEffLocked(JbPickEntry(sEffCount, -1, sResOrder));
        } else {
            sTrackPath[0] = 0;
            sCurIndex = -1;
        }
    }
}

/* -------------------------------------------------------------- public API */

void JukeboxInit(const char *musicDir)
{
    const char *base;
    if (sMutex) {
        return;
    }
    sMutex = SDL_CreateMutex();
    sCond = SDL_CreateCondition();
    if (!musicDir) {
        /* The music root beside the executable, with one layout concession: the launcher runs the
         * game from build/, while users keep music/ at the repository root beside the launcher.
         * Prefer <exe>/music; when the exe dir is a trailing "build" component and has no music/
         * of its own, fall back to <parent>/music. jukebox.ini and every track path resolve
         * relative to the chosen root, so assignments and files always stay aligned. */
        base = SDL_GetBasePath();
        snprintf(sMusicDir, sizeof(sMusicDir), "%smusic/", base ? base : "");
        {
            SDL_PathInfo info;
            if (!SDL_GetPathInfo(sMusicDir, &info) && base) {
                char exeDir[JB_PATH_MAX];
                size_t len = strlen(base), i;
                snprintf(exeDir, sizeof(exeDir), "%s", base);
                while (len > 1 && (exeDir[len - 1] == '/' || exeDir[len - 1] == '\\')) {
                    exeDir[--len] = 0;
                }
                i = len;
                while (i > 0 && exeDir[i - 1] != '/' && exeDir[i - 1] != '\\') {
                    i--;
                }
                if (len - i == 5) {
                    const char *last = exeDir + i;
                    int isBuild = 1, k;
                    for (k = 0; k < 5; k++) {
                        char c = last[k];
                        if (c >= 'A' && c <= 'Z') {
                            c = (char)(c - 'A' + 'a');
                        }
                        if (c != "build"[k]) {
                            isBuild = 0;
                        }
                    }
                    if (isBuild && i > 0) {
                        char parent[JB_PATH_MAX];
                        /* first i chars are the parent including its trailing separator */
                        snprintf(parent, sizeof(parent), "%.*smusic/", (int)i, exeDir);
                        if (SDL_GetPathInfo(parent, &info)) {
                            snprintf(sMusicDir, sizeof(sMusicDir), "%s", parent);
                        }
                    }
                }
            }
        }
    } else {
        snprintf(sMusicDir, sizeof(sMusicDir), "%s", musicDir);
        if (sMusicDir[0] && sMusicDir[strlen(sMusicDir) - 1] != '/') {
            strncat(sMusicDir, "/", sizeof(sMusicDir) - strlen(sMusicDir) - 1);
        }
    }
    JbLoadAssignments(); /* custom mode + persisted mute + assignments (before the thread starts) */
    sEnabled = g_settings.jukeboxEnabled;
    sVolume = g_settings.jukeboxVolume;
    sShuffle = g_settings.jukeboxShuffle;
    sRng = (uint32_t)SDL_GetTicksNS() ^ 0x9e3779b9u;
    if (!sRng) {
        sRng = 1;
    }
    sWantScan = 1;
    sThread = SDL_CreateThread(JbWorker, "jukebox", NULL);
    fprintf(stderr, "jukebox: %s (%s, volume %d%%)\n", sMusicDir,
            sEnabled ? "enabled" : "disabled", sVolume);
}

void JukeboxShutdown(void)
{
    int i, t;
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sShutdown = 1;
    SDL_SignalCondition(sCond);
    SDL_UnlockMutex(sMutex);
    if (sThread) {
        SDL_WaitThread(sThread, NULL);
        sThread = NULL;
    }
    for (i = 0; i < 2; i++) {
        SDL_free(sSlots[i].pcm);
        sSlots[i].pcm = NULL;
    }
    JbFreeList(&sMenuList);
    JbFreeList(&sSelectShared);
    for (i = 0; i < 5; i++) {
        JbFreeList(&sSelectMode[i]);
    }
    JbFreeList(&sLibrary);
    for (i = 0; i < sStageListCount; i++) {
        JbFreeList(&sStageLists[i].list);
    }
    SDL_free(sStageLists);
    SDL_free(sPlaylists);
    sStageLists = NULL;
    sPlaylists = NULL;
    sStageListCount = 0;
    sPlaylistCount = 0;
    for (t = 0; t < JB_TARGET_COUNT; t++) {
        JbAssignClear(&sAssign[t]);
    }
    SDL_free(sEffScratch);
    sEffScratch = NULL;
    SDL_DestroyCondition(sCond);
    SDL_DestroyMutex(sMutex);
    sCond = NULL;
    sMutex = NULL;
}

void JukeboxSetEnabled(int on)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sEnabled = on != 0;
    if (sEnabled) {
        sCtxKind = -1; /* re-resolve the context on the next field */
    }
    SDL_UnlockMutex(sMutex);
}

void JukeboxSetVolume(int percent)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sVolume = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    SDL_UnlockMutex(sMutex);
}

void JukeboxSetShuffle(int on)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sShuffle = on != 0;
    SDL_UnlockMutex(sMutex);
}

void JukeboxSetMuted(int on)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sPaused = on != 0;
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

int JukeboxMuted(void)
{
    int v = 0;
    if (sMutex) {
        SDL_LockMutex(sMutex);
        v = sPaused;
        SDL_UnlockMutex(sMutex);
    }
    return v;
}

void JukeboxSetCustomMode(int gamemode)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sCustomMode = gamemode ? JB_SYSTEM_GAMEMODE : JB_SYSTEM_SCREEN;
    sCtxKind = -1; /* re-resolve under the new system on the next field */
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

int JukeboxCustomMode(void)
{
    return sCustomMode;
}

void JukeboxSetPlayThroughNone(int on)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sPlayThroughNone = on != 0;
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

int JukeboxPlayThroughNone(void)
{
    return sPlayThroughNone;
}

void JukeboxUpdateContext(int gameState, int playMode, int stageId)
{
    int kind = JB_CTX_NONE, key = 0, sub = -1, duck;
    char name[48];
    if (!sMutex) {
        return;
    }
    JbResolveContext(gameState, playMode, stageId, &kind, &key, &sub, name, sizeof(name));
    SDL_LockMutex(sMutex);

    if (kind != sCtxKind || key != sCtxKey) {
        /* Snapshot playback before touching it: a same-track resume below restores all of it, and
         * a remaining JB_CTX_NONE break holds it untouched. (Battle replay / victory / continue no
         * longer arrive here from combat: they resolve as the same stage context.) */
        char prevPath[JB_PATH_MAX];
        uint64_t prevPos = sPosFixed;
        int prevSlot = sActiveSlot, prevExhausted = sExhausted, prevSteps = sAdvanceSteps;
        int prevResState = sResState, resumed = 0;
        snprintf(prevPath, sizeof(prevPath), "%s", sTrackPath);
        sCtxKind = kind;
        sCtxKey = key;
        sCtxSub = sub;
        sCtxPm = playMode;
        snprintf(sCtxName, sizeof(sCtxName), "%s", name);
        sPendingReady = 0;
        sPendingSlot = -1;
        sPendingPath[0] = 0;
        sWantDecode = 0;
        sWantAdvance = 0;
        sAdvancePending = 0;
        sDecodeFailed = 0;
        sSeenScanGeneration = sScanGeneration;
        sSeenAssignGeneration = sAssignGeneration;
        if (kind == JB_CTX_NONE && sPlayThroughNone && prevResState == JB_STATE_CUSTOM) {
            /* Play through the interlude: keep the resolution, slot and cursor as they are. */
        } else {
            int keepPlayback = kind == JB_CTX_NONE && prevSlot >= 0 && prevPath[0];
            if (!keepPlayback) {
                sActiveSlot = -1;
                sPosFixed = 0;
                sCurIndex = -1;
                sTrackPath[0] = 0;
                sExhausted = 0;
                sAdvanceSteps = 0;
            }
            JbResolvePlaybackLocked(kind, sub, playMode);
            if (!keepPlayback && sEnabled && sResState == JB_STATE_CUSTOM && sEffCount > 0 &&
                !sResRestart && prevPath[0] && prevSlot >= 0 && sSlots[prevSlot].ready) {
                int i;
                for (i = 0; i < sEffCount; i++) {
                    char path[JB_PATH_MAX];
                    snprintf(path, sizeof(path), "%s%s", sMusicDir, sEffIds[i]);
                    if (strcmp(path, prevPath) == 0) {
                        sActiveSlot = prevSlot;
                        sPosFixed = prevPos;
                        sCurIndex = i;
                        snprintf(sTrackPath, sizeof(sTrackPath), "%s", prevPath);
                        sExhausted = prevExhausted;
                        sAdvanceSteps = prevSteps;
                        resumed = 1;
                        break;
                    }
                }
            }
            if (!resumed && sEnabled && sResState == JB_STATE_CUSTOM && sEffCount > 0) {
                JbRequestEffLocked(JbPickEntry(sEffCount, -1, sResOrder));
                fprintf(stderr, "jukebox: %s -> %s\n", sCtxName, JbBasename(sTrackPath));
            }
        }
    } else if (sScanGeneration != sSeenScanGeneration || sAssignGeneration != sSeenAssignGeneration) {
        sSeenScanGeneration = sScanGeneration;
        sSeenAssignGeneration = sAssignGeneration;
        JbReresolveLocked();
    }

    if (sDecodeFailed) {
        /* The wanted track would not decode: skip it like an end-of-track advance. */
        sDecodeFailed = 0;
        sAdvancePending = 0;
        sWantAdvance = 1;
    }
    if (sWantAdvance) {
        sWantAdvance = 0;
        sAdvancePending = 1;
        if (sEnabled && sResState == JB_STATE_CUSTOM && sEffCount > 0 && !sExhausted) {
            int idx = -1;
            if (sResRepeat == JB_REPEAT_ALL) {
                if (sResOrder == JB_ORDER_SHUFFLE) {
                    idx = JbPickEntry(sEffCount, sCurIndex, JB_ORDER_SHUFFLE);
                } else {
                    idx = (sCurIndex + 1) % sEffCount;
                }
            } else if (sResRepeat == JB_REPEAT_THROUGH) {
                if (sResOrder == JB_ORDER_SHUFFLE) {
                    if (sAdvanceSteps < sEffCount - 1) {
                        idx = JbPickEntry(sEffCount, sCurIndex, JB_ORDER_SHUFFLE);
                        sAdvanceSteps++;
                    }
                } else if (sCurIndex + 1 < sEffCount) {
                    idx = sCurIndex + 1;
                }
            }
            if (idx >= 0) {
                JbRequestEffLocked(idx);
                fprintf(stderr, "jukebox: advance -> %s\n", JbBasename(sTrackPath));
            } else {
                sExhausted = 1; /* finished without repeat: vanilla XA from here */
            }
        }
    }

    JbApplyPendingLocked();
    duck = JbDuckLocked();
    SDL_UnlockMutex(sMutex);
    CdAudioSetGain(duck ? 0.0f : 1.0f);
}

void JukeboxMix(short *stereo, int frames)
{
    JbSlot *slot;
    float gain;
    uint64_t step, totalFixed;
    int i, c;
    if (!sMutex || !stereo || frames <= 0) {
        return;
    }
    SDL_LockMutex(sMutex);
    JbApplyPendingLocked();
    if (!JbAudibleLocked()) {
        SDL_UnlockMutex(sMutex);
        return;
    }
    slot = &sSlots[sActiveSlot];
    gain = sVolume / 100.0f;
    step = ((uint64_t)(uint32_t)slot->rate << 16) / SPU_SAMPLE_RATE;
    totalFixed = slot->frames << 16;
    for (i = 0; i < frames; i++) {
        uint64_t idx, frac, next;
        if (sPosFixed >= totalFixed) {
            if (sResRepeat == JB_REPEAT_ONE) {
                sPosFixed %= totalFixed;
            } else {
                /* End of track: stop adding this call; UpdateContext advances or exhausts.
                 * sAdvancePending keeps the wrap from re-firing every field while the next
                 * track decodes (it clears on install or on decode failure). */
                if (!sAdvancePending) {
                    sWantAdvance = 1;
                    sAdvancePending = 1;
                }
                break;
            }
        }
        idx = sPosFixed >> 16;
        frac = sPosFixed & 0xffffu;
        next = idx + 1 < slot->frames ? idx + 1 : 0;
        for (c = 0; c < 2; c++) {
            int32_t a = slot->channels > 1 ? slot->pcm[idx * slot->channels + c]
                                           : slot->pcm[idx];
            int32_t b = slot->channels > 1 ? slot->pcm[next * slot->channels + c]
                                           : slot->pcm[next];
            int32_t v = a + (int32_t)(((int64_t)(b - a) * (int64_t)frac) >> 16);
            int32_t out = (int32_t)stereo[i * 2 + c] + (int32_t)(v * gain);
            stereo[i * 2 + c] = (short)(out < -32768 ? -32768 : (out > 32767 ? 32767 : out));
        }
        sPosFixed += step;
    }
    SDL_UnlockMutex(sMutex);
}

static void JbStepTrack(int dir)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    JbResolvePlaybackLocked(sCtxKind, sCtxSub, sCtxPm);
    if (sResState == JB_STATE_CUSTOM && sEffCount > 0) {
        int idx;
        if (dir > 0 && sResOrder == JB_ORDER_SHUFFLE) {
            idx = JbPickEntry(sEffCount, sCurIndex, JB_ORDER_SHUFFLE);
        } else {
            idx = sCurIndex + dir;
            if (idx < 0) {
                idx = sEffCount - 1;
            } else if (idx >= sEffCount) {
                idx = 0;
            }
        }
        sExhausted = 0;
        sWantAdvance = 0;
        sAdvancePending = 0;
        sDecodeFailed = 0;
        sAdvanceSteps = 0;
        sPaused = 0;
        JbRequestEffLocked(idx);
        fprintf(stderr, "jukebox: %s -> %s\n", sCtxName, JbBasename(sTrackPath));
    }
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments(); /* a step may have cleared the persisted mute */
}

void JukeboxNext(void)
{
    JbStepTrack(1);
}

void JukeboxPrev(void)
{
    JbStepTrack(-1);
}

void JukeboxTogglePause(void)
{
    JukeboxSetMuted(JukeboxMuted() ? 0 : 1);
}

int JukeboxScanGeneration(void)
{
    int gen = 0;
    if (sMutex) {
        SDL_LockMutex(sMutex);
        gen = sScanGeneration;
        SDL_UnlockMutex(sMutex);
    }
    return gen;
}

void JukeboxRescan(void)
{
    if (!sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    sWantScan = 1;
    SDL_SignalCondition(sCond);
    SDL_UnlockMutex(sMutex);
}

void JukeboxGetStatus(JukeboxStatus *out)
{
    memset(out, 0, sizeof(*out));
    if (!sMutex) {
        snprintf(out->context, sizeof(out->context), "—");
        return;
    }
    SDL_LockMutex(sMutex);
    JbApplyPendingLocked();
    snprintf(out->context, sizeof(out->context), "%s", sCtxName);
    snprintf(out->track, sizeof(out->track), "%s", sTrackPath[0] ? JbBasename(sTrackPath) : "");
    out->playing = JbAudibleLocked();
    out->enabled = sEnabled;
    out->paused = sPaused;
    out->index = sCurIndex >= 0 && sTrackPath[0] ? sCurIndex + 1 : 0;
    out->count = sResState == JB_STATE_CUSTOM ? sEffCount : 0;
    SDL_UnlockMutex(sMutex);
}

/* ------------------------------------------------------- targets & library */

int JukeboxTargetCount(void)
{
    return sCustomMode == JB_SYSTEM_GAMEMODE ? 6 : 21;
}

int JukeboxTargetAt(int row)
{
    if (sCustomMode == JB_SYSTEM_GAMEMODE) {
        return JB_TARGET_FIRST_GAMEMODE + row;
    }
    return row;
}

const char *JukeboxTargetName(int target)
{
    static char stageBuf[4][64];
    static int stageBufAt;
    static const char *const names[7] = {"Menu", "Select (all modes)", "Select (Story)",
                                          "Select (VS)", "Select (Practice)", "Select (Slash)",
                                          "Select (Link)"};
    static const char *const modeNames[6] = {"General (Play Everywhere)", "Mode: Story", "Mode: VS",
                                             "Mode: Practice", "Mode: Slash", "Mode: Link"};
    char *buf;
    if (target >= 0 && target <= 6) {
        return names[target];
    }
    if (target >= JB_TARGET_FIRST_GAMEMODE && target < JB_TARGET_COUNT) {
        return modeNames[target - JB_TARGET_FIRST_GAMEMODE];
    }
    if (target >= 7 && target <= 20) {
        buf = stageBuf[stageBufAt++ & 3];
        snprintf(buf, sizeof(stageBuf[0]), "Stage %d: %s", sStageIds[target - 7],
                 sStageDisplay[target - 7]);
        return buf;
    }
    return "Menu";
}

void JukeboxGetTargetInfo(int target, JukeboxTargetInfo *out)
{
    JbAssign *a;
    int i, found = 0;
    memset(out, 0, sizeof(*out));
    if (target < 0 || target >= JB_TARGET_COUNT || !sMutex) {
        return;
    }
    SDL_LockMutex(sMutex);
    a = &sAssign[target];
    out->state = a->state;
    out->order = a->order;
    out->repeat = a->repeat;
    out->restart = a->restart;
    out->assigned = a->count;
    for (i = 0; i < a->count; i++) {
        if (JbFileExists(a->tracks[i])) {
            found++;
        }
    }
    out->found = found;
    SDL_UnlockMutex(sMutex);
}

static void JbTouchAssign(void)
{
    sAssignGeneration++;
}

void JukeboxSetTargetState(int target, int state)
{
    if (!sMutex || target < 0 || target >= JB_TARGET_COUNT) {
        return;
    }
    SDL_LockMutex(sMutex);
    sAssign[target].state = state;
    JbTouchAssign();
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

void JukeboxSetTargetOrder(int target, int shuffle)
{
    if (!sMutex || target < 0 || target >= JB_TARGET_COUNT) {
        return;
    }
    SDL_LockMutex(sMutex);
    sAssign[target].order = shuffle ? JB_ORDER_SHUFFLE : JB_ORDER_SEQUENTIAL;
    JbTouchAssign();
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

void JukeboxSetTargetRestart(int target, int restart)
{
    if (!sMutex || target < 0 || target >= JB_TARGET_COUNT) {
        return;
    }
    SDL_LockMutex(sMutex);
    sAssign[target].restart = restart ? JB_RESTART_RESTART : JB_RESTART_RESUME;
    JbTouchAssign();
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

void JukeboxSetTargetRepeat(int target, int repeat)
{
    if (!sMutex || target < 0 || target >= JB_TARGET_COUNT) {
        return;
    }
    SDL_LockMutex(sMutex);
    sAssign[target].repeat = repeat < JB_REPEAT_ONE ? JB_REPEAT_ONE
                             : (repeat > JB_REPEAT_THROUGH ? JB_REPEAT_THROUGH : repeat);
    JbTouchAssign();
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

void JukeboxToggleTrack(int target, const char *trackId)
{
    JbAssign *a;
    int i;
    if (!sMutex || target < 0 || target >= JB_TARGET_COUNT || !trackId) {
        return;
    }
    SDL_LockMutex(sMutex);
    a = &sAssign[target];
    for (i = 0; i < a->count; i++) {
        if (strcmp(a->tracks[i], trackId) == 0) {
            break;
        }
    }
    if (i < a->count) {
        SDL_free(a->tracks[i]);
        for (; i + 1 < a->count; i++) {
            a->tracks[i] = a->tracks[i + 1];
        }
        a->count--;
    } else {
        JbAssignAdd(a, trackId);
    }
    if (a->state == JB_STATE_UNSET) {
        a->state = JB_STATE_CUSTOM;
    }
    JbTouchAssign();
    SDL_UnlockMutex(sMutex);
    JbSaveAssignments();
}

int JukeboxTrackAssigned(int target, const char *trackId)
{
    JbAssign *a;
    int i, found = 0;
    if (!sMutex || target < 0 || target >= JB_TARGET_COUNT || !trackId) {
        return 0;
    }
    SDL_LockMutex(sMutex);
    a = &sAssign[target];
    for (i = 0; i < a->count; i++) {
        if (strcmp(a->tracks[i], trackId) == 0) {
            found = 1;
            break;
        }
    }
    SDL_UnlockMutex(sMutex);
    return found;
}

int JukeboxPlaylistCount(void)
{
    int n = 0;
    if (sMutex) {
        SDL_LockMutex(sMutex);
        n = sPlaylistCount;
        SDL_UnlockMutex(sMutex);
    }
    return n + 1; /* + All Songs */
}

const char *JukeboxPlaylistName(int playlist)
{
    static char buf[JB_NAME_MAX];
    const char *name = "";
    if (playlist <= 0) {
        return "All Songs";
    }
    if (sMutex) {
        SDL_LockMutex(sMutex);
        if (playlist - 1 < sPlaylistCount) {
            name = sPlaylists[playlist - 1];
        }
        snprintf(buf, sizeof(buf), "%s", name);
        SDL_UnlockMutex(sMutex);
        return buf;
    }
    return name;
}

static int JbLibraryMatches(const char *trackId, const char *playlist)
{
    size_t n;
    if (!playlist || !playlist[0]) {
        return 1;
    }
    n = strlen(playlist);
    return strncmp(trackId, "tracks/", 7) == 0 && strncmp(trackId + 7, playlist, n) == 0 &&
           trackId[7 + n] == '/';
}

int JukeboxLibraryCount(int playlist)
{
    int i, n = 0;
    const char *name = playlist > 0 ? JukeboxPlaylistName(playlist) : "";
    if (playlist > 0 && !name[0]) {
        return 0;
    }
    if (!sMutex) {
        return 0;
    }
    SDL_LockMutex(sMutex);
    for (i = 0; i < sLibrary.count; i++) {
        if (JbLibraryMatches(sLibrary.files[i], playlist > 0 ? name : NULL)) {
            n++;
        }
    }
    SDL_UnlockMutex(sMutex);
    return n;
}

const char *JukeboxLibraryTrack(int playlist, int index)
{
    static char buf[JB_PATH_MAX];
    int i, seen = 0;
    const char *name = playlist > 0 ? JukeboxPlaylistName(playlist) : "";
    if (!sMutex || index < 0) {
        return "";
    }
    SDL_LockMutex(sMutex);
    for (i = 0; i < sLibrary.count; i++) {
        if (!JbLibraryMatches(sLibrary.files[i], playlist > 0 ? name : NULL)) {
            continue;
        }
        if (seen == index) {
            snprintf(buf, sizeof(buf), "%s", sLibrary.files[i]);
            SDL_UnlockMutex(sMutex);
            return buf;
        }
        seen++;
    }
    SDL_UnlockMutex(sMutex);
    return "";
}
