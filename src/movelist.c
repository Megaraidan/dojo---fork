/* The moves of a fighter's weapon, found by walking the motion graph from a stance (movelist.h).
 *
 * A placement (MotionPlacement) lists the inputs it answers and the placement each leads to. Every attack reached
 * from the stance's standing placement is a move, and the inputs on the shortest way to it are how it is done. Left
 * out: what every weapon has (running, ducking, guarding, changing stance), which the overlay lists by itself. */

#include <stdlib.h>
#include <string.h>
#include <libetc.h>
#include "fighter.h"
#include "motion_file.h"
#include "movelist.h"

extern Fighter gFighters[2];

#define DPAD       (PADLup | PADLright | PADLdown | PADLleft)
#define SHIFTS     (PADR1 | PADR2)
#define CLIPS_MAX  1024
#define NODES_MAX  1024
#define ARCHIVE_LO 0x8014C000u /* the motion archive's fixed address (MOTION_FILE) */
#define ARCHIVE_HI 0x80200000u

enum { EDGE_PRESSED, EDGE_RELEASED, EDGE_HELD, EDGE_NOT_HELD };

typedef struct Node {
    const MotionPlacement *at;
    Move way;             /* the inputs so far, and the last attack's clip */
    unsigned char struck; /* an attack is under way: what follows by itself belongs to it */
} Node;

/* Not on the stack: the game's is small, and this runs on it. */
static Node sNodes[NODES_MAX];
static int sNodeCount;
static const MotionPlacement *sStances[3];

static int InArchive(const void *p)
{
    unsigned a = (unsigned)p;
    return a >= ARCHIVE_LO && a < ARCHIVE_HI - sizeof(MotionPlacement) && (a & 3) == 0;
}

static const AnimInfo *Clip(const MotionPlacement *p)
{
    const AnimInfo *info = MOTION_FILE->animInfo + (p->animClipId - 1);
    return p->animClipId >= 1 && p->animClipId <= CLIPS_MAX && InArchive(info) ? info : NULL;
}

/* A trigger of the list, or 0 at its end. The katana's high stance has an entry with no end to its list, which runs
 * into the placement after it: a mask that isn't one button, or that leads nowhere, ends the list too. */
static int TriggerValid(const MotionTrigger *t)
{
    unsigned button = t->mask & 0xffff;
    return InArchive(t) && button != 0 && (button & (button - 1)) == 0 && InArchive(t->next) && Clip(t->next);
}

static void FindStances(const MotionPlacement *middle)
{
    const MotionTrigger *t;
    sStances[0] = sStances[2] = NULL;
    sStances[1] = middle;
    for (t = middle->triggers; TriggerValid(t); t++) {
        int button = t->mask & 0x3ffff;
        if (button == PADR1 && InArchive(t->next->nextPlacement)) {
            sStances[0] = t->next->nextPlacement;
        } else if (button == PADR2 && InArchive(t->next->nextPlacement)) {
            sStances[2] = t->next->nextPlacement;
        }
    }
}

static int Seen(const MotionPlacement *p)
{
    int i;
    for (i = 0; i < 3; i++) {
        if (p == sStances[i]) {
            return 1;
        }
    }
    for (i = 0; i < sNodeCount; i++) {
        if (p == sNodes[i].at) {
            return 1;
        }
    }
    return 0;
}

static int Known(const Move *moves, int count, int clip)
{
    while (count > 0) {
        if (moves[--count].clip == clip) {
            return 1;
        }
    }
    return 0;
}

/* Takes the placement `p`, reached by `way`, into the walk; a new attack there is a move. */
static int Enter(const MotionPlacement *p, const Move *way, int struck, Move *moves, int count)
{
    const AnimInfo *info = Clip(p);
    /* ducking, then jumping or throwing dirt: every weapon's, whatever follows */
    int common = way->count > 2 && way->steps[0] == PADLright && way->steps[1] == PADR2 &&
                 (way->steps[2] == PADR1 || way->steps[2] == PADR2);
    int attack = info->type == FIGHTER_ACTION_ATTACK || info->type == FIGHTER_ACTION_SPECIAL;
    Node *node;
    if (sNodeCount == NODES_MAX) {
        return count;
    }
    node = &sNodes[sNodeCount++];
    node->at = p;
    node->way = *way;
    node->struck = struck || attack;
    if (attack && !struck && count < MOVES_MAX && (!common || way->own) && !Known(moves, count, p->animClipId)) {
        moves[count] = *way;
        moves[count].clip = p->animClipId;
        moves[count].height = info->flags & ANIM_FLAG_STANCE_MASK;
        count++;
    }
    return count;
}

/* The order of the list: the face buttons before the directions, each move followed by what it leads to, and the
 * character's own moves last. */
static int Rank(unsigned button)
{
    static const unsigned short order[] = {PADRup, PADRright, PADRdown, PADLright, PADLleft, PADLup, PADLdown,
                                           PADR1, PADR2};
    int i;
    for (i = 0; i < (int)(sizeof(order) / sizeof(order[0])) && order[i] != button; i++) {
    }
    return i;
}

static int Compare(const void *a, const void *b)
{
    const Move *x = a, *y = b;
    int i;
    if (x->own != y->own) {
        return x->own - y->own;
    }
    for (i = 0; i < x->count && i < y->count; i++) {
        if (x->steps[i] != y->steps[i]) {
            return Rank(x->steps[i]) - Rank(y->steps[i]);
        }
    }
    return x->count - y->count;
}

int MoveListBuild(int player, int stance, Move *moves)
{
    const Fighter *fighter = &gFighters[player];
    const MotionPlacement *start;
    Move way;
    int i, count = 0;

    if ((unsigned)fighter->weaponPairSlot > 1 || (unsigned)fighter->characterClass >= FIGHTER_CLASS_COUNT) {
        return 0;
    }
    start = MOTION_FILE->startPlacements[fighter->weaponPairSlot];
    if (!InArchive(start)) {
        return 0;
    }
    FindStances(start);
    start = sStances[stance];
    if (!start) {
        return 0; /* the gun has one stance */
    }
    memset(&way, 0, sizeof(way));
    sNodeCount = 1;
    sNodes[0].at = start;
    sNodes[0].way = way;
    sNodes[0].struck = 0;

    /* Breadth first, so each is found by its shortest input. */
    for (i = 0; i < sNodeCount; i++) {
        const Node *node = &sNodes[i];
        const MotionTrigger *t, *earlier;
        for (t = node->at->triggers; TriggerValid(t); t++) {
            unsigned button = t->mask & 0xffff;
            int edge = t->mask >> MOTION_TRIGGER_EDGE_SHIFT & MOTION_TRIGGER_EDGE_MASK;
            unsigned classes = (unsigned)t->mask >> MOTION_TRIGGER_CLASS_SHIFT;
            int letGo = edge == EDGE_RELEASED || edge == EDGE_NOT_HELD;
            if (classes && !(classes >> fighter->characterClass & 1)) {
                continue;
            }
            /* Only the first that answers the same input is ever taken: one for some characters, then the rest's. */
            for (earlier = node->at->triggers; earlier < t; earlier++) {
                unsigned who = (unsigned)earlier->mask >> MOTION_TRIGGER_CLASS_SHIFT;
                if ((earlier->mask & 0x3ffff) == (t->mask & 0x3ffff) &&
                    (!who || (who >> fighter->characterClass & 1))) {
                    break;
                }
            }
            if (earlier < t || (button & (PADL1 | PADRleft | PADselect)) || Seen(t->next) ||
                ((button & SHIFTS) && (Clip(t->next)->flags & ANIM_FLAG_FIXED_SPEED))) {
                continue; /* (the last: a change of stance) */
            }
            way = node->way;
            if (!letGo) {
                if (way.count == MOVE_STEPS) {
                    continue;
                }
                way.steps[way.count++] = (unsigned short)button;
            }
            if (classes && !(button & DPAD)) {
                way.own = 1; /* (the directions' are walks that only look different) */
            }
            count = Enter(t->next, &way, letGo && node->struck, moves, count);
        }
        if (InArchive(node->at->nextPlacement) && Clip(node->at->nextPlacement) && !Seen(node->at->nextPlacement)) {
            way = node->way;
            count = Enter(node->at->nextPlacement, &way, node->struck, moves, count);
        }
    }
    qsort(moves, (size_t)count, sizeof(*moves), Compare);
    return count;
}
