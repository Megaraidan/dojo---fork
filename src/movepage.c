/* The pause menu's move list, drawn into the overlay's picture (movepage.h): player one's moves on the left, what every
 * weapon has in the middle, player two's on the right, a stance at a time.
 *
 * The inputs are shown as the buttons of what each player holds: the console's shapes, an Xbox or Nintendo
 * controller's letters, or the keys, whatever they are bound to (InputPrompt). Directions are the ones the player
 * presses, so player two's point the other way. */

#include <stdio.h>
#include <string.h>
#include "movepage.h"
#include "movelist.h"
#include "input.h"
#include "pc_gameui.h"
#include <libetc.h>
#include "fighter.h"
#include "globals.h"
#include "weapon_id.h"

#define SHOWN_MS  250 /* how long the page stays after the game last asked for it */
#define TOP       68.0f
#define ROW       13.0f
#define ROWS      20
#define GLYPH     11.0f

#define COLUMN_LEFT   8.0f
#define COLUMN_MIDDLE 211.0f
#define COLUMN_RIGHT  433.0f
#define SIDE_W        190.0f
#define MIDDLE_W      217.0f

enum { LOOK_PLAIN, LOOK_TITLE, LOOK_OWN };

static Move sMoves[2][MOVES_MAX];
static int sMoveCount[2];
static int sStance, sScroll, sViewer, sChanged;
static char sNames[2][40];
static Uint64 sUntil;
static SDL_Renderer *sDraw;

/* Playable characters by class (FIGHTER_CLASS_*); the rest are the story's. */
static const char *const sClassNames[FIGHTER_CLASS_COUNT] = {
    "Kannuki", "Mikado", "Black Lotus", "Tatsumi", "Red Shadow", "Utsusemi", NULL, NULL, "Katze", NULL, NULL, NULL};
static const char *const sWeaponNames[] = {"Katana", "Long Sword", "Broadsword", "Saber", "Naginata",
                                           "Rapier", "Nodachi", "Sledgehammer", "Gun", "Naginata"};
static const char *const sStanceNames[3] = {"HIGH STANCE", "MIDDLE STANCE", "LOW STANCE"};

/* -- what every weapon has --------------------------------------------------------------------------------------- */

#define ANY    0x10000 /* any direction */
#define OR     0x20000 /* "/": one or the other */
#define TOWARD PADLright
#define DUCK   PADLright, PADR2

typedef struct Common {
    const char *name; /* alone: a heading */
    int steps[7];
} Common;

static const Common sCommon[] = {
    {"STANCE AND DEFENSE", {0}},
    {"Raise stance", {PADR1}},
    {"Lower stance", {PADR2}},
    {"Guard", {PADRleft}},
    {"MOVEMENT", {0}},
    {"Step", {ANY, ANY}},
    {"Run", {PADL1, ANY}},
    {"Running slash", {PADL1, ANY, PADRup, OR, PADRright, OR, PADRdown}},
    {"Duck on the run", {PADL1, ANY, PADR2}},
    {"Climb (at a wall)", {PADR1, ANY}},
    {"DUCK, THEN...", {0}},
    {"Duck, pick up", {DUCK}},
    {"Jump", {DUCK, PADR1}},
    {"Jump slash", {PADR1, PADRup, OR, PADRright, OR, PADRdown}},
    {"Throw weapon", {DUCK, PADRright}},
    {"Throw dirt", {DUCK, PADR2}},
    {"Dirt & slash", {DUCK, PADR2, TOWARD, PADRup}},
    {"OTHER", {0}},
    {"Blades locked", {PADRup, OR, PADRright, OR, PADRdown}},
    {"Yield (legs hurt)", {PADselect}},
};
#define COMMON_COUNT ((int)(sizeof(sCommon) / sizeof(sCommon[0])))

/* -- glyphs ------------------------------------------------------------------------------------------------------ */

static void Box(float x, float y, float w, float h, Uint32 rgb)
{
    SDL_FRect rect = {x, y, w, h};
    SDL_SetRenderDrawColor(sDraw, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255);
    SDL_RenderFillRect(sDraw, &rect);
}

static void Say(float x, float y, const char *text, Uint32 rgb)
{
    SDL_SetRenderDrawColor(sDraw, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255);
    SDL_RenderDebugText(sDraw, x, y, text);
}

static void Shape(float x, float y, const char *const *rows, Uint32 rgb)
{
    int r, c;
    for (r = 0; r < 11; r++) {
        for (c = 0; c < 11; c++) {
            if (rows[r][c] == '#') {
                Box(x + (float)c, y + (float)r, 1, 1, rgb);
            }
        }
    }
}

static const char *const sDisc[11] = {"...#####...", ".#########.", ".#########.", "###########", "###########",
                                      "###########", "###########", "###########", ".#########.", ".#########.",
                                      "...#####..."};
static const char *const sCross[11] = {"...........", "...........", "..#.....#..", "...#...#...", "....#.#....",
                                       ".....#.....", "....#.#....", "...#...#...", "..#.....#..", "...........",
                                       "..........."};
static const char *const sCircle[11] = {"...........", "...........", "....###....", "...#...#...", "..#.....#..",
                                        "..#.....#..", "..#.....#..", "...#...#...", "....###....", "...........",
                                        "..........."};
static const char *const sSquare[11] = {"...........", "...........", "...........", "...#####...", "...#...#...",
                                        "...#...#...", "...#...#...", "...#####...", "...........", "...........",
                                        "..........."};
static const char *const sTriangle[11] = {"...........", "...........", ".....#.....", "....#.#....", "....#.#....",
                                          "...#...#...", "...#...#...", "..#######..", "...........", "...........",
                                          "..........."};
static const char *const sArrow[11] = {"...........", "...........", ".....#.....", ".....##....", ".#######...",
                                       ".########..", ".#######...", ".....##....", ".....#.....", "...........",
                                       "..........."};

/* An arrow, turned from the one that points right. */
static void Arrow(float x, float y, unsigned way, Uint32 rgb)
{
    int r, c;
    for (r = 0; r < 11; r++) {
        for (c = 0; c < 11; c++) {
            int hit = way == PADLright ? sArrow[r][c] == '#' : way == PADLleft ? sArrow[r][10 - c] == '#'
                      : way == PADLdown ? sArrow[c][r] == '#' : sArrow[c][10 - r] == '#';
            if (hit) {
                Box(x + (float)c, y + (float)r, 1, 1, rgb);
            }
        }
    }
}

/* A key or a shoulder button: its name in a box. */
static float Cap(float x, float y, const char *name, Uint32 face, Uint32 ink)
{
    float w = 8 * (float)strlen(name) + 3;
    Box(x + 1, y, w - 2, GLYPH, face);
    Box(x, y + 1, w, GLYPH - 2, face);
    Say(x + 2, y + 2, name, ink);
    return w;
}

#define KEY_FACE 0xd8d0c0
#define KEY_INK  0x1c1614
#define PAD_FACE 0x4a4440
#define PAD_INK  0xf4ece0

/* One button as the player has it; returns its width. */
static float Button(float x, float y, int player, unsigned mask)
{
    static const Uint32 letterFaces[4] = {0x2f8a3c, 0xb03030, 0x2a5cb0, 0xb08a18}; /* Xbox's A, B, X, Y */
    InputPromptLook look;
    InputPrompt(player, mask, &look);
    switch (look.kind) {
    case INPUT_LOOK_CROSS:
        Shape(x, y, sDisc, 0x26242a);
        Shape(x, y, sCross, 0x8fb4ff);
        return GLYPH;
    case INPUT_LOOK_CIRCLE:
        Shape(x, y, sDisc, 0x26242a);
        Shape(x, y, sCircle, 0xff7a6e);
        return GLYPH;
    case INPUT_LOOK_SQUARE:
        Shape(x, y, sDisc, 0x26242a);
        Shape(x, y, sSquare, 0xf0a0dc);
        return GLYPH;
    case INPUT_LOOK_TRIANGLE:
        Shape(x, y, sDisc, 0x26242a);
        Shape(x, y, sTriangle, 0x6fe0b0);
        return GLYPH;
    case INPUT_LOOK_LETTER: {
        const char *at = strchr("ABXY", look.name[0]);
        Shape(x, y, sDisc, look.coloured && at ? letterFaces[at - "ABXY"] : PAD_FACE);
        Say(x + 2, y + 2, look.name, 0xffffff);
        return GLYPH;
    }
    case INPUT_LOOK_ARROW:
        if (look.key) {
            Box(x + 1, y, GLYPH - 2, GLYPH, KEY_FACE);
            Box(x, y + 1, GLYPH, GLYPH - 2, KEY_FACE);
        }
        Arrow(x, y, look.way, look.key ? KEY_INK : 0xf0e4c8);
        return GLYPH;
    default:
        return Cap(x, y, look.name, look.key ? KEY_FACE : PAD_FACE, look.key ? KEY_INK : PAD_INK);
    }
}

/* Any direction: the d-pad. */
static float AnyWay(float x, float y)
{
    Box(x + 4, y + 1, 3, 9, 0xf0e4c8);
    Box(x + 1, y + 4, 9, 3, 0xf0e4c8);
    return GLYPH;
}

/* The direction the player presses for one the motion graph names, undoing what the game does to the pad: turned for
 * the first-person view (ROTATE_DPAD_POV, src/fighter.c), then reversed for player two (REVERSE_DPAD,
 * src/combat_state.c). The computer's moves are shown as player one would do them. */
static unsigned Pressed(int player, unsigned step)
{
    unsigned way = step & (PADLup | PADLright | PADLdown | PADLleft);
    if (!way) {
        return step;
    }
    if (gPovModeEnabled == 1) {
        way = way == PADLup ? PADLleft : way >> 1;
    }
    if (player == 1) {
        way = way & (PADLup | PADLright) ? way << 2 : way >> 2;
    }
    return way;
}

static int IsWay(int step)
{
    return step == ANY || (step & (PADLup | PADLright | PADLdown | PADLleft)) != 0;
}

/* A step of an input, and a plus before a button pressed with a direction or while running. */
static float Step(float x, float y, int player, int step, int before)
{
    if (step == OR) {
        Say(x, y + 2, "/", 0x8c8272);
        return x + 8;
    }
    if (before && before != OR && ((IsWay(before) && !IsWay(step)) || (before == PADL1 && IsWay(step)) ||
                                   (before == PADR1 && step == ANY))) {
        Say(x - 1, y + 2, "+", 0x8c8272);
        x += 7;
    }
    return x + 2 + (step == ANY ? AnyWay(x, y) : Button(x, y, player, Pressed(player, (unsigned)step)));
}

/* -- the page ---------------------------------------------------------------------------------------------------- */

static int SideRows(int side)
{
    int i, own = 0;
    for (i = 0; i < sMoveCount[side]; i++) {
        own |= sMoves[side][i].own;
    }
    return sMoveCount[side] + own; /* with the heading over the character's own */
}

static void DrawSide(int side, float left)
{
    static const char *const heights[3] = {"High", "Mid", "Low"};
    static const Uint32 tints[3] = {0xe0a080, 0xd8cc90, 0x90b8d0};
    int player = gFighters[side].isCpu ? 0 : side;
    int i, k, line = -sScroll, ownShown = 0;
    Say(left, TOP - 22, sNames[side], 0xffe6c0);
    Box(left, TOP - 11, SIDE_W, 1, 0xaa281e);
    for (i = 0; i < sMoveCount[side]; i++) {
        const Move *m = &sMoves[side][i];
        float y = TOP + ROW * (float)line, x = left;
        if (m->own && !ownShown) {
            ownShown = 1;
            if (line >= 0 && line < ROWS) {
                Say(left, y + 2, "THIS CHARACTER'S", 0xe8b848);
            }
            line++;
            y += ROW;
        }
        if (line >= 0 && line < ROWS) {
            for (k = 0; k < m->count; k++) {
                x = Step(x, y, player, m->steps[k], k ? m->steps[k - 1] : 0);
            }
            if (m->height < 3) {
                Say(left + SIDE_W - 8 * (float)strlen(heights[m->height]), y + 2, heights[m->height],
                    tints[m->height]);
            }
        }
        line++;
    }
    if (!sMoveCount[side]) {
        Say(left, TOP + 2, "No moves in this stance", 0x8c8272);
    }
}

static void DrawCommon(float left)
{
    int i, k;
    Say(left, TOP - 22, "EVERY WEAPON", 0xffe6c0);
    Box(left, TOP - 11, MIDDLE_W, 1, 0xaa281e);
    for (i = 0; i < COMMON_COUNT; i++) {
        const Common *c = &sCommon[i];
        float y = TOP + ROW * (float)i, x;
        int heading = c->steps[0] == 0;
        Say(left, y + 2, c->name, heading ? 0xa89c88 : 0xe0d6c4);
        if (heading) {
            continue;
        }
        for (x = left + 8 * (float)strlen(c->name) + 6, k = 0; k < 7 && c->steps[k]; k++) {
            x = Step(x, y, sViewer, c->steps[k], k ? c->steps[k - 1] : 0);
        }
    }
}

void MovePageDraw(SDL_Renderer *draw, float width, float height)
{
    char line[64];
    int i, rows = SideRows(0) > SideRows(1) ? SideRows(0) : SideRows(1);
    SDL_FRect panel = {2, 2, width - 4, height - 4};
    sDraw = draw;
    SDL_SetRenderDrawColor(draw, 0, 0, 0, 232);
    SDL_RenderFillRect(draw, &panel);
    Box(2, 2, width - 4, 2, 0xaa281e);
    Box(2, height - 4, width - 4, 2, 0xaa281e);
    SDL_SetRenderScale(draw, 2, 2);
    Say((width - 16 * 9) / 4, 5, "MOVE LIST", 0xebdcbe);
    SDL_SetRenderScale(draw, 1, 1);
    for (i = 0; i < 3; i++) {
        float x = width / 2 - 168 + 112 * (float)i;
        if (i == sStance) {
            Box(x, 29, 110, 12, 0x781c14);
        }
        Say(x + (110 - 8 * (float)strlen(sStanceNames[i])) / 2, 31, sStanceNames[i], i == sStance ? 0xfff0dc : 0x8c8272);
    }
    DrawSide(0, COLUMN_LEFT);
    DrawCommon(COLUMN_MIDDLE);
    DrawSide(1, COLUMN_RIGHT);
    {
        float x = 10, y = height - 19;
        x = Button(x, y, sViewer, PADLleft) + x + 2;
        x = Button(x, y, sViewer, PADLright) + x + 6;
        Say(x, y + 2, "Stance", 0xb4a892);
        x += 8 * 6 + 14;
        if (rows > ROWS) {
            x = Button(x, y, sViewer, PADLup) + x + 2;
            x = Button(x, y, sViewer, PADLdown) + x + 6;
            Say(x, y + 2, "More", 0xb4a892);
            x += 8 * 4 + 14;
        }
        x = Button(x, y, sViewer, PADRright) + x + 6;
        Say(x, y + 2, "Back", 0xb4a892);
        snprintf(line, sizeof(line), "High, Mid, Low: where the last blow goes");
        Say(width - 10 - 8 * (float)strlen(line), y + 2, line, 0x8c8272);
    }
}

/* -- the game's side --------------------------------------------------------------------------------------------- */

int PcMoveList(int stance, int scroll, int viewer)
{
    static unsigned lastLooks;
    unsigned looks = InputPromptLooks();
    int side, most;
    int fresh = !sUntil || stance != sStance;
    if (fresh) {
        sStance = stance;
        for (side = 0; side < 2; side++) {
            const Fighter *f = &gFighters[side];
            const char *who = (unsigned)f->characterClass < FIGHTER_CLASS_COUNT ? sClassNames[f->characterClass] : NULL;
            sMoveCount[side] = MoveListBuild(side, stance, sMoves[side]);
            if (!sMoveCount[side] && stance != 1 && f->weaponId == WEAPON_ID_GUN) {
                sMoveCount[side] = MoveListBuild(side, 1, sMoves[side]); /* it has one stance */
            }
            snprintf(sNames[side], sizeof(sNames[side]), "%s, %s", who ? who : "Boss",
                     (unsigned)f->weaponId < sizeof(sWeaponNames) / sizeof(sWeaponNames[0])
                         ? sWeaponNames[f->weaponId] : "no weapon");
        }
    }
    most = (SideRows(0) > SideRows(1) ? SideRows(0) : SideRows(1)) - ROWS;
    most = most < 0 ? 0 : most;
    scroll = scroll > most ? most : scroll;
    if (fresh || scroll != sScroll || viewer != sViewer || looks != lastLooks) {
        sChanged = 1;
    }
    sScroll = scroll;
    sViewer = viewer;
    lastLooks = looks;
    sUntil = SDL_GetTicksNS() + (Uint64)SHOWN_MS * 1000000ull;
    return most;
}

void PcMoveListClose(void)
{
    if (sUntil) {
        sUntil = 0;
        sChanged = 1;
    }
}

int MovePageShown(void)
{
    if (sUntil && SDL_GetTicksNS() > sUntil) {
        PcMoveListClose();
    }
    return sUntil != 0;
}

int MovePageChanged(void)
{
    int changed = sChanged;
    sChanged = 0;
    return changed;
}
