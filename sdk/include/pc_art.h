/* Pictures the select screen's mods can show, which are not in this repository: the player puts an art pack's
 * files in the art folder (port/src/art.c). Only ever drawn: nothing of them is simulation state, so players with
 * and without them can meet online. */
#ifndef PC_ART_H
#define PC_ART_H

/* The picture data of that name, exactly `bytes` long, or NULL when the player hasn't its whole set. */
const unsigned short *PcArt(const char *name, int bytes);

#endif
