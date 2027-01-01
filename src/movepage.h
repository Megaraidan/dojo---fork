/* The pause menu's move list (PcMoveList, pc_gameui.h), drawn by the overlay. */

#ifndef PORT_MOVEPAGE_H
#define PORT_MOVEPAGE_H

#include <SDL3/SDL.h>

/* Whether the game wants the page shown now. */
int MovePageShown(void);
/* Whether it looks different since this was last asked. */
int MovePageChanged(void);
void MovePageDraw(SDL_Renderer *draw, float width, float height);

#endif
