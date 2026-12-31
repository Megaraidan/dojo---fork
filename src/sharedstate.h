/* What two machines playing one match compare, the same on every system (sharedstate.c). */

#ifndef PORT_SHAREDSTATE_H
#define PORT_SHAREDSTATE_H

#include <stdint.h>

/* The game's source this program was built from (CMakeLists.txt): players with another's can't meet. */
uint64_t SharedGameIdentity(void);
/* What the starting state of a match is, for the players to compare before one: the game's source this program was
 * built from (CMakeLists.txt), what that game has loaded from the disc by then, and SharedStateHash. */
uint64_t SharedStartHash(const uint8_t *state);
/* A hash of the fight in a saved state (0: as it is now): the fighters, the thrown weapons, the random numbers and the
 * game's clocks. */
uint64_t SharedStateHash(const uint8_t *state);

#endif
