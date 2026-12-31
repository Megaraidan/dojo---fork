/* The check that two machines play the same game, whatever systems they run.
 *
 * The Windows and the Linux build run the same simulation from the same inputs, but lay it out differently in memory:
 * their save states differ wherever an address is kept, and in the padding between variables. So the machines of a
 * match don't compare whole states (SaveStateHashState) but what decides a fight, variable by variable and without the
 * addresses. Anything else that went differently shows in these soon after. To see where two builds' states differ,
 * tools/statediff.py compares every variable by name. */

#include <stddef.h>
#include <sys/types.h>
#include <libgte.h>
#include <libgpu.h>
#include "fighter.h"
#include "globals.h"
#include "main.h"
#include "pad.h"
#include "subweapon.h"
#include "host.h"
#include "psxport.h"
#include "memory.h"
#include "savestate.h"
#include "sharedstate.h"

extern SubWeaponSlot gSubWeaponSlots[SUB_WEAPON_MAX];
const unsigned long *PsxRandState(void);

/* The parts of a Fighter without addresses, from one field up to another. Left out besides them: aiScratch, which
 * holds one at times, and the pads' analog bytes, which a digital pad leaves unset (nothing reads them then). */
static const struct {
    uint16_t from, to;
} sFighterParts[] = {
#define PART(first, end) {offsetof(Fighter, first), offsetof(Fighter, end)}
    PART(aiOscAngle, aiPrevInput.analog),
    PART(aiAttackCounts, aiScriptPtr),
    PART(aiScriptButtons, aiScratch),
    PART(aiForceDefend, opponent),
    PART(side, currentInput.analog),
    PART(activeFrames, placement),
    PART(action, queuedPlacement),
    PART(motionJustChanged, prevPlacement),
    {offsetof(Fighter, lastSampledFrame), sizeof(Fighter)},
#undef PART
};

static uint64_t Add(uint64_t h, const uint8_t *state, const void *address, size_t size)
{
    const uint8_t *p = SaveStateFind(state, address, size);
    size_t i;
    if (!p) {
        HostFatal("sharedstate: %p isn't in the simulation", address);
    }
    for (i = 0; i < size; i++) {
        h = (h ^ p[i]) * 0x100000001B3ull;
    }
    return h;
}

uint64_t SharedGameIdentity(void)
{
    return DOJO_GAME_IDENTITY;
}

uint64_t SharedStateHash(const uint8_t *state)
{
    uint64_t h = 0xCBF29CE484222325ull;
    size_t i, side;
    for (side = 0; side < 2; side++) {
        for (i = 0; i < sizeof(sFighterParts) / sizeof(sFighterParts[0]); i++) {
            h = Add(h, state, (const uint8_t *)&gFighters[side] + sFighterParts[i].from,
                    (size_t)(sFighterParts[i].to - sFighterParts[i].from));
        }
    }
    h = Add(h, state, gSubWeaponSlots, sizeof(gSubWeaponSlots));
    h = Add(h, state, PsxRandState(), sizeof(unsigned long));
    h = Add(h, state, &gFrameCounter, sizeof(gFrameCounter));
    h = Add(h, state, &gGameState, sizeof(gGameState));
    h = Add(h, state, &gPlayMode, sizeof(gPlayMode));
    h = Add(h, state, &gMatchWinnerSide, sizeof(gMatchWinnerSide));
    return Add(h, state, &gPadState, offsetof(PadInputFrame, analog));
}

uint64_t SharedStartHash(const uint8_t *state)
{
    const uint32_t *ram = (const uint32_t *)SaveStateFind(state, g_psxRam, PSX_RAM_SIZE);
    uint64_t h = SharedStateHash(state) ^ DOJO_GAME_IDENTITY;
    size_t i;
    /* What the disc's files left in the console's memory. Drawing packets there link to the program's own variables
     * (24 bits, the packet's length above them), so a word's lower part doesn't count where it could be one: the
     * program begins at 0x400000 on every system. */
    for (i = 0; i < PSX_RAM_SIZE / 4; i++) {
        uint32_t word = ram[i];
        if ((word & 0xFFFFFF) >= 0x400000) {
            word &= 0xFF000000;
        }
        h = (h ^ word) * 0x100000001B3ull;
    }
    return h;
}
