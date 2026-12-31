/* The host-side jukebox: a central track library (music/tracks/<playlist>/) plus the legacy
 * per-context folders, decoded on a worker thread and mixed into the field audio in host.c. All
 * state lives here, in host memory only: nothing is in the simulation, the PS1 RAM mirror or a save
 * state, so rollback, replays and netplay are unaffected. The current context (menu / select screen
 * / stage) is read one-way from the game state each field; while a custom track is playing (or a
 * per-target MUTE applies) the XA CD-audio gain is zeroed in xa.c (the CD stream itself keeps
 * advancing untouched). Assignments and per-target options persist in music/jukebox.ini; the master
 * on/off, volume and default shuffle live in dojo.ini (settings.h). */
#ifndef PORT_JUKEBOX_H
#define PORT_JUKEBOX_H

typedef struct JukeboxStatus {
    char context[48]; /* "Menu", "Select (VS)", "Stage 17", ... */
    char track[96];   /* current track's file name, or "" */
    int playing;      /* a custom track is audible right now */
    int enabled;      /* custom mode on (0 = master Vanilla) */
    int paused;       /* muted */
    int index;        /* 1-based track number in the resolved list, 0 when none */
    int count;        /* tracks in the resolved list */
} JukeboxStatus;

/* Assignment/playback enums, shared with the overlay. */
#define JB_ORDER_SEQUENTIAL 0
#define JB_ORDER_SHUFFLE 1
#define JB_REPEAT_ONE 0     /* loop the track (the original folder behavior) */
#define JB_REPEAT_ALL 1     /* advance at track end, wrapping the list */
#define JB_REPEAT_THROUGH 2 /* advance at track end, then stop to vanilla XA */
#define JB_STATE_UNSET 0    /* no assignment: fall through to legacy folders / vanilla */
#define JB_STATE_CUSTOM 1
#define JB_STATE_VANILLA 2  /* disc XA for this target, no fallback */
#define JB_STATE_MUTE 3     /* silence (no custom, XA ducked) for this target */
#define JB_RESTART_RESUME 0    /* keep playing the same track across context changes */
#define JB_RESTART_RESTART 1   /* restart the track whenever the context changes */
#define JB_SYSTEM_SCREEN 0
#define JB_SYSTEM_GAMEMODE 1

/* Assignment targets. Screen system: 0 Menu, 1 Select (shared), 2..6 Select by mode
 * (Story, VS, Practice, Slash, Link), 7..20 stages. Game-mode system: 21 General
 * (Play Everywhere), 22..26 by mode (Story, VS, Practice, Slash, Link). */
#define JB_TARGET_COUNT 27
#define JB_TARGET_FIRST_GAMEMODE 21

typedef struct JukeboxTargetInfo {
    int state;    /* JB_STATE_* */
    int order;    /* JB_ORDER_* */
    int repeat;   /* JB_REPEAT_* */
    int restart;  /* JB_RESTART_*: restart the track on context change, or resume it */
    int assigned; /* entries in the assignment list */
    int found;    /* of those, files that currently exist */
} JukeboxTargetInfo;

/* Starts the worker thread, loads music/jukebox.ini and requests the first folder scan.
 * musicDir NULL means "music" beside the executable. Initial values come from the settings
 * (master toggle, volume, default shuffle) and the assignments file (custom mode, muted). */
/* Whether it was started: only when the player turned it on (the setting, at the start). */
int JukeboxReady(void);
void JukeboxInit(const char *musicDir);
void JukeboxShutdown(void);

void JukeboxSetEnabled(int on); /* master toggle: 0 = Vanilla (disc XA) everywhere */
void JukeboxSetVolume(int percent); /* 0..100, layered under the master volume */
void JukeboxSetShuffle(int on);     /* default order for targets without a stored one */
void JukeboxSetMuted(int on);       /* persisted global mute (pause) */
int JukeboxMuted(void);
void JukeboxSetCustomMode(int gamemode); /* JB_SYSTEM_*; persisted; forces re-resolve */
int JukeboxCustomMode(void);
/* Play through the remaining no-context breaks (story cutscenes/prologue and similar, which
 * resolve to no context): 0 = yield to vanilla XA there and resume after, 1 = keep the custom
 * track going through them. Battle replay / victory / continue are not covered by this toggle:
 * they resolve as the just-fought stage, so a per-stage assignment carries through them either
 * way. Persisted in jukebox.ini [master]. */
void JukeboxSetPlayThroughNone(int on);
int JukeboxPlayThroughNone(void);

/* Per field, from the host loop: the game state, play mode and stage id (plain values, read one-way). */
void JukeboxUpdateContext(int gameState, int playMode, int stageId);
/* Adds the playing custom track into one field of stereo samples (in place), when audible. */
void JukeboxMix(short *stereo, int frames);

void JukeboxNext(void);
void JukeboxPrev(void);
void JukeboxTogglePause(void); /* same as JukeboxSetMuted(!muted), persisted */
void JukeboxRescan(void);
/* Bumped every time the worker finishes rebuilding the playlists; the overlay watches it to
 * refresh its cached counts after a rescan completes. */
int JukeboxScanGeneration(void);
void JukeboxGetStatus(JukeboxStatus *out);

/* Targets and assignments, for the overlay's two-level pages. Track identifiers are
 * music-relative paths ("tracks/rock/song.mp3", "menu/theme.mp3", "stage/17/x.mp3"). */
int JukeboxTargetCount(void); /* by the active custom system (21 or 6) */
int JukeboxTargetAt(int row); /* row in the active system's list -> absolute target index */
const char *JukeboxTargetName(int target);
void JukeboxGetTargetInfo(int target, JukeboxTargetInfo *out);
void JukeboxSetTargetState(int target, int state);
void JukeboxSetTargetOrder(int target, int shuffle);
void JukeboxSetTargetRepeat(int target, int repeat);
void JukeboxSetTargetRestart(int target, int restart); /* JB_RESTART_* */
void JukeboxToggleTrack(int target, const char *trackId);
int JukeboxTrackAssigned(int target, const char *trackId);

/* The browsable library: playlist 0 is All Songs, 1..N are music/tracks/<folder>/ in name order
 * (legacy folders are resolution fallbacks, not browsable playlists). */
int JukeboxPlaylistCount(void);
const char *JukeboxPlaylistName(int playlist);
int JukeboxLibraryCount(int playlist);
const char *JukeboxLibraryTrack(int playlist, int index);

#endif
