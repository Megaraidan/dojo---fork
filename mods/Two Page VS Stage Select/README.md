# Two-Page VS Stage Select

When the base **Extras** rule (`PC_EXTRAS`) is on, VS arena select uses two eight-slot pages.
Page one is unchanged. With Extras off, page one renders normally and a saved page-two
selection is reset to the first arena.

## Page 2

- **DESERTED CASTLE** — `stage = 18` (`S18.DAT`); this renames the existing Hidden Stage extra.
- **CASTLE GROUNDS** — `stage = 10`, `gVsOpenWorld = 1`, `gPortalCooldown = 0`,
  `gPortalDisarmed = 0`; this renames the existing Open World extra.
- **DOJO** — `stage = STAGE_ID_SLASH` (`S20.DAT`); this reuses the Slash-mode arena in VS.
- **HELIPAD** — `stage = 11` (`S11.DAT`); stage-11 props, lighting, spawn, sound, and walls are reused.
- **GRAVEYARD** — `stage = 13` (`S13.DAT`); matching-source Tsubame arena; no snow is implied.
- **WARRIOR'S DWELLING** — `stage = STAGE_ID_WARRIORS_DWELLING` (`21`, `S21.DAT`);
  **non-POV VS only**, with `PC_EXTRAS`. POV's separate original list is unchanged; in POV only
  this last page-2 row is omitted. Existing stage-21 spawn pairs are used unchanged.

## Controls

- `LEFT` / `RIGHT` move between columns in the current page, clamping at short right columns.
- `DOWN` at either bottom row of page one opens page two, preserving a valid column and clamping
  when page two has at most four entries.
- `UP` at the top row of page two returns to the corresponding bottom row of page one.
- `1/2`, `2/2`, and triangle arrows indicate paging. `DrawFormattedText` has no native
  up/down arrow glyph; `DrawStagePageArrow` draws a `POLY_F3`.
- Navigation happens only in `SELECT_STAGE_NAVIGATE`; transitions are inert in
  `SELECT_STAGE_CONFIRM_DELAY`.

The selection remains the existing linear `gSelectStageIndex`: page one `0..7`; page two
`8..13` in non-POV VS and `8..12` in POV with `PC_EXTRAS`; `page = stageIndex / 8`,
`local = stageIndex % 8`. **Story mode keeps its separate arena scheduling and eight-stage layout;
nothing in Story is changed.** No new paging state, `renderType`, VRAM, or disc data is added.

## Rendering

The PC renderer draws in call order. On custom rows the name (`DrawFormattedText`) is added
**before** `gStageSelectRowPlateSprite`, so the name renders over the plate; standard rows keep
their original name-then-plate order. The **Select Arena Fix** mod inverts the correct order and
must stay disabled; it is not a fix.

## Dojo (stage 20)

- **Spawn:** VS spawn pairs match Slash mode — P1 `(0,0,0)`, first enemy `(0,0,5000)`.
- **Walls:** weapon wall strikes are skipped on this stage (as on Slash); floor collision,
  corridor walls at |x| ~= 3200-4800, and the walkable lane are unchanged.
- **Clear/sky:** `gStageSkyClearRgb[20]` is no longer black; stage-20 clear/fog uses it for
  both daytime and night so an opening is not a black skybox.

Runtime `PC_EXTRAS`, match initialization, online agreement, replay, and rollback rules are
unchanged. Disable or remove this patch and rebuild to restore vanilla; the separate **Select
Arena Fix** mod must also remain disabled.
