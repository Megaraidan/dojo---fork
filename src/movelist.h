/* The move list of the pause menu: what each fighter can do with their weapon, read from the motion archive the bout
 * has loaded (docs/systems/fighter.md in the decompilation), so it is the game's own for every weapon and character. */

#ifndef PORT_MOVELIST_H
#define PORT_MOVELIST_H

#define MOVE_STEPS 8  /* the longest input */
#define MOVES_MAX  48 /* the most moves a stance has room for (the discs' most is 23) */

typedef struct Move {
    unsigned short steps[MOVE_STEPS]; /* PadRead's masks in order; right is toward the opponent, left away */
    unsigned char count;
    unsigned char height; /* where the last blow goes: 0 high, 1 middle, 2 low */
    unsigned char own;    /* only some characters have it with this weapon */
    short clip;
} Move;

/* Player `player`'s moves from stance 0 high, 1 middle or 2 low, in the order to show them; returns how many. */
int MoveListBuild(int player, int stance, Move *moves);

#endif
