/* The port's menus and prompts for the game's own screens (port/src/overlay.c draws them over the game's
 * picture). The game calls them every frame it wants them shown; they vanish when it stops. Not state: they
 * only draw. */

#ifndef PC_GAMEUI_H
#define PC_GAMEUI_H

/* A list of choices with the cursor on one. */
void PcGameMenu(const char *title, const char *const *items, int count, int cursor);
/* A bar that fills as a button is held, 0 to 100, with what the hold will do. */
void PcGameHold(int percent, const char *what);

/* The move list, over the whole picture: `stance` 0 high, 1 middle, 2 low; `scroll` the first line shown; `viewer` the
 * player (0 or 1) whose buttons the common moves are shown with. Returns the furthest it scrolls. */
int PcMoveList(int stance, int scroll, int viewer);
void PcMoveListClose(void);

/* Whether to go from power-on straight to the main menu, past the splash and the opening (the player's setting). Never
 * while online play prepares its start, which every machine must reach the same way. */
int PcSkipTitles(void);

#endif
