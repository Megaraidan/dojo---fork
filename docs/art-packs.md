# Art packs

Other portraits and name plates for the character select screen (`custom_portraits`; F1, Mods, once a pack is
there). They follow the costume: the story costume shows the pack's portrait, the VS one the disc's.

**The pictures are not in this repository, and Dojo comes without any.** Put a pack's `.bin` files in Dojo's `art`
folder (the launcher's Settings tab, Open art folder) and start the game again.

The files (`src/art.c`) are 16-bit little-endian words as they go to video memory, six pictures in each. Pixels are
4-bit, four to a word, colour 0 transparent; `_cluts` are 16 colours of 15 bits a picture.

| Files | Size of a picture |
|---|---|
| `portraits`, `portrait_cluts` | 84x46 |
| `badges`, `badge_cluts` | 40x54 |
| `boss_portraits`, `boss_portrait_cluts` | 84x28 |
| `boss_badges`, `boss_badge_cluts` | 40x32 |
| `boss_portraits_large`, `boss_badges_large` (the same colours) | 84x46, 40x54 |

A set (the first two rows, or the last three) is used only when all of it is there. Without the bosses' the game
draws plain icons of its own for them.
