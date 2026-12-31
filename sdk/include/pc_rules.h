/* The port's optional rules (port/src/substep.c holds them): changes to the game the player turns on, each off
 * by default, so that off is the console's game exactly. The game's code tests them under TARGET_PC. Quick play is
 * always the console's game, whatever its players have on.
 *
 * They change the simulation, so both machines of an online match must agree: each holds there only when both
 * players have it on (online.c), and replays and watched matches carry them. Offline they follow the settings
 * (host.c). */

#ifndef PC_RULES_H
#define PC_RULES_H

#define PC_RULE_FIX_BUGS 1 /* the original game's bugs fixed (docs/findings.md has each) */
#define PC_RULE_EXTRAS   2 /* what the disc holds that play never reached: Stage 18, the two-player Continue */
#define PC_RULE_JP_BLOOD 4 /* the Japanese release's semi-transparent amber blood */
/* The mods. The select screens are made for them as they open, so offline a change waits for the main menu. */
#define PC_RULE_BOSSES   8  /* Katze and the five bosses on VS's character select, with their own weapons */
#define PC_RULE_COSTUMES 16 /* square on the character select changes to a character's other costume */
#define PC_RULE_ARENAS   32 /* a second page of arenas in VS */
#define PC_RULE_FAST_LOADING 64 /* the disc's files read at once, not at the console drive's speed */
#define PC_RULE_MODS     (PC_RULE_BOSSES | PC_RULE_COSTUMES | PC_RULE_ARENAS | PC_RULE_FAST_LOADING)
#define PC_RULE_ALL      127 /* (a watched match's packets have 8 bits for them: online.c) */

extern int g_pcRules;

/* How the character select looks, from the settings: each player's own, so it needs no online agreement. */
extern int g_charSelectLayout; /* with the bosses (PC_BOSSES): */
#define CHAR_SELECT_LAYOUT_MODE1 0 /* their icons small, under the others */
#define CHAR_SELECT_LAYOUT_MODE2 1 /* all twelve three quarters the size, and the figures further off */
extern int g_customPortraits; /* an art pack's portraits (pc_art.h) with the story costumes */

#define PC_FIX_BUGS (g_pcRules & PC_RULE_FIX_BUGS)
#define PC_EXTRAS   (g_pcRules & PC_RULE_EXTRAS)
#define PC_JP_BLOOD (g_pcRules & PC_RULE_JP_BLOOD)
#define PC_BOSSES   (g_pcRules & PC_RULE_BOSSES)
#define PC_COSTUMES (g_pcRules & PC_RULE_COSTUMES)
#define PC_ARENAS   (g_pcRules & PC_RULE_ARENAS)
#define PC_FAST_LOADING (g_pcRules & PC_RULE_FAST_LOADING)

#endif
