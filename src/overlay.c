/* The options overlay (overlay.h), drawn on the CPU into a transparent picture with SDL's own renderer and
 * debug font, which each renderer lays over the game.
 *
 * Pages: the main page, the options, the controls, online play, private matches, a code to type, and a page
 * for waiting (a queue, a room, an opponent connecting). Holding Select (Backspace, or a gamepad's Select/Back button) for two
 * seconds goes to the previous page, leaves a queue, or, in an online match, leaves the match. */

#include <stdio.h>
#include <string.h>
#include "overlay.h"
#include "settings.h"
#include "online.h"
#include "input.h"
#include "pc_gameui.h"
#include "pc_art.h"
#include "pc_rules.h" /* the select screen's looks: kept in step with the settings below */
#include "jukebox.h"
#include "movepage.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h" /* vendored single header (like dr_mp3.h/stb_vorbis.h): system-font text for the overlay */

#define BACK_HOLD_MS 2000
#define TOAST_MS     5000
#define STICK_ON     20000
#define STICK_OFF    12000
#define CAPTURE_MS   6000

typedef enum Page {
    PAGE_MAIN, PAGE_OPTIONS, PAGE_CONTROLS, PAGE_ONLINE, PAGE_PRIVATE, PAGE_CODE, PAGE_WAIT, PAGE_REPLAYS,
    PAGE_JUKEBOX, PAGE_JUKEBOX_TRACKS, PAGE_MODS, PAGE_COUNT
} Page;

enum { MAIN_RESUME, MAIN_ONLINE, MAIN_OPTIONS, MAIN_CONTROLS, MAIN_MODS, MAIN_JUKEBOX, MAIN_QUIT, MAIN_COUNT };
enum { MOD_BOSSES, MOD_LAYOUT, MOD_COSTUMES, MOD_ARENAS, MOD_FAST_LOADING, MOD_PORTRAITS, MOD_BACK, MOD_COUNT };
enum {
    JB_ENABLE, JB_MUTE, JB_VOLUME, JB_SYSTEM, JB_PLAYTHROUGH, JB_TRACK, JB_PREV, JB_NEXT, JB_PLAYPAUSE, JB_RESCAN,
    JB_TARGET_FIRST
};
/* The tracks page's fixed rows are computed from the filtered track count (sJukeboxTrackRows). */
static int sJukeboxTarget, sJukeboxFilter, sJukeboxTrackRows;
static char sJukeboxTracksTitle[64];
enum {
    OPT_FPS, OPT_SCALE, OPT_ASPECT, OPT_RENDERER, OPT_DOWNSAMPLE, OPT_CRT, OPT_CURVATURE, OPT_DISPLAY, OPT_VSYNC,
    OPT_VOLUME, OPT_COUNTER, OPT_SKIP_TITLES, OPT_DELAY, OPT_QUICK_PING, OPT_FIRST_TO, OPT_FIX_BUGS, OPT_EXTRAS, OPT_BLOOD,
    OPT_BACK,
    OPT_COUNT
};
/* The controls page: the devices and rumble, then a row of bindings for each console button. */
enum {
    CTL_PAD1, CTL_PAD2, CTL_KEYBOARD, CTL_ANALOG, CTL_DEADZONE, CTL_RUMBLE, CTL_HAPTICS, CTL_RESET, CTL_BIND,
    CTL_BACK = CTL_BIND + SETTINGS_BUTTONS, CTL_COUNT
};
#define CTL_COLUMNS (SETTINGS_BIND_SLOTS + 1) /* the bindings, then the row's reset */
enum {
    ONLINE_ROW_QUICK, ONLINE_ROW_PRIVATE, ONLINE_ROW_HILL, ONLINE_ROW_PRIVATE_HILL, ONLINE_ROW_REPLAYS, ONLINE_ROW_BACK,
    ONLINE_ROW_COUNT
};
#define REPLAYS_SHOWN 12
enum { PRIVATE_CREATE, PRIVATE_JOIN, PRIVATE_HOST_DIRECT, PRIVATE_JOIN_DIRECT, PRIVATE_SET, PRIVATE_BACK, PRIVATE_COUNT };
enum { CODE_ENTRY, CODE_GO, CODE_BACK, CODE_COUNT };
enum { WAIT_LEAVE, WAIT_WATCH, WAIT_COUNT };

/* The replays page's rows are the replays found, then Back. */
static int sRowCounts[PAGE_COUNT] = {MAIN_COUNT, OPT_COUNT,  CTL_COUNT,  ONLINE_ROW_COUNT,
                                     PRIVATE_COUNT, CODE_COUNT, WAIT_COUNT, 1, JB_TARGET_FIRST + 1, 6, MOD_COUNT};
static const char *const sTitles[PAGE_COUNT] = {"DOJO",          "OPTIONS",      "CONTROLS",    "PLAY ONLINE",
                                                "PRIVATE MATCH", "ENTER A CODE", "PLAY ONLINE", "REPLAYS",
                                                "JUKEBOX", "JUKEBOX", "MODS"};
static char sReplays[REPLAYS_SHOWN][96];
static int sReplayCount;
static const char *const sMainLabels[MAIN_COUNT] = {"Resume", "Play online", "Options",
                                                     "Controls", "Mods", "Jukebox", "Quit game"};
static const char *const sModLabels[MOD_COUNT] = {"Play as the bosses", "Their select screen", "Other costumes", "More arenas",
                                                    "Faster loading", "Custom portraits", "Back"};
static const char *const sJukeboxLabels[JB_TARGET_FIRST] = {"Custom music",    "Muted",      "Music volume",
                                                               "Assignments",   "Play through breaks", "Now playing",
                                                               "Previous track", "Next track", "Play / Pause",
                                                               "Rescan folders"};
static const char *const sJukeboxTracksFixed[5] = {"Order", "Repeat", "Assignment", "Restart", "Back"};
static const char *const sOptionLabels[OPT_COUNT] = {
    "Frame rate", "Resolution", "Aspect ratio", "Renderer", "Downsampling", "CRT", "CRT curvature", "Display",
    "VSync", "Volume", "Frame counter", "At launch", "Online input delay", "Quick play filter", "Private match set", "Original bugs", "Extras", "Blood", "Back",
};
static const char *const sControlLabels[CTL_BIND] = {
    "Player 1 gamepad", "Player 2 gamepad", "Keyboard & mouse", "Left stick moves", "Stick dead zone", "Rumble",
    "DualSense haptics", "Reset all bindings",
};
static const char *const sOnlineLabels[ONLINE_ROW_COUNT] = {"Quick play", "Private match", "King of the Hill",
                                                            "Private hill (by code)", "Replays", "Back"};
static const char *const sPrivateLabels[PRIVATE_COUNT] = {"Create a room", "Join a room",
                                                          "Host directly (no server)", "Join directly by address",
                                                          "", "Back"};

static OverlayContext sContext;
static void (*sApply)(OverlayChange change);
static int sOpen, sDirty = 1, sShown;
static Page sPage;
static int sRow;
enum { CODE_ROOM, CODE_HILL, CODE_ADDRESS };
static int sCodeKind;        /* what the code page asks for: a room's code, a hill's, or an address */
static char sCode[48];
static int sCodeLetter;      /* the character a gamepad is choosing for the next place */
#define ADDRESS_CHARS "0123456789.:"
static SDL_Surface *sCanvas;
static SDL_Renderer *sDraw;
static Uint64 sCountStart;
static int sCount, sFpsShown = -1;
static Uint64 sBackSince;    /* when Back went down, or 0 */
static int sBackDone;        /* the hold did its work: nothing more until Back is let go */
static int sBackShown;       /* the hold's progress in percent, as drawn */
static char sToast[160];
static Uint64 sToastUntil, sToastAt;
static char sBanner[160];
static OnlineState sLastOnline = ONLINE_OFF;
static int sStickY, sStickX; /* -1, 0, 1: the stick's direction, for a step only on a new push */
static int sCol;             /* the controls page's column on a binding row */
static int sScroll;          /* the first line shown of a page too long for the panel */
static Uint64 sCaptureSince; /* when a binding began waiting for its button, or 0 */

/* The game's own menu and hold bar (pc_gameui.h): each stays up GAME_UI_MS after the game last asked. */
#define GAME_UI_MS    250
#define GAME_MENU_MAX 4
static char sGameTitle[32], sGameItems[GAME_MENU_MAX][32], sGameHoldWhat[48];
static int sGameCount, sGameCursor, sGameHold; /* the menu's rows (0: none), its cursor, the hold's percent */
static Uint64 sGameMenuUntil, sGameHoldUntil;

void OverlayInit(const OverlayContext *context, void (*apply)(OverlayChange change))
{
    sContext = *context;
    sApply = apply;
    sCanvas = SDL_CreateSurface(OVERLAY_WIDTH, OVERLAY_HEIGHT, SDL_PIXELFORMAT_ABGR8888);
    sDraw = sCanvas ? SDL_CreateSoftwareRenderer(sCanvas) : NULL;
    sCountStart = SDL_GetTicksNS();
}

void OverlayUpdateContext(const OverlayContext *context)
{
    if (memcmp(context, &sContext, sizeof(sContext)) != 0) {
        sContext = *context;
        sDirty = 1;
    }
}

int OverlayIsOpen(void)
{
    return sOpen;
}

static void Go(Page page)
{
    sPage = page;
    sRow = 0;
    sScroll = 0;
    sCaptureSince = 0;
    sDirty = 1;
}

static void SetOpen(int open)
{
    if (sOpen == open) {
        return;
    }
    sOpen = open;
    sDirty = 1;
    if (open) {
        OnlineState s = OnlineGetState();
        Go(s == ONLINE_WAITING || s == ONLINE_SETUP ? PAGE_WAIT : PAGE_MAIN);
    } else {
        SettingsSave();
    }
}

void OverlayOpen(void)
{
    SetOpen(1);
}

static void Toast(const char *text)
{
    snprintf(sToast, sizeof(sToast), "%s", text);
    sToastAt = SDL_GetTicksNS();
    sToastUntil = sToastAt + (Uint64)TOAST_MS * 1000000ull;
    sDirty = 1;
}

void OverlayToast(const char *text)
{
    char buf[160];
    size_t n = strlen(text);
    if (n > 72) { /* the top-left toast has room for about 72 debug-font characters */
        memcpy(buf, text, 69);
        memcpy(buf + 69, "...", 4);
    } else {
        snprintf(buf, sizeof(buf), "%s", text);
    }
    Toast(buf);
}

void PcGameMenu(const char *title, const char *const *items, int count, int cursor)
{
    int i;
    char old[sizeof(sGameItems)];
    memcpy(old, sGameItems, sizeof(old));
    if (count > GAME_MENU_MAX) {
        count = GAME_MENU_MAX;
    }
    snprintf(sGameTitle, sizeof(sGameTitle), "%s", title);
    for (i = 0; i < count; i++) {
        snprintf(sGameItems[i], sizeof(sGameItems[i]), "%s", items[i]);
    }
    if (!sGameMenuUntil || count != sGameCount || cursor != sGameCursor || memcmp(old, sGameItems, sizeof(old))) {
        sDirty = 1;
    }
    sGameCount = count;
    sGameCursor = cursor;
    sGameMenuUntil = SDL_GetTicksNS() + (Uint64)GAME_UI_MS * 1000000ull;
}

void PcGameHold(int percent, const char *what)
{
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    /* a step of 4 is smooth enough to see, and keeps the picture from being redrawn every frame */
    if (!sGameHoldUntil || percent / 4 != sGameHold / 4 || strcmp(what, sGameHoldWhat) != 0) {
        sDirty = 1;
    }
    snprintf(sGameHoldWhat, sizeof(sGameHoldWhat), "%s", what);
    sGameHold = percent;
    sGameHoldUntil = SDL_GetTicksNS() + (Uint64)GAME_UI_MS * 1000000ull;
}

/* A row for something the player hasn't turned on: neither drawn nor stopped at. */
static int RowHidden(int row)
{
    if (sPage == PAGE_MAIN) {
        return row == MAIN_JUKEBOX && !JukeboxReady();
    }
    if (sPage == PAGE_MODS) {
        return (row == MOD_LAYOUT && !g_settings.bosses) ||
               (row == MOD_PORTRAITS && PcArt("portraits", 6 * 966 * 2) == NULL);
    }
    return 0;
}

/* The previous page; from the waiting page, leaving the queue or room. */
static void Back(void)
{
    switch (sPage) {
    case PAGE_MAIN:
        SetOpen(0);
        break;
    case PAGE_OPTIONS:
        Go(PAGE_MAIN);
        sRow = MAIN_OPTIONS;
        break;
    case PAGE_CONTROLS:
        Go(PAGE_MAIN);
        sRow = MAIN_CONTROLS;
        break;
    case PAGE_MODS:
        Go(PAGE_MAIN);
        sRow = MAIN_MODS;
        break;
    case PAGE_JUKEBOX:
        Go(PAGE_MAIN);
        sRow = MAIN_JUKEBOX;
        break;
    case PAGE_JUKEBOX_TRACKS:
        Go(PAGE_JUKEBOX);
        sRow = JB_TARGET_FIRST +
               (sJukeboxTarget >= JB_TARGET_FIRST_GAMEMODE ? sJukeboxTarget - JB_TARGET_FIRST_GAMEMODE
                                                           : sJukeboxTarget);
        break;
    case PAGE_ONLINE:
        Go(PAGE_MAIN);
        sRow = MAIN_ONLINE;
        break;
    case PAGE_PRIVATE:
        Go(PAGE_ONLINE);
        sRow = ONLINE_ROW_PRIVATE;
        break;
    case PAGE_CODE:
        Go(sCodeKind == CODE_HILL ? PAGE_ONLINE : PAGE_PRIVATE);
        break;
    case PAGE_WAIT:
        OnlineLeave();
        Go(PAGE_ONLINE);
        break;
    case PAGE_REPLAYS:
        Go(PAGE_ONLINE);
        sRow = ONLINE_ROW_REPLAYS;
        break;
    default:
        break;
    }
}

static const int sFpsChoices[] = {0, 30, 60, 90, 120, 150, 180, 240, 300, 360, 480};
#define FPS_CHOICES ((int)(sizeof(sFpsChoices) / sizeof(sFpsChoices[0])))

static int Step(int value, int dir, int lo, int hi)
{
    value += dir;
    return value < lo ? hi : (value > hi ? lo : value);
}

static void ChangeMod(void)
{
    Settings *s = &g_settings;
    switch (sRow) {
    case MOD_BOSSES: s->bosses = !s->bosses; break;
    case MOD_COSTUMES: s->costumes = !s->costumes; break;
    case MOD_ARENAS: s->arenas = !s->arenas; break;
    case MOD_FAST_LOADING: s->fastLoading = !s->fastLoading; break;
    case MOD_LAYOUT: g_charSelectLayout = s->charSelectLayout = !s->charSelectLayout; break;
    case MOD_PORTRAITS: g_customPortraits = s->customPortraits = !s->customPortraits; break;
    }
    sApply(OVERLAY_CHANGE_RULES);
}

static void ChangeOption(int dir)
{
    Settings *s = &g_settings;
    int i;
    switch (sRow) {
    case OPT_FPS:
        if (sContext.online) {
            return;
        }
        for (i = 0; i < FPS_CHOICES && sFpsChoices[i] != s->fps; i++) {
        }
        s->fps = sFpsChoices[Step(i == FPS_CHOICES ? 0 : i, dir ? dir : 1, 0, FPS_CHOICES - 1)];
        sApply(OVERLAY_CHANGE_FPS);
        break;
    case OPT_SCALE:
        if (!sContext.hardware) {
            return;
        }
        s->scale = Step(s->scale, dir ? dir : 1, 1, 8);
        sApply(OVERLAY_CHANGE_SCALE);
        break;
    case OPT_ASPECT:
        if (!sContext.hardware) {
            return;
        }
        s->aspect = Step(s->aspect, dir ? dir : 1, 0, SETTINGS_ASPECT_COUNT - 1);
        break;
    case OPT_RENDERER:
        s->renderer = Step(s->renderer, dir ? dir : 1, 0, SETTINGS_RENDERER_COUNT - 1);
        break;
    case OPT_DOWNSAMPLE:
        if (!sContext.hardware) {
            return;
        }
        s->downsample = Step(s->downsample, dir ? dir : 1, 0, SETTINGS_DOWNSAMPLE_COUNT - 1);
        sApply(OVERLAY_CHANGE_PICTURE);
        break;
    case OPT_CRT:
        if (!sContext.hardware) {
            return;
        }
        s->crt = Step(s->crt, dir ? dir : 1, 0, SETTINGS_CRT_COUNT - 1);
        sApply(OVERLAY_CHANGE_PICTURE);
        break;
    case OPT_CURVATURE:
        if (!sContext.hardware) {
            return;
        }
        s->crtCurvature = !s->crtCurvature;
        sApply(OVERLAY_CHANGE_PICTURE);
        break;
    case OPT_DISPLAY:
        s->fullscreen = !s->fullscreen;
        sApply(OVERLAY_CHANGE_FULLSCREEN);
        break;
    case OPT_VSYNC:
        s->vsync = !s->vsync;
        sApply(OVERLAY_CHANGE_VSYNC);
        break;
    case OPT_VOLUME:
        s->volume += (dir ? dir : 1) * 10;
        s->volume = s->volume < 0 ? 0 : (s->volume > 100 ? 100 : s->volume);
        sApply(OVERLAY_CHANGE_VOLUME);
        break;
    case OPT_COUNTER:
        s->showFps = !s->showFps;
        break;
    case OPT_SKIP_TITLES:
        s->skipTitles = !s->skipTitles; /* for the next start */
        break;
    case OPT_FIX_BUGS:
        s->fixBugs = !s->fixBugs;
        sApply(OVERLAY_CHANGE_RULES);
        break;
    case OPT_EXTRAS:
        s->extras = !s->extras;
        sApply(OVERLAY_CHANGE_RULES);
        break;
    case OPT_BLOOD:
        s->jpBlood = !s->jpBlood;
        sApply(OVERLAY_CHANGE_RULES);
        break;
    case OPT_DELAY:
        s->onlineDelay = Step(s->onlineDelay, dir ? dir : 1, -1, 8); /* the next match on */
        break;
    case OPT_FIRST_TO: {
        static const int choices[] = {0, 1, 2, 3, 5};
        int at = 0;
        while (at < 5 && choices[at] != s->firstTo) {
            at++;
        }
        s->firstTo = choices[Step(at == 5 ? 0 : at, dir ? dir : 1, 0, 4)];
        break;
    }
    case OPT_QUICK_PING: {
        static const int choices[] = {0, 80, 120, 160, 200, 250, 300};
        int n = (int)(sizeof(choices) / sizeof(choices[0])), at = 0;
        while (at < n && choices[at] != s->quickMaxPing) {
            at++;
        }
        s->quickMaxPing = choices[Step(at == n ? 3 : at, dir ? dir : 1, 0, n - 1)];
        break;
    }
    case OPT_BACK:
        if (dir == 0) {
            Back();
        }
        return;
    }
    sDirty = 1;
}

/* Left or right (dir -1 or 1), or confirm (dir 0), on the controls page: on a binding row the arrows move
 * between the columns and confirm waits for the button to bind, or resets the row. */
static void ChangeControl(int dir)
{
    Settings *s = &g_settings;
    if (sRow >= CTL_BIND && sRow < CTL_BACK) {
        if (dir != 0) {
            sCol = sCol + dir < 0 ? 0 : (sCol + dir >= CTL_COLUMNS ? CTL_COLUMNS - 1 : sCol + dir);
        } else if (sCol == SETTINGS_BIND_SLOTS) {
            InputDefaultBindings(sRow - CTL_BIND);
        } else {
            sCaptureSince = SDL_GetTicksNS();
        }
        sDirty = 1;
        return;
    }
    switch (sRow) {
    case CTL_PAD1:
    case CTL_PAD2:
        InputStepPlayerPad(sRow - CTL_PAD1, dir);
        break;
    case CTL_KEYBOARD:
        s->keyboardPlayer = !s->keyboardPlayer;
        break;
    case CTL_ANALOG:
        s->analog = !s->analog;
        break;
    case CTL_DEADZONE:
        s->deadzone = Step(s->deadzone / 10, dir ? dir : 1, 1, 9) * 10;
        break;
    case CTL_RUMBLE:
        s->rumble = Step(s->rumble / 10, dir ? dir : 1, 0, 10) * 10;
        break;
    case CTL_HAPTICS:
        s->haptics = !s->haptics;
        break;
    case CTL_RESET:
        if (dir == 0) {
            InputDefaultBindings(-1);
            Toast("Every binding is back to its default.");
        }
        break;
    case CTL_BACK:
        if (dir == 0) {
            Back();
        }
        return;
    }
    sDirty = 1;
}

/* Left or right (dir -1 or 1), or confirm (dir 0), on the jukebox page: the music settings go through
 * the host (OVERLAY_CHANGE_JUKEBOX, saved with the rest on close); prev/next/pause/rescan act on the
 * host jukebox directly, previewing tracks while the game waits under the menu. */
static int JukeboxBackRow(void)
{
    return JB_TARGET_FIRST + JukeboxTargetCount();
}

static void JukeboxEnterTracks(int target)
{
    sJukeboxTarget = target;
    sJukeboxFilter = 0;
    sJukeboxTrackRows = JukeboxLibraryCount(0);
    sRowCounts[PAGE_JUKEBOX_TRACKS] = sJukeboxTrackRows + 6;
    snprintf(sJukeboxTracksTitle, sizeof(sJukeboxTracksTitle), "%s", JukeboxTargetName(target));
    Go(PAGE_JUKEBOX_TRACKS);
    sRow = 0;
}

static void JukeboxRefreshTracks(void)
{
    int playlists = JukeboxPlaylistCount();
    if (sJukeboxFilter >= playlists) {
        sJukeboxFilter = 0; /* the filtered playlist vanished in a rescan */
    }
    sJukeboxTrackRows = JukeboxLibraryCount(sJukeboxFilter);
    sRowCounts[PAGE_JUKEBOX_TRACKS] = sJukeboxTrackRows + 6;
    if (sRow >= sRowCounts[PAGE_JUKEBOX_TRACKS]) {
        sRow = sRowCounts[PAGE_JUKEBOX_TRACKS] - 1;
    }
}

/* Left or right (dir -1 or 1), or confirm (dir 0), on the jukebox page: the music settings go through
 * the host (OVERLAY_CHANGE_JUKEBOX, saved with the rest on close); prev/next/pause/rescan act on the
 * host jukebox directly. Target rows: confirm/right opens their track list; left cycles the target's
 * assignment state (Folder default -> Custom -> Vanilla -> Mute). */
static void ChangeJukebox(int dir)
{
    Settings *s = &g_settings;
    if (sRow >= JB_TARGET_FIRST) {
        int backRow = JukeboxBackRow();
        if (sRow == backRow) {
            if (dir == 0) {
                Back();
            }
            return;
        }
        if (dir < 0) {
            int target = JukeboxTargetAt(sRow - JB_TARGET_FIRST);
            JukeboxTargetInfo in;
            JukeboxGetTargetInfo(target, &in);
            JukeboxSetTargetState(target, (in.state + 1) % 4);
            sDirty = 1;
        } else {
            JukeboxEnterTracks(JukeboxTargetAt(sRow - JB_TARGET_FIRST));
        }
        return;
    }
    switch (sRow) {
    case JB_ENABLE:
        s->jukeboxEnabled = !s->jukeboxEnabled;
        sApply(OVERLAY_CHANGE_JUKEBOX);
        break;
    case JB_MUTE:
        JukeboxSetMuted(!JukeboxMuted());
        break;
    case JB_VOLUME:
        s->jukeboxVolume += (dir ? dir : 1) * 10;
        s->jukeboxVolume = s->jukeboxVolume < 0 ? 0 : (s->jukeboxVolume > 100 ? 100 : s->jukeboxVolume);
        sApply(OVERLAY_CHANGE_JUKEBOX);
        break;
    case JB_PLAYTHROUGH:
        JukeboxSetPlayThroughNone(!JukeboxPlayThroughNone());
        break;
    case JB_SYSTEM:
        JukeboxSetCustomMode(JukeboxCustomMode() ? JB_SYSTEM_SCREEN : JB_SYSTEM_GAMEMODE);
        sRowCounts[PAGE_JUKEBOX] = JB_TARGET_FIRST + JukeboxTargetCount() + 1;
        if (sRow > JukeboxBackRow()) {
            sRow = JukeboxBackRow();
        }
        break;
    case JB_TRACK:
        if (dir < 0) {
            JukeboxPrev();
        } else if (dir > 0) {
            JukeboxNext();
        } else {
            JukeboxTogglePause();
        }
        break;
    case JB_PREV:
        JukeboxPrev();
        break;
    case JB_NEXT:
        JukeboxNext();
        break;
    case JB_PLAYPAUSE:
        JukeboxTogglePause();
        break;
    case JB_RESCAN:
        if (dir == 0) {
            JukeboxRescan();
            Toast("Rescanning the music folders...");
        }
        break;
    }
    sDirty = 1;
}

/* Left or right (dir -1 or 1), or confirm (dir 0), on a target's track list: row 0 cycles the
 * playlist filter, track rows toggle their checkbox, then Order/Repeat/Assignment/Back. */
static void ChangeJukeboxTracks(int dir)
{
    int orderRow = 1 + sJukeboxTrackRows;
    int repeatRow = orderRow + 1;
    int stateRow = repeatRow + 1;
    int restartRow = stateRow + 1;
    int backRow = restartRow + 1;
    JukeboxTargetInfo in;
    if (sRow == 0) {
        int n = JukeboxPlaylistCount();
        int d = dir == 0 ? 1 : dir;
        if (n > 0) {
            sJukeboxFilter = ((sJukeboxFilter + d) % n + n) % n;
        }
        JukeboxRefreshTracks();
    } else if (sRow <= sJukeboxTrackRows) {
        const char *id = JukeboxLibraryTrack(sJukeboxFilter, sRow - 1);
        if (id[0]) {
            JukeboxToggleTrack(sJukeboxTarget, id);
        }
    } else if (sRow == orderRow) {
        JukeboxGetTargetInfo(sJukeboxTarget, &in);
        JukeboxSetTargetOrder(sJukeboxTarget,
                              in.order == JB_ORDER_SHUFFLE ? JB_ORDER_SEQUENTIAL : JB_ORDER_SHUFFLE);
    } else if (sRow == repeatRow) {
        int r;
        JukeboxGetTargetInfo(sJukeboxTarget, &in);
        r = in.repeat + (dir < 0 ? 2 : 1);
        JukeboxSetTargetRepeat(sJukeboxTarget, r % 3);
    } else if (sRow == stateRow) {
        JukeboxGetTargetInfo(sJukeboxTarget, &in);
        JukeboxSetTargetState(sJukeboxTarget, (in.state + (dir < 0 ? 3 : 1)) % 4);
    } else if (sRow == restartRow) {
        JukeboxGetTargetInfo(sJukeboxTarget, &in);
        JukeboxSetTargetRestart(sJukeboxTarget,
                                 in.restart == JB_RESTART_RESTART ? JB_RESTART_RESUME : JB_RESTART_RESTART);
    } else if (sRow == backRow) {
        if (dir == 0) {
            Back();
            return;
        }
    }
    sDirty = 1;
}

/* The binding being waited for takes an event: a gamepad's for a gamepad column, else a key or a click.
 * Escape gives up; Delete clears it. */
static int Capture(const SDL_Event *e)
{
    int *slot = &g_settings.binds[sRow - CTL_BIND][sCol];
    int pad = sCol < INPUT_PAD_SLOTS, binding;
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat &&
        (e->key.scancode == SDL_SCANCODE_ESCAPE || e->key.scancode == SDL_SCANCODE_F1 ||
         e->key.scancode == SDL_SCANCODE_DELETE)) {
        if (e->key.scancode == SDL_SCANCODE_DELETE) {
            *slot = 0;
        }
        sCaptureSince = 0;
        sDirty = 1;
        return 1;
    }
    if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && SDL_GetTicksNS() - sCaptureSince < 250000000ull) {
        return 1; /* the stick that chose the cell, still on its way back */
    }
    binding = InputBindingFromEvent(e, pad);
    if (binding) {
        *slot = binding;
        sCaptureSince = 0;
        sDirty = 1;
        return 1;
    }
    /* everything else waits, the other kind of device's buttons too */
    return e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP || e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
           e->type == SDL_EVENT_GAMEPAD_BUTTON_UP || e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION ||
           e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP;
}

static void ClearBinding(void)
{
    if (sPage == PAGE_CONTROLS && sRow >= CTL_BIND && sRow < CTL_BACK && sCol < SETTINGS_BIND_SLOTS) {
        g_settings.binds[sRow - CTL_BIND][sCol] = 0;
        sDirty = 1;
    }
}

static int CodeLength(void)
{
    return sCodeKind == CODE_ADDRESS ? (int)sizeof(sCode) - 1 : 6;
}

/* The character a gamepad's up and down are on. */
static char ChosenChar(void)
{
    return sCodeKind == CODE_ADDRESS ? ADDRESS_CHARS[sCodeLetter % (int)strlen(ADDRESS_CHARS)]
                                     : (char)('A' + sCodeLetter % 26);
}

static void CodeLetter(char c)
{
    size_t n = strlen(sCode);
    if ((int)n < CodeLength()) {
        sCode[n] = c;
        sCode[n + 1] = 0;
        sDirty = 1;
    }
}

static void CodeDelete(void)
{
    size_t n = strlen(sCode);
    if (n > 0) {
        sCode[n - 1] = 0;
        sDirty = 1;
    }
}

static void CodeSubmit(void)
{
    if (sCodeKind == CODE_ADDRESS) {
        if (!sCode[0]) {
            Toast("Type the host's address, as 203.0.113.5 or 203.0.113.5:7778.");
            return;
        }
        OnlineJoinDirect(sCode);
        Go(PAGE_WAIT);
        return;
    }
    if (strlen(sCode) != 6) {
        Toast("A code has six letters.");
        return;
    }
    if (sCodeKind == CODE_HILL) {
        OnlineKingOfTheHill(sCode);
    } else {
        OnlineJoinRoom(sCode);
    }
    Go(PAGE_WAIT);
}

static void AskCode(int kind)
{
    sCodeKind = kind;
    sCode[0] = 0;
    sCodeLetter = 0;
    Go(PAGE_CODE);
}

/* Left or right (dir -1 or 1) on the current row, or confirm (dir 0). */
static void Change(int dir)
{
    switch (sPage) {
    case PAGE_MAIN:
        if (dir != 0) {
            return;
        }
        switch (sRow) {
        case MAIN_RESUME: SetOpen(0); break;
        case MAIN_ONLINE:
            if (!g_settings.offline) {
                OnlineConnect();
            }
            Go(PAGE_ONLINE);
            break;
        case MAIN_OPTIONS: Go(PAGE_OPTIONS); break;
        case MAIN_CONTROLS: Go(PAGE_CONTROLS); sCol = 0; break;
        case MAIN_MODS: Go(PAGE_MODS); break;
        case MAIN_JUKEBOX:
            sRowCounts[PAGE_JUKEBOX] = JB_TARGET_FIRST + JukeboxTargetCount() + 1;
            Go(PAGE_JUKEBOX);
            break;
        case MAIN_QUIT: SettingsSave(); sApply(OVERLAY_CHANGE_QUIT); break;
        }
        break;
    case PAGE_OPTIONS:
        ChangeOption(dir);
        break;
    case PAGE_MODS:
        if (sRow == MOD_BACK) {
            if (dir == 0) {
                Back();
            }
        } else {
            ChangeMod();
        }
        break;
    case PAGE_CONTROLS:
        ChangeControl(dir);
        break;
    case PAGE_JUKEBOX:
        ChangeJukebox(dir);
        break;
    case PAGE_JUKEBOX_TRACKS:
        ChangeJukeboxTracks(dir);
        break;
    case PAGE_ONLINE:
        if (dir != 0) {
            return;
        }
        if (sRow == ONLINE_ROW_BACK) {
            Back();
            return;
        }
        if (sRow == ONLINE_ROW_PRIVATE) {
            Go(PAGE_PRIVATE); /* player to player needs no server */
            return;
        }
        if (sRow == ONLINE_ROW_REPLAYS) {
            sReplayCount = OnlineListReplays(sReplays, REPLAYS_SHOWN); /* no server needed either */
            sRowCounts[PAGE_REPLAYS] = sReplayCount + 1;
            Go(PAGE_REPLAYS);
            return;
        }
        if (g_settings.offline) {
            Toast("Offline mode: only Private Match's direct matches work.");
            return;
        }
        if (OnlineGetState() == ONLINE_OFF) {
            OnlineConnect();
            Toast("Connecting to the server...");
            return;
        }
        if (OnlineGetState() != ONLINE_IDLE) {
            Toast("Still connecting: a moment.");
            return;
        }
        switch (sRow) {
        case ONLINE_ROW_QUICK: OnlineQuickPlay(); Go(PAGE_WAIT); break;
        case ONLINE_ROW_PRIVATE: Go(PAGE_PRIVATE); break;
        case ONLINE_ROW_HILL: OnlineKingOfTheHill(""); Go(PAGE_WAIT); break;
        case ONLINE_ROW_PRIVATE_HILL:
            AskCode(CODE_HILL);
            break;
        }
        break;
    case PAGE_PRIVATE:
        if (sRow == PRIVATE_SET) {
            static const int sets[] = {0, 1, 2, 3, 5};
            int at = 0;
            while (at < 5 && sets[at] != g_settings.firstTo) {
                at++;
            }
            g_settings.firstTo = sets[Step(at == 5 ? 0 : at, dir ? dir : 1, 0, 4)];
            sDirty = 1;
            return;
        }
        if (dir != 0) {
            return;
        }
        if ((sRow == PRIVATE_CREATE || sRow == PRIVATE_JOIN) && g_settings.offline) {
            Toast("Offline mode: rooms need the server. Host or join directly instead.");
            return;
        }
        if ((sRow == PRIVATE_CREATE || sRow == PRIVATE_JOIN) && OnlineGetState() != ONLINE_IDLE) {
            OnlineConnect();
            Toast(OnlineGetState() == ONLINE_OFF ? "That needs the server, which can't be reached."
                                                 : "Connecting to the server: a moment.");
            return;
        }
        switch (sRow) {
        case PRIVATE_CREATE: OnlineCreateRoom(); Go(PAGE_WAIT); break;
        case PRIVATE_JOIN: AskCode(CODE_ROOM); break;
        case PRIVATE_HOST_DIRECT: OnlineHostDirect(); Go(PAGE_WAIT); break;
        case PRIVATE_JOIN_DIRECT: AskCode(CODE_ADDRESS); break;
        case PRIVATE_BACK: Back(); break;
        }
        break;
    case PAGE_CODE:
        if (sRow == CODE_ENTRY) {
            if (dir < 0) {
                CodeDelete();
            } else if (dir > 0) {
                CodeLetter(ChosenChar());
            } else {
                CodeSubmit();
            }
        } else if (dir == 0) {
            if (sRow == CODE_GO) {
                CodeSubmit();
            } else {
                Back();
            }
        }
        break;
    case PAGE_WAIT:
        if (sRow == WAIT_WATCH) {
            if (g_settings.watch) {
                OnlineStopWatching();
            } else {
                g_settings.watch = 1;
            }
            sDirty = 1;
        } else if (dir == 0) {
            Back();
        }
        break;
    case PAGE_REPLAYS:
        if (dir != 0) {
            return;
        }
        if (sRow >= sReplayCount) {
            Back();
        } else if (OnlinePlayReplay(sReplays[sRow])) {
            SetOpen(0);
        }
        break;
    default:
        break;
    }
}

static void Move(int dir)
{
    if (sPage == PAGE_CODE && sRow == CODE_ENTRY && dir != 0 && (int)strlen(sCode) < CodeLength()) {
        /* up and down choose the character a gamepad adds with right; down from the last leaves the row */
        int last = sCodeKind == CODE_ADDRESS ? (int)strlen(ADDRESS_CHARS) - 1 : 25;
        if (dir > 0 && sCodeLetter == last) {
            sRow = CODE_GO;
        } else {
            sCodeLetter = Step(sCodeLetter, dir, 0, last);
        }
        sDirty = 1;
        return;
    }
    do {
        sRow = Step(sRow, dir, 0, sRowCounts[sPage] - 1);
    } while (RowHidden(sRow));
    sDirty = 1;
}

static void BackDown(void)
{
    if (!sBackSince) {
        sBackSince = SDL_GetTicksNS();
        sBackDone = 0;
    }
}

static void BackUp(void)
{
    sBackSince = 0;
    sBackDone = 0;
    if (sBackShown) {
        sBackShown = 0;
        sDirty = 1;
    }
}

int OverlayHandleEvent(const SDL_Event *e)
{
    /* The menu's gamepad combination (L3 and R3 by default) opens and closes it, as F1 does. */
    int combo = InputMenuCombo(e);
    if (sOpen && sCaptureSince && Capture(e)) {
        return 1;
    }
    if (combo) {
        SetOpen(!sOpen);
        return 1;
    }
    if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) {
        SDL_Scancode key = e->key.scancode;
        int down = e->type == SDL_EVENT_KEY_DOWN;
        /* Back is held to go back; with the menu shut the game still has the key (its select button). */
        if (key == SDL_SCANCODE_BACKSPACE) {
            if (down && !e->key.repeat) {
                BackDown();
                if (sOpen && sPage == PAGE_CODE && sRow == CODE_ENTRY) {
                    CodeDelete();
                }
            } else if (!down) {
                BackUp();
            }
            return sOpen;
        }
        if (!down) {
            return sOpen;
        }
        if (key == SDL_SCANCODE_F1 || key == SDL_SCANCODE_ESCAPE) {
            if (!e->key.repeat) {
                SetOpen(!sOpen);
            }
            return 1;
        }
        if (!sOpen) {
            return 0;
        }
        if (sPage == PAGE_CODE && sRow == CODE_ENTRY) {
            char c = 0;
            if (key >= SDL_SCANCODE_A && key <= SDL_SCANCODE_Z) {
                c = (char)((sCodeKind == CODE_ADDRESS ? 'a' : 'A') + (key - SDL_SCANCODE_A));
            } else if (sCodeKind == CODE_ADDRESS) {
                if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_9) {
                    c = (char)('1' + (key - SDL_SCANCODE_1));
                } else if (key == SDL_SCANCODE_0) {
                    c = '0';
                } else if (key >= SDL_SCANCODE_KP_1 && key <= SDL_SCANCODE_KP_9) {
                    c = (char)('1' + (key - SDL_SCANCODE_KP_1));
                } else if (key == SDL_SCANCODE_KP_0) {
                    c = '0';
                } else if (key == SDL_SCANCODE_PERIOD || key == SDL_SCANCODE_KP_PERIOD) {
                    c = '.';
                } else if (key == SDL_SCANCODE_SEMICOLON) {
                    c = ':';
                } else if (key == SDL_SCANCODE_MINUS) {
                    c = '-';
                }
            }
            if (c) {
                CodeLetter(c);
                return 1;
            }
        }
        switch (key) {
        case SDL_SCANCODE_UP: Move(-1); break;
        case SDL_SCANCODE_DOWN: Move(1); break;
        case SDL_SCANCODE_LEFT: Change(-1); break;
        case SDL_SCANCODE_RIGHT: Change(1); break;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SPACE:
        case SDL_SCANCODE_X: Change(0); break;
        case SDL_SCANCODE_C:
            if (sPage != PAGE_WAIT) {
                Back();
            }
            break;
        case SDL_SCANCODE_DELETE: ClearBinding(); break;
        default: break;
        }
        return 1;
    }
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        int down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
            if (down) {
                BackDown();
            } else {
                BackUp();
            }
            return sOpen;
        }
        if (!down) {
            return sOpen;
        }
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
            SetOpen(!sOpen);
            return 1;
        }
        if (!sOpen) {
            return 0;
        }
        switch (e->gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: Move(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: Move(1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: Change(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: Change(1); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: Change(0); break;
        case SDL_GAMEPAD_BUTTON_EAST:
            if (sPage != PAGE_WAIT) {
                Back();
            }
            break;
        case SDL_GAMEPAD_BUTTON_NORTH: ClearBinding(); break;
        case SDL_GAMEPAD_BUTTON_START: SetOpen(0); break;
        default: break;
        }
        return 1;
    }
    if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && sOpen) {
        /* The left stick works the menus too: a push past the middle is one step. */
        int v = e->gaxis.value;
        if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            int dir = v < -STICK_ON ? -1 : (v > STICK_ON ? 1 : (v > -STICK_OFF && v < STICK_OFF ? 0 : sStickY));
            if (dir != sStickY && dir != 0) {
                Move(dir);
            }
            sStickY = dir;
            return 1;
        }
        if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            int dir = v < -STICK_ON ? -1 : (v > STICK_ON ? 1 : (v > -STICK_OFF && v < STICK_OFF ? 0 : sStickX));
            if (dir != sStickX && dir != 0) {
                Change(dir);
            }
            sStickX = dir;
            return 1;
        }
    }
    return 0;
}

void OverlayFramePresented(void)
{
    Uint64 now = SDL_GetTicksNS();
    sCount++;
    if (now - sCountStart >= 1000000000ull) {
        int fps = (int)((Uint64)sCount * 1000000000ull / (now - sCountStart));
        sCount = 0;
        sCountStart = now;
        if (SDL_getenv("DOJO_LOG_FPS")) {
            fprintf(stderr, "fps %d\n", fps); /* the frame counter, for a test that can't see it */
        }
        if (fps != sFpsShown) {
            sFpsShown = fps;
            if (g_settings.showFps) {
                sDirty = 1;
            }
        }
    }
}

static void JukeboxValue(int row, char *out, size_t size)
{
    const Settings *s = &g_settings;
    JukeboxStatus st;
    out[0] = 0;
    if (row >= JB_TARGET_FIRST) {
        int backRow = JB_TARGET_FIRST + JukeboxTargetCount();
        JukeboxTargetInfo in;
        if (row == backRow) {
            return;
        }
        JukeboxGetTargetInfo(JukeboxTargetAt(row - JB_TARGET_FIRST), &in);
        switch (in.state) {
        case JB_STATE_VANILLA:
            snprintf(out, size, "Vanilla");
            break;
        case JB_STATE_MUTE:
            snprintf(out, size, "Muted");
            break;
        case JB_STATE_CUSTOM:
            snprintf(out, size, "%d/%d tracks, %s, %s", in.found, in.assigned,
                     in.order == JB_ORDER_SHUFFLE ? "Shuffle" : "Sequential",
                     in.repeat == JB_REPEAT_ALL ? "Repeat All"
                     : in.repeat == JB_REPEAT_THROUGH ? "Play Through"
                                                      : "Repeat One");
            break;
        default:
            snprintf(out, size, "Folder default");
            break;
        }
        return;
    }
    switch (row) {
    case JB_ENABLE:
        snprintf(out, size, "%s", s->jukeboxEnabled ? "Custom" : "Vanilla");
        break;
    case JB_MUTE:
        snprintf(out, size, "%s", JukeboxMuted() ? "On" : "Off");
        break;
    case JB_VOLUME:
        snprintf(out, size, "%d%%", s->jukeboxVolume);
        break;
    case JB_SYSTEM:
        snprintf(out, size, "%s", JukeboxCustomMode() ? "Per game mode" : "Per screen/stage");
        break;
    case JB_PLAYTHROUGH:
        snprintf(out, size, "%s", JukeboxPlayThroughNone() ? "On" : "Off");
        break;
    case JB_TRACK:
        JukeboxGetStatus(&st);
        if (st.track[0]) {
            snprintf(out, size, "%s: %s (%d/%d)%s", st.context, st.track, st.index, st.count,
                     st.paused ? " (muted)" : "");
        } else {
            snprintf(out, size, "%s: no custom tracks", st.context);
        }
        break;
    case JB_PLAYPAUSE:
        JukeboxGetStatus(&st);
        snprintf(out, size, "%s", st.paused ? "Muted" : (st.playing ? "Playing" : "Stopped"));
        break;
    default:
        break;
    }
}

static void JukeboxTracksValue(int row, char *out, size_t size)
{
    int orderRow = 1 + sJukeboxTrackRows;
    int repeatRow = orderRow + 1;
    int stateRow = repeatRow + 1;
    int restartRow = stateRow + 1;
    JukeboxTargetInfo in;
    out[0] = 0;
    if (row == 0) {
        snprintf(out, size, "%s", JukeboxPlaylistName(sJukeboxFilter));
        return;
    }
    if (row == orderRow || row == repeatRow || row == stateRow || row == restartRow) {
        static const char *const repeatNames[3] = {"Repeat One", "Repeat All", "Play Through"};
        static const char *const stateNames[4] = {"Folder default", "Custom", "Vanilla", "Mute"};
        JukeboxGetTargetInfo(sJukeboxTarget, &in);
        if (row == orderRow) {
            snprintf(out, size, "%s", in.order == JB_ORDER_SHUFFLE ? "Shuffle" : "Sequential");
        } else if (row == repeatRow) {
            snprintf(out, size, "%s", repeatNames[in.repeat]);
        } else if (row == restartRow) {
            snprintf(out, size, "%s", in.restart == JB_RESTART_RESTART ? "Restart track" : "Resume");
        } else {
            snprintf(out, size, "%s", stateNames[in.state]);
        }
    }
}

/* Each of the first four, online, holds only where both players have it on, and never in quick play. */
static void ModValue(int row, char *out, size_t size)
{
    const Settings *s = &g_settings;
    out[0] = 0;
    switch (row) {
    case MOD_BOSSES:
        snprintf(out, size, "%s", s->bosses ? "On: Katze and five more in VS" : "Off");
        break;
    case MOD_LAYOUT:
        snprintf(out, size, "%s", s->charSelectLayout ? "All twelve icons smaller" : "Small icons for the bosses");
        break;
    case MOD_COSTUMES:
        snprintf(out, size, "%s", s->costumes ? "On: Square changes the costume" : "Off");
        break;
    case MOD_ARENAS:
        snprintf(out, size, "%s", s->arenas ? "On: a second page in VS" : "Off");
        break;
    case MOD_FAST_LOADING:
        snprintf(out, size, "%s", s->fastLoading ? "On" : "Off: the console's speed");
        break;
    case MOD_PORTRAITS:
        snprintf(out, size, "%s", s->customPortraits ? "On: from the art folder" : "Off");
        break;
    }
}

static void OptionValue(int row, char *out, size_t size)
{
    const Settings *s = &g_settings;
    switch (row) {
    case OPT_FPS:
        if (sContext.online) {
            snprintf(out, size, "%d (set by the online match)", sContext.ticksPerFrame * 30);
        } else if (s->fps == 0) {
            snprintf(out, size, "Auto (%d Hz display: %d)", sContext.displayHz, sContext.ticksPerFrame * 30);
        } else {
            snprintf(out, size, "%d", s->fps);
        }
        break;
    case OPT_SCALE:
        if (!sContext.hardware) {
            snprintf(out, size, "1x (software renderer)");
        } else {
            snprintf(out, size, "%dx (%d lines)", s->scale, s->scale * 240);
        }
        break;
    case OPT_ASPECT:
        if (!sContext.hardware) {
            snprintf(out, size, "4:3 (widescreen needs a GPU renderer)");
        } else if (s->aspect == SETTINGS_ASPECT_AUTO && sContext.displayW > 0) {
            snprintf(out, size, "Auto (%dx%d display)%s", sContext.displayW, sContext.displayH,
                     s->aspect != sContext.runningAspect ? "  (on restart)" : "");
        } else {
            snprintf(out, size, "%s%s",
                     s->aspect == SETTINGS_ASPECT_AUTO ? "Auto (the display's)" : SETTINGS_ASPECTS[s->aspect],
                     s->aspect != sContext.runningAspect ? "  (on restart)" : "");
        }
        break;
    case OPT_RENDERER: {
        static const char *const names[SETTINGS_RENDERER_COUNT] = {"Auto", "Vulkan", "OpenGL", "Software"};
        if (sContext.rendererFailed && s->renderer == sContext.rendererStarted) {
            /* The renderer asked for cannot be had here: the picture is drawn on the CPU */
            snprintf(out, size, "%s not available here: software in use", names[sContext.rendererStarted]);
        } else if (s->renderer == SETTINGS_RENDERER_AUTO) {
            snprintf(out, size, "Auto (%s)", names[sContext.rendererRunning]);
        } else if (s->renderer != sContext.rendererRunning) {
            snprintf(out, size, "%s  (on restart)", names[s->renderer]);
        } else {
            snprintf(out, size, "%s", names[s->renderer]);
        }
        break;
    }
    case OPT_DOWNSAMPLE: {
        static const char *const names[SETTINGS_DOWNSAMPLE_COUNT] = {
            "Off (bilinear)", "Smooth (supersampled to the window)", "Native (the console's pixels, smoothed)"};
        snprintf(out, size, "%s", !sContext.hardware ? "Off (software renderer)"
                                  : s->crt ? "From the console's pixels (the CRT's)" : names[s->downsample]);
        break;
    }
    case OPT_CRT: {
        static const char *const names[SETTINGS_CRT_COUNT] = {"Off", "Scanlines", "Aperture grille",
                                                               "Shadow mask"};
        snprintf(out, size, "%s", !sContext.hardware ? "Off (software renderer)" : names[s->crt]);
        break;
    }
    case OPT_CURVATURE:
        snprintf(out, size, "%s%s", s->crtCurvature ? "Curved" : "Flat",
                 sContext.hardware && !s->crt ? "  (with a CRT look)" : "");
        break;
    case OPT_DISPLAY:
        snprintf(out, size, "%s", s->fullscreen ? "Full screen" : "Window");
        break;
    case OPT_VSYNC:
        snprintf(out, size, "%s", s->vsync ? "On" : "Off");
        break;
    case OPT_VOLUME:
        snprintf(out, size, "%d%%", s->volume);
        break;
    case OPT_COUNTER:
        snprintf(out, size, "%s", s->showFps ? "On" : "Off");
        break;
    case OPT_SKIP_TITLES:
        snprintf(out, size, "%s", s->skipTitles ? "Straight to the main menu" : "Logo and opening");
        break;
    /* The rules: online, each holds when both players have it on (from the next match). */
    case OPT_FIX_BUGS:
        snprintf(out, size, "%s", s->fixBugs ? "Fixed (online: if both have it)" : "As released");
        break;
    case OPT_EXTRAS:
        snprintf(out, size, "%s", s->extras ? "On: a hidden stage, two-player Continue (online: if both)" : "Off");
        break;
    case OPT_BLOOD:
        snprintf(out, size, "%s", s->jpBlood ? "Amber, as in Japan (online: if both)" : "Red, as in the USA");
        break;
    case OPT_FIRST_TO:
        if (s->firstTo) {
            snprintf(out, size, "First to %d (when you host a private match)", s->firstTo);
        } else {
            snprintf(out, size, "No end (when you host; quick play: best of 3)");
        }
        break;
    case OPT_QUICK_PING:
        if (s->quickMaxPing) {
            snprintf(out, size, "Up to %d ms (anyone after 30 s)", s->quickMaxPing);
        } else {
            snprintf(out, size, "Anyone (no filter)");
        }
        break;
    case OPT_DELAY:
        if (s->onlineDelay < 0) {
            snprintf(out, size, "Auto (the least the connection allows)");
        } else {
            snprintf(out, size, "%d field%s (%d ms)", s->onlineDelay, s->onlineDelay == 1 ? "" : "s",
                     (s->onlineDelay * 1001 + 30) / 60);
        }
        break;
    default:
        out[0] = 0;
        break;
    }
}

static void ControlValue(int row, char *out, size_t size)
{
    const Settings *s = &g_settings;
    switch (row) {
    case CTL_PAD1:
    case CTL_PAD2:
        InputDescribePlayerPad(row - CTL_PAD1, out, size);
        break;
    case CTL_KEYBOARD:
        snprintf(out, size, "Player %d", s->keyboardPlayer + 1);
        break;
    case CTL_ANALOG:
        snprintf(out, size, "%s", s->analog ? "On (as the d-pad)" : "Off");
        break;
    case CTL_DEADZONE:
        snprintf(out, size, "%d%%", s->deadzone);
        break;
    case CTL_RUMBLE:
        snprintf(out, size, s->rumble ? "%d%%" : "Off", s->rumble);
        break;
    case CTL_HAPTICS:
        snprintf(out, size, "%s", !s->haptics      ? "Off (motor rumble)"
                                  : InputHapticsActive() ? "On (in use)"
                                                         : "On (a DualSense on a USB cable)");
        break;
    default:
        out[0] = 0;
        break;
    }
}

static void Fill(float x, float y, float w, float h, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    SDL_FRect rect = {x, y, w, h};
    SDL_SetRenderDrawColor(sDraw, r, g, b, a);
    SDL_RenderFillRect(sDraw, &rect);
}

/* Non-ASCII overlay text (track names) via a system TTF: SDL's debug font is ASCII-only, so UTF-8
 * titles showed as boxes. Fonts are picked by coverage, not mere existence: the primary must cover
 * Cyrillic including Ukrainian (Io, Ie, I, Yi, Ghe), the secondary adds CJK. DOJO_FONT / DOJO_FONT_CJK
 * override the search paths (for Linux/Wine, where Segoe UI/Yu Gothic may not exist). With no font
 * anywhere, callers fall back to the debug font. Glyph textures are cached with a hard bound. */
#define OVERLAY_FONT_PX 32
#define OVERLAY_FONT_BOOST 1.45f /* match the debug font's full-cell glyph proportions (TTF at same em is smaller) */
#define OVERLAY_GLYPH_CACHE 1024

typedef struct OverlayFont {
    stbtt_fontinfo info;
    unsigned char *data; /* kept alive for the font's lifetime */
    float scale;         /* mapping scale for OVERLAY_FONT_PX */
    int ascent;          /* scaled px above baseline (unscaled metric * scale) */
    int ascent8;          /* ascent at the 8px pixel size (pixel-mode glyphs) */
} OverlayFont;

typedef struct OverlayGlyph {
    Uint32 cp;
    int font; /* 0 primary, 1 CJK */
    unsigned char *bitmap; /* RAM alpha bitmap, drawn as fill rects (no SDL textures mid-frame) */
    int w, h, x0, y0;
    float adv; /* at OVERLAY_FONT_PX (TTF mode) */
    int pixel; /* 1: rasterized at 16px in the debug font's pixel style, fixed 8px advance */
    int pixel8; /* 1: native 8px pixel-font glyph (Press Start 2P), drawn 1:1 unscaled */
} OverlayGlyph;

static OverlayFont sOverlayFonts[2];
static OverlayFont sPixelCyr, sPixelCjk; /* bundled pixel fonts from src/fonts (Press Start 2P, DotGothic16; OFL) */
static int sOverlayFontsTried, sOverlayFontsLoaded;
static OverlayGlyph sOverlayGlyphs[OVERLAY_GLYPH_CACHE];
static int sOverlayGlyphCount;

static const char *const sOverlayFontPrimary[][2] = {
    {NULL, "C:/Windows/Fonts/consola.ttf"}, /* monospace first: matches the debug font's layout widths */
    {NULL, "C:/Windows/Fonts/cour.ttf"},
    {NULL, "C:/Windows/Fonts/segoeui.ttf"},
    {NULL, "C:/Windows/Fonts/arial.ttf"},
    {NULL, "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"},
    {NULL, "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"},
    {NULL, "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf"},
    {NULL, NULL},
};
static const char *const sOverlayFontCjk[][2] = {
    {NULL, "C:/Windows/Fonts/YuGothM.ttc"},
    {NULL, "C:/Windows/Fonts/msgothic.ttc"},
    {NULL, "C:/Windows/Fonts/meiryo.ttc"},
    {NULL, "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"},
    {NULL, "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc"},
    {NULL, NULL},
};

static int OverlayFontLoad(OverlayFont *font, const char *path)
{
    FILE *f;
    long size;
    int offset;

    if (path == NULL) {
        return 0;
    }
    f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        return 0;
    }
    font->data = (unsigned char *)malloc((size_t)size);
    if (font->data == NULL || fread(font->data, 1, (size_t)size, f) != (size_t)size) {
        free(font->data);
        font->data = NULL;
        fclose(f);
        return 0;
    }
    fclose(f);
    offset = stbtt_GetFontOffsetForIndex(font->data, 0);
    if (!stbtt_InitFont(&font->info, font->data, offset)) {
        free(font->data);
        font->data = NULL;
        return 0;
    }
    font->scale = stbtt_ScaleForMappingEmToPixels(&font->info, OVERLAY_FONT_PX);
    {
        int ascent, descent, lineGap;
        float scale8;
        stbtt_GetFontVMetrics(&font->info, &ascent, &descent, &lineGap);
        font->ascent = (int)((float)ascent * font->scale);
        scale8 = stbtt_ScaleForMappingEmToPixels(&font->info, 8);
        font->ascent8 = (int)((float)ascent * scale8);
    }
    return 1;
}

static int OverlayFontHas(OverlayFont *font, Uint32 cp)
{
    return font->data != NULL && stbtt_FindGlyphIndex(&font->info, (int)cp) != 0;
}

/* Load a bundled pixel font: env override, then src/fonts beside the exe
 * (exe in build/: ../src/fonts; exe at the root: src/fonts). Returns 1 if loaded. */
static int OverlayLoadPixelFont(OverlayFont *font, const char *envName, const char *fileName)
{
    const char *env = SDL_getenv(envName);
    const char *base;
    char path[1024];

    if (env != NULL && env[0] != 0 && OverlayFontLoad(font, env)) {
        return 1;
    }
    base = SDL_GetBasePath();
    if (base == NULL) {
        return 0;
    }
    if (snprintf(path, sizeof(path), "%ssrc/fonts/%s", base, fileName) > 0 &&
        OverlayFontLoad(font, path)) {
        return 1;
    }
    if (snprintf(path, sizeof(path), "%s../src/fonts/%s", base, fileName) > 0) {
        return OverlayFontLoad(font, path);
    }
    return 0;
}

static void OverlayFontsEnsure(void)
{
    const char *env;
    int i;
    OverlayFont *primary, *cjk;

    if (sOverlayFontsTried) {
        return;
    }
    sOverlayFontsTried = 1;
    primary = &sOverlayFonts[0];
    cjk = &sOverlayFonts[1];
    env = SDL_getenv("DOJO_FONT");
    if (env != NULL && OverlayFontLoad(primary, env)) {
        sOverlayFontsLoaded++;
    } else {
        OverlayFont held;
        int haveHeld = 0;
        memset(&held, 0, sizeof(held));
        for (i = 0; sOverlayFontPrimary[i][1] != NULL; i++) {
            OverlayFont cand;
            memset(&cand, 0, sizeof(cand));
            if (!OverlayFontLoad(&cand, sOverlayFontPrimary[i][1])) {
                continue;
            }
            /* Ukrainian-complete Cyrillic wins over a merely loadable font. */
            if (OverlayFontHas(&cand, 0x0401) && OverlayFontHas(&cand, 0x0406) &&
                OverlayFontHas(&cand, 0x0456) && OverlayFontHas(&cand, 0x0492)) {
                if (haveHeld) {
                    free(held.data);
                }
                *primary = cand;
                haveHeld = 0;
                break;
            }
            if (!haveHeld) {
                held = cand;
                haveHeld = 1;
            } else {
                free(cand.data);
                cand.data = NULL;
            }
        }
        if (primary->data == NULL && haveHeld) {
            *primary = held;
        }
        if (primary->data != NULL) {
            sOverlayFontsLoaded++;
        }
    }
    env = SDL_getenv("DOJO_FONT_CJK");
    if (env != NULL && OverlayFontLoad(cjk, env)) {
        sOverlayFontsLoaded++;
    } else {
        for (i = 0; sOverlayFontCjk[i][1] != NULL; i++) {
            if (OverlayFontLoad(cjk, sOverlayFontCjk[i][1])) {
                sOverlayFontsLoaded++;
                break;
            }
        }
    }
    if (OverlayLoadPixelFont(&sPixelCyr, "DOJO_FONT_PIXEL_CYR", "PressStart2P-Regular.ttf")) {
        sOverlayFontsLoaded++;
    }
    if (OverlayLoadPixelFont(&sPixelCjk, "DOJO_FONT_PIXEL_CJK", "DotGothic16-Regular.ttf")) {
        sOverlayFontsLoaded++;
    }
}

static int OverlayTextIsAscii(const char *text)
{
    while (*text != 0) {
        if ((unsigned char)*text >= 128) {
            return 0;
        }
        text++;
    }
    return 1;
}

static int OverlayDecodeUtf8(const char *text, Uint32 *out, int max)
{
    int n = 0;
    const unsigned char *p = (const unsigned char *)text;

    while (*p != 0 && n < max) {
        Uint32 cp;
        int extra, i;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            cp = ((*p & 0x1f) << 6) | (p[1] & 0x3f);
            p += 2;
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            cp = ((*p & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f);
            p += 3;
        } else if ((*p & 0xf8) == 0xf0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80 &&
                   (p[3] & 0xc0) == 0x80) {
            cp = ((*p & 0x07) << 18) | ((p[1] & 0x3f) << 12) | ((p[2] & 0x3f) << 6) | (p[3] & 0x3f);
            p += 4;
        } else {
            p++; /* invalid byte: skip it rather than drawing a box for it */
            continue;
        }
        (void)extra;
        (void)i;
        out[n++] = cp;
    }
    return n;
}

static OverlayGlyph *OverlayGetGlyph(Uint32 cp)
{
    int slot, i;
    OverlayFont *font;
    OverlayGlyph *g;
    int glyphIndex, adv, lsb, w, h, stride;
    unsigned char *bitmap;
    int x0, y0, x1, y1;

    /* Bundled pixel fonts first (Press Start 2P for Cyrillic, DotGothic16 for
     * CJK): designed for pixel grids, so their 16px rasters keep counters
     * that smooth fonts lose. Per-glyph fallback to the smooth path below. */
    OverlayFontsEnsure();
    {
        OverlayFont *pixFont = NULL;
        int pixSlot = 0;
        if (cp >= 0x0400 && cp <= 0x04ff && OverlayFontHas(&sPixelCyr, cp)) {
            pixFont = &sPixelCyr;
            pixSlot = 0;
        } else if (((cp >= 0x3040 && cp <= 0x30ff) || (cp >= 0x31f0 && cp <= 0x31ff) ||
                    (cp >= 0xff66 && cp <= 0xff9d) || (cp >= 0x4e00 && cp <= 0x9fff) ||
                    (cp >= 0x3400 && cp <= 0x4dbf)) && OverlayFontHas(&sPixelCjk, cp)) {
            pixFont = &sPixelCjk;
            pixSlot = 1;
        }
        if (pixFont != NULL) {
            /* Press Start 2P is designed on an 8px grid: rasterize at 8px and
             * blit 1:1 (no scaling). DotGothic16 is a 16px design: keep 16px. */
            int isCyr = pixFont == &sPixelCyr;
            float pscale = stbtt_ScaleForMappingEmToPixels(&pixFont->info, isCyr ? 8 : 16);
            int plimit = isCyr ? 12 : 24;
            int px0, py0, px1, py1;
            for (i = 0; i < sOverlayGlyphCount; i++) {
                if (sOverlayGlyphs[i].cp == cp && sOverlayGlyphs[i].font == pixSlot &&
                    (sOverlayGlyphs[i].pixel || sOverlayGlyphs[i].pixel8)) {
                    return &sOverlayGlyphs[i];
                }
            }
            stbtt_GetCodepointBitmapBox(&pixFont->info, (int)cp, pscale, pscale, &px0, &py0, &px1, &py1);
            if (px1 - px0 > 0 && py1 - py0 > 0 && px1 - px0 <= plimit && py1 - py0 <= plimit) {
                unsigned char *pb = (unsigned char *)malloc((size_t)((px1 - px0) * (py1 - py0) + 256));
                if (pb != NULL) {
                    if (sOverlayGlyphCount >= OVERLAY_GLYPH_CACHE) {
                        for (i = 0; i < sOverlayGlyphCount; i++) {
                            free(sOverlayGlyphs[i].bitmap);
                            sOverlayGlyphs[i].bitmap = NULL;
                        }
                        sOverlayGlyphCount = 0;
                    }
                    memset(pb, 0, (size_t)((px1 - px0) * (py1 - py0) + 256));
                    stbtt_MakeCodepointBitmap(&pixFont->info, pb, px1 - px0, py1 - py0, px1 - px0,
                                              pscale, pscale, (int)cp);
                    g = &sOverlayGlyphs[sOverlayGlyphCount];
                    memset(g, 0, sizeof(*g));
                    g->cp = cp;
                    g->font = pixSlot;
                    g->pixel = !isCyr;
                    g->pixel8 = isCyr;
                    g->bitmap = pb;
                    g->w = px1 - px0;
                    g->h = py1 - py0;
                    g->x0 = px0;
                    g->y0 = py0;
                    /* Advance past the ink's right edge (min one debug cell):
                     * pixel-font glyphs are wider than the fixed 8px step. */
                    g->adv = isCyr ? ((float)px1 > 8.0f ? (float)px1 : 8.0f)
                                   : ((float)px1 > 12.58f ? (float)px1 : 12.58f);
                    sOverlayGlyphCount++;
                    return g;
                }
            }
        }
    }
    slot = -1;
    if (cp >= 128) {
        if (OverlayFontHas(&sOverlayFonts[0], cp)) {
            slot = 0;
        } else if (OverlayFontHas(&sOverlayFonts[1], cp)) {
            slot = 1;
        }
    } else if (sOverlayFonts[0].data != NULL) {
        slot = 0;
    }
    if (slot < 0) {
        return NULL;
    }
    for (i = 0; i < sOverlayGlyphCount; i++) {
        if (sOverlayGlyphs[i].cp == cp && sOverlayGlyphs[i].font == slot) {
            return &sOverlayGlyphs[i];
        }
    }
    if (sOverlayGlyphCount >= OVERLAY_GLYPH_CACHE) { /* bound memory: drop the whole cache */
        for (i = 0; i < sOverlayGlyphCount; i++) {
            free(sOverlayGlyphs[i].bitmap);
            sOverlayGlyphs[i].bitmap = NULL;
        }
        sOverlayGlyphCount = 0;
    }
    font = &sOverlayFonts[slot];
    glyphIndex = stbtt_FindGlyphIndex(&font->info, (int)cp);
    if (glyphIndex == 0) {
        return NULL;
    }
    g = &sOverlayGlyphs[sOverlayGlyphCount];
    memset(g, 0, sizeof(*g));
    g->cp = cp;
    g->font = slot;
    stbtt_GetGlyphHMetrics(&font->info, glyphIndex, &adv, &lsb);
    g->adv = (float)adv * font->scale; /* metrics are unscaled font units */
    if (cp == ' ') {
        sOverlayGlyphCount++;
        return g;
    }
    /* Cyrillic and kana are rasterized at 16px and drawn scaled so their cap
     * height matches the debug font's 7px-in-8px cell (fixed 8px advance).
     * Rasterizing directly at 8px collapses thin stems and counters
     * (и/н/п, ю); downsampling to 8px shrinks caps to ~5px. Kanji and
     * everything else keep the smooth 32px path (illegible at this size). */
    if ((cp >= 0x0400 && cp <= 0x04ff) || (cp >= 0x3040 && cp <= 0x30ff) ||
        (cp >= 0x31f0 && cp <= 0x31ff) || (cp >= 0xff66 && cp <= 0xff9d)) {
        float scale16 = stbtt_ScaleForMappingEmToPixels(&font->info, 16);
        int px0, py0, px1, py1;
        stbtt_GetCodepointBitmapBox(&font->info, (int)cp, scale16, scale16, &px0, &py0, &px1, &py1);
        if (px1 - px0 > 0 && py1 - py0 > 0 && px1 - px0 <= 24 && py1 - py0 <= 24) {
            unsigned char *pb = (unsigned char *)malloc((size_t)((px1 - px0) * (py1 - py0) + 256));
            if (pb != NULL) {
                memset(pb, 0, (size_t)((px1 - px0) * (py1 - py0) + 256));
                stbtt_MakeCodepointBitmap(&font->info, pb, px1 - px0, py1 - py0, px1 - px0,
                                          scale16, scale16, (int)cp);
                g->pixel = 1;
                g->bitmap = pb;
                g->w = px1 - px0;
                g->h = py1 - py0;
                g->x0 = px0;
                g->y0 = py0;
                g->adv = (float)px1 > 12.58f ? (float)px1 : 12.58f;
                sOverlayGlyphCount++;
                return g;
            }
        }
    }
    stbtt_GetCodepointBitmapBox(&font->info, (int)cp, font->scale, font->scale, &x0, &y0, &x1, &y1);
    w = x1 - x0;
    h = y1 - y0;
    g->w = w;
    g->h = h;
    g->x0 = x0;
    g->y0 = y0;
    /* Some CJK glyphs' ink extends past their advance (negative bearings):
     * advance to the ink's right edge so the next glyph/suffix cannot collide. */
    if ((float)(x0 + w) > g->adv) {
        g->adv = (float)(x0 + w);
    }
    if (w <= 0 || h <= 0 || w > 512 || h > 512) {
        sOverlayGlyphCount++;
        return g;
    }
    /* Pad the allocation: the rasterizer writes the tight box, and the pad
     * keeps any box/stride rounding inside our own allocation. */
    bitmap = (unsigned char *)malloc((size_t)(w * h + 256));
    if (bitmap == NULL) {
        return NULL;
    }
    memset(bitmap, 0, (size_t)(w * h + 256));
    stride = w;
    stbtt_MakeCodepointBitmap(&font->info, bitmap, w, h, stride, font->scale, font->scale, (int)cp);
    g->bitmap = bitmap;
    sOverlayGlyphCount++;
    return g;
}

static float OverlayGlyphAdvance8(Uint32 cp)
{
    OverlayGlyph *g = OverlayGetGlyph(cp);
    if (g == NULL) {
        return 8.0f;
    }
    if (g->pixel8) {
        return g->adv; /* already in 8px-cell units */
    }
    return g->pixel ? g->adv * 0.636f : g->adv * (8.0f / (float)OVERLAY_FONT_PX) * OVERLAY_FONT_BOOST;
}

static int OverlayDrawCodepoints(float x, float y, float scale, const Uint32 *cps, int n,
                                 Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    float cx, f;
    int i, drawn;

    OverlayFontsEnsure();
    if (sOverlayFontsLoaded == 0) {
        return 0;
    }
    f = scale * (8.0f / (float)OVERLAY_FONT_PX) * OVERLAY_FONT_BOOST;
    cx = x;
    drawn = 0;
    for (i = 0; i < n;) {
        OverlayGlyph *gl;
        /* ASCII runs stay on the original debug font (vanilla look); only
         * non-ASCII codepoints go through the glyph path. */
        if (cps[i] < 128) {
            char buf[128];
            int j = i, k = 0;
            while (j < n && cps[j] < 128 && k < 127) {
                buf[k++] = (char)cps[j++];
            }
            buf[k] = 0;
            SDL_SetRenderScale(sDraw, scale, scale);
            SDL_SetRenderDrawColor(sDraw, r, g, b, a);
            SDL_RenderDebugText(sDraw, cx / scale, y / scale, buf);
            SDL_SetRenderScale(sDraw, 1, 1);
            cx += (float)(j - i) * 8.0f * scale;
            drawn++;
            i = j;
            continue;
        }
        gl = OverlayGetGlyph(cps[i]);
        if (gl == NULL) {
            i++;
            continue;
        }
        if (gl->bitmap != NULL) {
            int row, gx;
            float pf = gl->pixel8 ? scale : (gl->pixel ? scale * 0.636f : f);
            /* 16px pixel glyphs: baseline 13px below the cell top in bitmap
             * units (box y0 is negative above the baseline), drawn at 0.636x
             * so cap height lands at the debug font's 7px. Native 8px glyphs
             * blit 1:1 with baseline 7px below the cell top. No y-squash:
             * fractional row heights caused banding/clipping. */
            int baseY = gl->pixel8 ? 7 : (gl->pixel ? 13 : sOverlayFonts[gl->font].ascent);
            int thresh = 64;
            SDL_SetRenderDrawColor(sDraw, r, g, b, a);
            for (row = 0; row < gl->h; row++) {
                gx = 0;
                while (gx < gl->w) {
                    SDL_FRect dst;
                    int runStart, peak;
                    if (gl->bitmap[row * gl->w + gx] <= thresh) {
                        gx++;
                        continue;
                    }
                    runStart = gx;
                    peak = 0;
                    while (gx < gl->w && gl->bitmap[row * gl->w + gx] > thresh) {
                        if (gl->bitmap[row * gl->w + gx] > peak) {
                            peak = gl->bitmap[row * gl->w + gx];
                        }
                        gx++;
                    }
                    /* Per-run alpha from the run's peak coverage keeps edges soft
                     * without a texture upload per glyph. */
                    SDL_SetRenderDrawColor(sDraw, r, g, b, (Uint8)(((int)a * peak) / 255));
                    dst.x = cx + (float)(gl->x0 + runStart) * pf;
                    dst.y = y + (float)(baseY + gl->y0 + row) * pf;
                    dst.w = (float)(gx - runStart) * pf;
                    /* Pixel glyphs (16px rasters at 0.636x): exact fractional
                     * row height so rows abut without overlapping — a min-1px
                     * clamp made consecutive rows double-blend (ghosting). */
                    dst.h = gl->pixel ? pf : (pf > 1.0f ? pf : 1.0f);
                    SDL_RenderFillRect(sDraw, &dst);
                }
            }
            drawn++;
        }
        cx += gl->pixel8 ? gl->adv * scale : (gl->pixel ? gl->adv * scale * 0.636f : gl->adv * f);
        i++;
    }
    return drawn;
}

static void Text(float x, float y, float scale, const char *text, Uint8 r, Uint8 g, Uint8 b)
{
    Uint32 cps[256];
    int n;

    /* Pure-ASCII text stays on the original debug font (the vanilla look);
     * only strings containing non-ASCII go through the TTF path. */
    if (OverlayTextIsAscii(text)) {
        SDL_SetRenderScale(sDraw, scale, scale);
        SDL_SetRenderDrawColor(sDraw, r, g, b, 255);
        SDL_RenderDebugText(sDraw, x / scale, y / scale, text);
        SDL_SetRenderScale(sDraw, 1, 1);
        return;
    }
    n = OverlayDecodeUtf8(text, cps, 256);
    if (OverlayDrawCodepoints(x, y, scale, cps, n, r, g, b, 255) == 0) {
        SDL_SetRenderScale(sDraw, scale, scale);
        SDL_SetRenderDrawColor(sDraw, r, g, b, 255);
        SDL_RenderDebugText(sDraw, x / scale, y / scale, text);
        SDL_SetRenderScale(sDraw, 1, 1);
    }
}

/* Text at an alpha (the toast's fade): the draw is blended, as everywhere in the overlay. */
static void TextA(float x, float y, float scale, const char *text, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    Uint32 cps[256];
    int n;

    if (OverlayTextIsAscii(text)) {
        SDL_SetRenderScale(sDraw, scale, scale);
        SDL_SetRenderDrawColor(sDraw, r, g, b, a);
        SDL_RenderDebugText(sDraw, x / scale, y / scale, text);
        SDL_SetRenderScale(sDraw, 1, 1);
        return;
    }
    n = OverlayDecodeUtf8(text, cps, 256);
    if (OverlayDrawCodepoints(x, y, scale, cps, n, r, g, b, a) == 0) {
        SDL_SetRenderScale(sDraw, scale, scale);
        SDL_SetRenderDrawColor(sDraw, r, g, b, a);
        SDL_RenderDebugText(sDraw, x / scale, y / scale, text);
        SDL_SetRenderScale(sDraw, 1, 1);
    }
}

/* Text wrapped to `width` pixels; returns the lines used. */
static int Wrapped(float x, float y, float width, const char *text, Uint8 r, Uint8 g, Uint8 b)
{
    int perLine, lines = 0;

    if (!OverlayTextIsAscii(text)) {
        Uint32 cps[512];
        int n, start = 0;

        OverlayFontsEnsure();
        if (sOverlayFontsLoaded > 0) {
            n = OverlayDecodeUtf8(text, cps, 512);
            while (start < n && lines < 64) {
                float w8 = 0;
                int end = start, lastSpace = -1;
                while (end < n) {
                    float a8 = OverlayGlyphAdvance8(cps[end]);
                    if (w8 + a8 > width && end > start) {
                        break;
                    }
                    if (cps[end] == ' ') {
                        lastSpace = end;
                    }
                    w8 += a8;
                    end++;
                }
                if (end < n && lastSpace > start) {
                    end = lastSpace;
                }
                OverlayDrawCodepoints(x, y + (float)lines * 12, 1, cps + start, end - start, r, g, b, 255);
                lines++;
                start = end;
                while (start < n && cps[start] == ' ') {
                    start++;
                }
            }
            return lines;
        }
        /* No font: fall through to the byte-wise debug-text path below. */
    }
    perLine = (int)(width / 8);
    while (*text) {
        char line[96];
        int n = (int)strlen(text), cut = n;
        if (n > perLine) {
            cut = perLine;
            while (cut > 0 && text[cut] != ' ') {
                cut--;
            }
            if (cut == 0) {
                cut = perLine;
            }
        }
        if (cut > (int)sizeof(line) - 1) {
            cut = (int)sizeof(line) - 1;
        }
        memcpy(line, text, (size_t)cut);
        line[cut] = 0;
        Text(x, y + (float)lines * 12, 1, line, r, g, b);
        lines++;
        text += cut;
        while (*text == ' ') {
            text++;
        }
    }
    return lines;
}

/* Measured display width of a string in 8px-cell units (the overlay's layout units). */
static float OverlayTextWidth8(const char *text)
{
    Uint32 cps[256];
    int n, i;
    float w = 0;

    n = OverlayDecodeUtf8(text, cps, 256);
    for (i = 0; i < n; i++) {
        w += OverlayGlyphAdvance8(cps[i]);
    }
    return w;
}

/* Truncate `text` in place (by codepoint, never mid-character) to fit maxW 8px-cell
 * units, ending with "..." when anything was cut. Buffer must hold the result. */
static void OverlayTruncate(char *text, size_t size, float maxW)
{
    Uint32 cps[256];
    int n, i, keep = 0;
    float w = 0, dots;
    char *p;
    size_t cap;

    if (text == NULL || size == 0 || OverlayTextWidth8(text) <= maxW) {
        return;
    }
    dots = 3.0f * OverlayGlyphAdvance8('.');
    n = OverlayDecodeUtf8(text, cps, 256);
    for (i = 0; i < n; i++) {
        float a = OverlayGlyphAdvance8(cps[i]);
        if (w + a + dots > maxW) {
            break;
        }
        w += a;
        keep = i + 1;
    }
    if (keep == 0) {
        return;
    }
    p = text;
    cap = size - 1;
    for (i = 0; i < keep; i++) {
        unsigned char enc[4];
        int el, k;
        Uint32 cp = cps[i];
        if (cp < 0x80) {
            enc[0] = (unsigned char)cp;
            el = 1;
        } else if (cp < 0x800) {
            enc[0] = (unsigned char)(0xc0 | (cp >> 6));
            enc[1] = (unsigned char)(0x80 | (cp & 0x3f));
            el = 2;
        } else if (cp < 0x10000) {
            enc[0] = (unsigned char)(0xe0 | (cp >> 12));
            enc[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
            enc[2] = (unsigned char)(0x80 | (cp & 0x3f));
            el = 3;
        } else {
            enc[0] = (unsigned char)(0xf0 | (cp >> 18));
            enc[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
            enc[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
            enc[3] = (unsigned char)(0x80 | (cp & 0x3f));
            el = 4;
        }
        if ((size_t)(p - text) + (size_t)el > cap) {
            break;
        }
        for (k = 0; k < el; k++) {
            *p++ = (char)enc[k];
        }
    }
    {
        int d;
        for (d = 0; d < 3 && (size_t)(p - text) < cap; d++) {
            *p++ = '.';
        }
    }
    *p = 0;
}

static const char *RowLabel(int row, char *buffer, size_t size)
{
    switch (sPage) {
    case PAGE_MAIN: return sMainLabels[row];
    case PAGE_OPTIONS: return sOptionLabels[row];
    case PAGE_MODS: return sModLabels[row];
    case PAGE_JUKEBOX:
        if (row < JB_TARGET_FIRST) {
            return sJukeboxLabels[row];
        }
        if (row == JB_TARGET_FIRST + JukeboxTargetCount()) {
            return "Back";
        }
        return JukeboxTargetName(JukeboxTargetAt(row - JB_TARGET_FIRST));
    case PAGE_JUKEBOX_TRACKS: {
        int orderRow = 1 + sJukeboxTrackRows;
        if (row == 0) {
            return "Playlist";
        }
        if (row <= sJukeboxTrackRows) {
            const char *id = JukeboxLibraryTrack(sJukeboxFilter, row - 1);
            const char *disp = strncmp(id, "tracks/", 7) == 0 ? id + 7 : id;
            snprintf(buffer, size, "[%c] %s", JukeboxTrackAssigned(sJukeboxTarget, id) ? 'x' : ' ', disp);
            return buffer;
        }
        return sJukeboxTracksFixed[row - orderRow];
    }
    case PAGE_CONTROLS:
        return row < CTL_BIND ? sControlLabels[row] : row < CTL_BACK ? INPUT_BUTTONS[row - CTL_BIND].name : "Back";
    case PAGE_ONLINE: return sOnlineLabels[row];
    case PAGE_REPLAYS:
        if (row < sReplayCount) {
            /* "2026-11-25_141502_brett_vs_kaz.dojoreplay" as "2026-11-25 14:15  brett vs kaz" */
            const char *name = sReplays[row], *vs = strstr(name, "_vs_"), *dot = strstr(name, ".dojoreplay");
            const char *who = strlen(name) > 18 ? name + 18 : name;
            if (strlen(name) > 18 && vs && dot && vs > who) {
                snprintf(buffer, size, "%.10s %.2s:%.2s  %.*s vs %.*s", name, name + 11, name + 13, (int)(vs - who),
                         who, (int)(dot - vs - 4), vs + 4);
            } else {
                snprintf(buffer, size, "%s", name);
            }
            return buffer;
        }
        return sReplayCount ? "Back" : "No replays yet (online matches are saved)   Back";
    case PAGE_PRIVATE:
        if (row == PRIVATE_SET) {
            if (g_settings.firstTo) {
                snprintf(buffer, size, "Set, if you host:  < First to %d >", g_settings.firstTo);
            } else {
                snprintf(buffer, size, "Set, if you host:  < No end >");
            }
            return buffer;
        }
        return sPrivateLabels[row];
    case PAGE_CODE:
        if (row == CODE_ENTRY) {
            if (sCodeKind == CODE_ADDRESS) {
                snprintf(buffer, size, "Address:  %s%c", sCode, (int)strlen(sCode) < CodeLength() ? '_' : ' ');
            } else {
                char shown[7];
                int i, n = (int)strlen(sCode);
                for (i = 0; i < 6; i++) {
                    shown[i] = i < n ? sCode[i] : (i == n ? (char)('a' + sCodeLetter) : '_');
                }
                shown[6] = 0;
                snprintf(buffer, size, "Code:  %c %c %c %c %c %c", shown[0], shown[1], shown[2], shown[3], shown[4],
                         shown[5]);
            }
            return buffer;
        }
        return row == CODE_GO ? (sCodeKind == CODE_HILL ? "Join the hill" : sCodeKind == CODE_ROOM ? "Join the room"
                                                                                                 : "Connect")
                              : "Back";
    case PAGE_WAIT:
        if (row == WAIT_WATCH) {
            snprintf(buffer, size, "Watch the hill's matches: %s", g_settings.watch ? "On" : "Off");
            return buffer;
        }
        return "Leave";
    default: return "";
    }
}

/* The controls table's columns: where each starts, and its width. */
#define CELL_X0 150.0f
#define CELL_W  98.0f
#define CELL_GAP 4.0f
#define RESET_W 48.0f
#define ROW_H   20.0f
#define TABLE_HEADER_H 30.0f

static void TextCentred(float x, float y, float w, const char *text, Uint8 r, Uint8 g, Uint8 b)
{
    char shown[16];
    int n = (int)(w / 8) - 1, len = (int)strlen(text);
    if (len > n) {
        snprintf(shown, sizeof(shown), "%.*s.", n - 1, text); /* too long: cut, with a dot */
        text = shown;
        len = n;
    }
    Text(x + (w - 8 * (float)len) / 2, y, 1, text, r, g, b);
}

static void DrawTableHeader(float left, float y)
{
    float x = left + CELL_X0;
    int i;
    Text(left + 22, y + 14, 1, "Button", 150, 140, 125);
    TextCentred(x, y, 2 * CELL_W + CELL_GAP, "Gamepad", 200, 190, 150);
    TextCentred(x + 2 * (CELL_W + CELL_GAP), y, 2 * CELL_W + CELL_GAP, "Keyboard & mouse", 200, 190, 150);
    for (i = 0; i < SETTINGS_BIND_SLOTS; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Input %d", i % INPUT_PAD_SLOTS + 1);
        TextCentred(x + (float)i * (CELL_W + CELL_GAP), y + 14, CELL_W, name, 150, 140, 125);
    }
}

static void DrawBindingRow(float left, float y, int row, int selected)
{
    int slot;
    float x = left + CELL_X0;
    for (slot = 0; slot <= SETTINGS_BIND_SLOTS; slot++) {
        float w = slot == SETTINGS_BIND_SLOTS ? RESET_W : CELL_W;
        int on = selected && slot == sCol;
        char name[40];
        if (on) {
            Fill(x - 1, y - 6, w + 2, ROW_H, 235, 220, 190, 255);
            Fill(x, y - 5, w, ROW_H - 2, 200, 60, 40, 255);
        } else {
            Fill(x, y - 5, w, ROW_H - 2, 40, 30, 26, 255);
        }
        if (slot == SETTINGS_BIND_SLOTS) {
            snprintf(name, sizeof(name), "Reset");
        } else if (on && sCaptureSince) {
            snprintf(name, sizeof(name), "%s", slot < INPUT_PAD_SLOTS ? "Press..." : "Key/click...");
        } else {
            InputBindingName(g_settings.binds[row - CTL_BIND][slot], name, sizeof(name));
        }
        {
            int none = slot < SETTINGS_BIND_SLOTS && !g_settings.binds[row - CTL_BIND][slot] && !on;
            TextCentred(x, y, w, name, on ? 255 : (none ? 120 : 225), on ? 245 : (none ? 112 : 215),
                        on ? 230 : (none ? 100 : 195));
        }
        x += w + CELL_GAP;
    }
}

/* The height of a page's row, with the controls table's header before its first binding. */
static float RowHeight(int row)
{
    if (RowHidden(row)) {
        return 0;
    }
    return sPage == PAGE_CONTROLS && row == CTL_BIND ? ROW_H + TABLE_HEADER_H : ROW_H;
}

static void DrawMenu(void)
{
    const int wide = sPage != PAGE_MAIN; /* near-full-screen panel everywhere except the main F1 page */
    const float panelW = wide ? 620 : 470, panelH = wide ? 350 : 320;
    const float left = (OVERLAY_WIDTH - panelW) / 2, top = (OVERLAY_HEIGHT - panelH) / 2;
    float y, bottom = top + panelH - 30;
    int row;
    const char *hint;
    Fill(0, 0, OVERLAY_WIDTH, OVERLAY_HEIGHT, 0, 0, 0, 110);
    Fill(left, top, panelW, panelH, 16, 12, 10, 235);
    Fill(left, top, panelW, 2, 190, 40, 30, 255);
    Fill(left, top + panelH - 2, panelW, 2, 190, 40, 30, 255);
    Text(left + 20, top + 14, 2, sPage == PAGE_JUKEBOX_TRACKS ? sJukeboxTracksTitle : sTitles[sPage],
         235, 220, 190);
    y = top + 44;
    if (sPage == PAGE_ONLINE || sPage == PAGE_WAIT || sPage == PAGE_PRIVATE || sPage == PAGE_CODE) {
        char status[200];
        OnlineDescribe(status, sizeof(status));
        y += 12 * (float)Wrapped(left + 22, y, panelW - 44, status, 200, 190, 150);
        if (sPage == PAGE_ONLINE) {
            char who[64];
            snprintf(who, sizeof(who), "Playing as %s", g_settings.name);
            Text(left + 22, y, 1, who, 140, 130, 115);
            y += 12;
        }
        if (sPage == PAGE_CODE) {
            y += 12 * (float)Wrapped(left + 22, y, panelW - 44,
                                     sCodeKind == CODE_HILL ? "The hill's code: six letters. A new code makes a new hill."
                                     : sCodeKind == CODE_ROOM ? "The code your friend's game shows: six letters."
                                     : "The host's address (their game shows it), as 192.168.1.20 or 203.0.113.5:7778.",
                                     140, 130, 115);
        }
        y += 8;
    }
    {
        /* A page longer than the panel scrolls to keep the chosen row in sight. */
        float space = bottom - y, used = 0;
        if (sRow < sScroll) {
            sScroll = sRow;
        }
        for (row = sScroll; row <= sRow; row++) {
            used += RowHeight(row);
        }
        while (used > space && sScroll < sRow) {
            used -= RowHeight(sScroll++);
        }
        if (sScroll > 0) {
            Text(left + panelW - 30, y - 12, 1, "^", 200, 190, 150);
        }
    }
    for (row = sScroll; row < sRowCounts[sPage] && y + RowHeight(row) <= bottom; row++) {
        char value[192], label[192];
        int selected = row == sRow;
        int locked = sPage == PAGE_OPTIONS &&
                     ((row == OPT_FPS && sContext.online) ||
                      ((row == OPT_SCALE || row == OPT_ASPECT || row == OPT_DOWNSAMPLE || row == OPT_CRT || row == OPT_CURVATURE) &&
                       !sContext.hardware));
        int binding = sPage == PAGE_CONTROLS && row >= CTL_BIND && row < CTL_BACK;
        const char *labelText;
        int hasValue = 0;
        if (RowHidden(row)) {
            continue;
        }
        if (sPage == PAGE_CONTROLS && row == CTL_BIND) {
            DrawTableHeader(left, y);
            y += TABLE_HEADER_H;
        }
        if (selected) {
            Fill(left + 10, y - 5, binding ? CELL_X0 - 14 : panelW - 20, 18, 120, 30, 22, 255);
        }
        /* Value first, so the label can be truncated to its column instead of
         * running into (or being cut off inside) the value text. */
        value[0] = 0;
        if (!binding && (sPage == PAGE_OPTIONS || sPage == PAGE_CONTROLS || sPage == PAGE_JUKEBOX ||
                         sPage == PAGE_JUKEBOX_TRACKS || sPage == PAGE_MODS)) {
            if (sPage == PAGE_MODS) {
                ModValue(row, value, sizeof(value));
            } else if (sPage == PAGE_OPTIONS) {
                OptionValue(row, value, sizeof(value));
            } else if (sPage == PAGE_JUKEBOX) {
                JukeboxValue(row, value, sizeof(value));
            } else if (sPage == PAGE_JUKEBOX_TRACKS) {
                JukeboxTracksValue(row, value, sizeof(value));
            } else {
                ControlValue(row, value, sizeof(value));
            }
            hasValue = value[0] != 0;
        }
        labelText = RowLabel(row, label, sizeof(label));
        if (labelText != label) {
            snprintf(label, sizeof(label), "%s", labelText);
        }
        OverlayTruncate(label, sizeof(label),
                        hasValue ? (float)((wide ? 300 : 160) - 30) : panelW - 44);
        Text(left + 22, y, 1, label, selected ? 255 : 210, selected ? 245 : 200,
             selected ? 230 : 185);
        if (binding) {
            DrawBindingRow(left, y, row, selected);
        } else if (hasValue) {
            char shown[224];
            snprintf(shown, sizeof(shown), selected && !locked ? "< %s >" : "  %s", value);
            OverlayTruncate(shown, sizeof(shown), panelW - (float)(wide ? 300 : 160) - 32);
            Text(left + (wide ? 300 : 160), y, 1, shown, locked ? 130 : 240, locked ? 125 : 210,
                 locked ? 120 : 150);
        }
        y += ROW_H;
    }
    if (sPage == PAGE_MODS) {
        Wrapped(left + 22, y + 10, panelW - 44,
                "A change counts from the next time you are at the main menu. Online, in private matches and King of the "
                "Hill, a mod is on when both players have it on. Quick play is always the original game.",
                140, 130, 115);
    }
    if (row < sRowCounts[sPage]) {
        Text(left + panelW - 30, bottom - 4, 1, "v", 200, 190, 150);
    }
    hint = sPage == PAGE_WAIT   ? "Hold Select (Backspace) for 2 seconds to leave"
           : sPage == PAGE_CODE ? "Type letters, or up/down and right   Enter: join"
           : sCaptureSince      ? (sCol < INPUT_PAD_SLOTS ? "Press a gamepad button or push a stick   Esc: cancel   Del: clear"
                                                          : "Press a key or click a mouse button   Esc: cancel   Del: clear")
           : sPage == PAGE_CONTROLS && sRow >= CTL_BIND && sRow < CTL_BACK
               ? "Enter/A: bind   Del/Y: clear   Arrows: choose   Hold Select: go back"
               : "Arrows: choose   Enter: select   Hold Select: go back";
    Text(left + 20, top + panelH - 22, 1, hint, 150, 140, 125);
}

/* The corner's lines when the menu is shut: the frame counter, a wait or a match, a message. */
static void DrawHud(void)
{
    float y = 4;
    if (g_settings.showFps && sFpsShown >= 0) {
        char text[32];
        snprintf(text, sizeof(text), "%d fps", sFpsShown);
        Fill(4, y, 8 * (float)strlen(text) + 8, 16, 0, 0, 0, 160);
        Text(8, y + 4, 1, text, 120, 255, 120);
        y += 20;
    }
    if (sBanner[0]) {
        Fill(4, y, 8 * (float)strlen(sBanner) + 8, 16, 0, 0, 0, 160);
        Text(8, y + 4, 1, sBanner, 235, 220, 190);
        y += 20;
    }
    if (sToast[0]) {
        /* Fade in over the first 300 ms, out over the last 600 ms (host time only). */
        Uint64 now = SDL_GetTicksNS();
        float age = (float)(now - sToastAt) / 1000000.0f;
        float remain = sToastUntil > now ? (float)(sToastUntil - now) / 1000000.0f : 0.0f;
        float fade = age / 300.0f;
        if (fade > 1.0f) {
            fade = 1.0f;
        }
        if (remain / 600.0f < fade) {
            fade = remain / 600.0f;
        }
        if (fade < 0.0f) {
            fade = 0.0f;
        }
        Fill(4, y, 8 * (float)strlen(sToast) + 8, 16, 60, 10, 6, (Uint8)(200.0f * fade));
        TextA(8, y + 4, 1, sToast, 255, 230, 200, (Uint8)(255.0f * fade));
    }
}

static void DrawBackHold(void)
{
    const float w = 260, h = 26, x = (OVERLAY_WIDTH - w) / 2, y = OVERLAY_HEIGHT - 46;
    const char *what = sOpen ? (sPage == PAGE_WAIT ? "Leaving..." : "Going back...")
                       : OnlineInMatch() ? "Leaving the match..." : "Stopping watching...";
    Fill(x, y, w, h, 0, 0, 0, 200);
    Fill(x + 3, y + 3, (w - 6) * (float)sBackShown / 100, h - 6, 170, 40, 30, 255);
    Text(x + (w - 8 * (float)strlen(what)) / 2, y + 9, 1, what, 255, 240, 220);
}

/* The game's menu, a panel over the middle of the picture, and its hold bar. */
static void DrawGameUi(void)
{
    if (MovePageShown()) {
        MovePageDraw(sDraw, OVERLAY_WIDTH, OVERLAY_HEIGHT);
    } else if (sGameMenuUntil && sGameCount > 0) {
        const float rowH = 28, w = 280, h = 52 + rowH * (float)sGameCount, x = (OVERLAY_WIDTH - w) / 2,
                    y = (OVERLAY_HEIGHT - h) / 2;
        int i;
        Fill(x, y, w, h, 0, 0, 0, 215);
        Fill(x, y, w, 2, 170, 40, 30, 255);
        Fill(x, y + h - 2, w, 2, 170, 40, 30, 255);
        Text(x + (w - 16 * (float)strlen(sGameTitle)) / 2, y + 14, 2, sGameTitle, 235, 220, 190);
        for (i = 0; i < sGameCount; i++) {
            float ry = y + 46 + rowH * (float)i;
            if (i == sGameCursor) {
                Fill(x + 10, ry - 4, w - 20, rowH - 2, 120, 28, 20, 255);
            }
            Text(x + (w - 16 * (float)strlen(sGameItems[i])) / 2, ry + 2, 2, sGameItems[i],
                 i == sGameCursor ? 255 : 190, i == sGameCursor ? 240 : 180, i == sGameCursor ? 220 : 160);
        }
    }
    if (sGameHoldUntil && sGameHold > 0) {
        const float w = 280, h = 26, x = (OVERLAY_WIDTH - w) / 2, y = OVERLAY_HEIGHT - 46;
        Fill(x, y, w, h, 0, 0, 0, 200);
        Fill(x + 3, y + 3, (w - 6) * (float)sGameHold / 100, h - 6, 170, 40, 30, 255);
        Text(x + (w - 8 * (float)strlen(sGameHoldWhat)) / 2, y + 9, 1, sGameHoldWhat, 255, 240, 220);
    } else if (sGameHoldUntil) {
        /* nothing held yet: the hint for what holding does */
        Fill(4, OVERLAY_HEIGHT - 20, 8 * (float)strlen(sGameHoldWhat) + 8, 16, 0, 0, 0, 150);
        Text(8, OVERLAY_HEIGHT - 16, 1, sGameHoldWhat, 200, 190, 170);
    }
}

/* Each picture: the hold on Back, the online state's turns, messages, the banner. */
static void Update(void)
{
    OnlineState online = OnlineGetState();
    const char *message = OnlineTakeMessage();
    char banner[160];
    Uint64 now = SDL_GetTicksNS();

    if (sGameMenuUntil && now > sGameMenuUntil) {
        sGameMenuUntil = 0;
        sGameCount = 0;
        sDirty = 1;
    }
    MovePageShown(); /* (its time may be up) */
    if (MovePageChanged()) {
        sDirty = 1;
    }
    if (sGameHoldUntil && now > sGameHoldUntil) {
        sGameHoldUntil = 0;
        sGameHold = 0;
        sDirty = 1;
    }

    if (message) {
        Toast(message);
    }
    {
        /* A fight to watch began: the menu gets out of the way. */
        static int wasWatching;
        int watching = OnlineWatching();
        if (watching && !wasWatching) {
            SetOpen(0);
        }
        wasWatching = watching;
    }
    if (online != sLastOnline) {
        if (online == ONLINE_PLAYING) {
            SetOpen(0); /* the match begins */
        } else if (sLastOnline == ONLINE_PLAYING) {
            SetOpen(1); /* the match ended */
            Go(online == ONLINE_WAITING ? PAGE_WAIT : PAGE_ONLINE);
        } else if (online == ONLINE_IDLE && sOpen && sPage == PAGE_WAIT) {
            Go(PAGE_ONLINE); /* the wait ended without a match */
        } else if (online == ONLINE_SETUP && sOpen) {
            Go(PAGE_WAIT);
        }
        sLastOnline = online;
        sDirty = 1;
    }
    if (sToast[0] && now > sToastUntil) {
        sToast[0] = 0;
        sDirty = 1;
    } else if (sToast[0]) {
        sDirty = 1; /* the fade animates per frame while the toast is up */
    }
    OnlineBanner(banner, sizeof(banner));
    if (strcmp(banner, sBanner) != 0) {
        snprintf(sBanner, sizeof(sBanner), "%s", banner);
        sDirty = 1;
    }
    if (sCaptureSince && SDL_GetTicksNS() - sCaptureSince > (Uint64)CAPTURE_MS * 1000000ull) {
        sCaptureSince = 0; /* nothing came: the binding stays as it was */
        sDirty = 1;
    }
    if (sBackSince && !sBackDone) {
        /* With the menu open the hold goes back; in a match it leaves it; watching, it stops watching; otherwise
         * Back is the game's alone. */
        int counts = sOpen || OnlineInMatch() || OnlineWatching();
        int percent = counts ? (int)((now - sBackSince) / 1000000ull * 100 / BACK_HOLD_MS) : 0;
        if (percent >= 100) {
            sBackDone = 1;
            sBackShown = 0;
            if (sOpen) {
                Back();
            } else if (OnlineInMatch()) {
                OnlineLeave();
            } else if (OnlineWatching()) {
                OnlineStopWatching();
                Toast("Stopped watching. Turn it on again on the waiting page (F1).");
            }
            sDirty = 1;
        } else if (percent >= 8 && percent != sBackShown) {
            sBackShown = percent;
            sDirty = 1;
        }
    }
    if (sOpen && sPage == PAGE_CONTROLS) {
        /* gamepads come and go, and haptics start, while the page is up */
        static char last[160];
        char now[160];
        ControlValue(CTL_PAD1, now, 80);
        ControlValue(CTL_HAPTICS, now + strlen(now), 80);
        ControlValue(CTL_PAD2, now + strlen(now), 160 - strlen(now));
        if (strcmp(now, last) != 0) {
            snprintf(last, sizeof(last), "%s", now);
            sDirty = 1;
        }
    }
    if (sOpen && (sPage == PAGE_JUKEBOX || sPage == PAGE_JUKEBOX_TRACKS)) {
        /* the now-playing line changes as tracks and contexts change; a completed rescan refreshes
         * the cached counts (and, on the tracks page, the row list itself) with no further input */
        static char lastJukebox[224];
        static int lastScanGen = -1;
        char now[224];
        JukeboxStatus st;
        int gen = JukeboxScanGeneration();
        JukeboxGetStatus(&st);
        snprintf(now, sizeof(now), "%s|%s|%d|%d|%d|%d|%d", st.context, st.track, st.playing, st.paused,
                 gen, JukeboxLibraryCount(sJukeboxFilter), JukeboxLibraryCount(0));
        if (strcmp(now, lastJukebox) != 0) {
            snprintf(lastJukebox, sizeof(lastJukebox), "%s", now);
            sDirty = 1;
        }
        if (sPage == PAGE_JUKEBOX_TRACKS && gen != lastScanGen) {
            lastScanGen = gen;
            JukeboxRefreshTracks();
            sDirty = 1;
        } else if (sPage == PAGE_JUKEBOX) {
            lastScanGen = gen; /* keep in step so entering the tracks page does not false-trigger */
        }
    }
    if (sOpen && sPage != PAGE_MAIN && sPage != PAGE_OPTIONS && sPage != PAGE_CONTROLS && sPage != PAGE_MODS && sPage != PAGE_JUKEBOX &&
        sPage != PAGE_JUKEBOX_TRACKS) {
        /* the status line changes as the server answers */
        static char lastStatus[200];
        char status[200];
        OnlineDescribe(status, sizeof(status));
        if (strcmp(status, lastStatus) != 0) {
            snprintf(lastStatus, sizeof(lastStatus), "%s", status);
            sDirty = 1;
        }
    }
}

const uint32_t *OverlayPicture(int *changed)
{
    int show;
    Update();
    show = sOpen || g_settings.showFps || sBanner[0] || sToast[0] || sBackShown || sGameMenuUntil || sGameHoldUntil ||
           MovePageShown();
    *changed = 0;
    if (!sDraw || !show) {
        if (sShown) {
            sShown = 0;
            *changed = 1;
        }
        return NULL;
    }
    if (sDirty || !sShown) {
        SDL_SetRenderDrawBlendMode(sDraw, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(sDraw, 0, 0, 0, 0);
        SDL_RenderClear(sDraw);
        SDL_SetRenderDrawBlendMode(sDraw, SDL_BLENDMODE_BLEND);
        if (sOpen) {
            DrawMenu();
        } else {
            DrawHud();
            DrawGameUi();
        }
        if (sBackShown) {
            DrawBackHold();
        }
        SDL_FlushRenderer(sDraw);
        sDirty = 0;
        sShown = 1;
        *changed = 1;
    }
    return (const uint32_t *)sCanvas->pixels;
}
