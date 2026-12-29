# Character Select Layouts

Two character-select layout modes, switched live from a single setting
(`char_select_layout` in `dojo.ini`: `mode1` / `mode2`):

- **Mode 1 — Smaller Boss Icons (baseline, default).** The current layout:
  vanilla row at y152 (frames 100x57), boss row at y212 (frames squashed to
  100x28, portraits 84x23 inset, badges 40x32 protruding upward), showcase
  camera at 1.0x. This is exactly the pre-mod behavior.
- **Mode 2 — Shrunk Icons for All + Camera Pullback.** Uniformly shrinks the
  icon field (both rows) to the 0.75x bottom-stacked layout below, stacks
  the 32x57 side borders per row, and pulls the select camera back 1.30x
  (character/weapon phases only). Implemented in `ApplyCharSelectLayout`
  (`select_ui.c`) + the camera apply site (`select_scene.c`); every rect is
  rewritten per frame and restored to Mode 1 values outside Mode 2, so F1
  switching is live.

## Mode scoping (decision)

Both modes apply **strictly in VS, non-POV**
(`PC_EXTRAS && gPlayMode == PLAY_MODE_VS && gPovModeEnabled == 0`), matching
the Bosses Select slot gate (`SelectCharSlotCount()` in `select_ui.c`).
Everywhere else (Story, Slash, POV, Practice/Training, Link) the accessor
returns Mode 1, i.e. the vanilla screen. Rationale: boss slots only exist
in that VS subset; Story/Practice/Slash have their own one-player screens
and cursor encodings (the Practice CPU `slot+7` encoding depends on the
vanilla slot count), so shrinking those screens would be a separate design.

## Switching and persistence

- **Launcher:** "Character select layout (VS only)" dropdown in the Game
  section; writes `char_select_layout` to `dojo.ini` (like the other options).
- **In-game F1 overlay:** "Char select layout" row on the Options page.
  Cycling it updates the live value the game reads per frame
  (`g_charSelectLayout`, declared in `pc_rules.h`, synced from the setting
  in `settings.c`) and saves to `dojo.ini` when the overlay closes — no
  restart needed. It is presentation-only (screen rects + camera
  translation), so unlike the PC rules it needs no online agreement.
- The plumbing (host setting, overlay row, launcher dropdown) is core; this
  mod patch is only the decomp side. With the mod disabled the setting is
  simply inert.

## Mode 2 layout analysis (as implemented)

Current geometry (Mode 1, from `select_ui.c`):

| Element | Vanilla row | Boss row |
| --- | --- | --- |
| Slot pitch / x0 | 96, x = 32 + 96i | same |
| Frame rect (`gCharSelectSlotFrameSprites.rects`) | 100x57 @ y152 | 100x28 @ y212 |
| Portrait | 84x46 @ (slotX+8, 156) | 84x23 @ (slotX+8, 214) |
| Badge | 40x54 @ (slotX, 140) | 40x32 @ (slotX, 201) |
| Slot positions (`gCharSelectSlotPositions`) | (slotX, 152) | (slotX, 212) |
| Cursors | P1 100x57 @ slot pos; P2/CPU 44x26 tag @ slotX+56 + 100x57 frame | same rects |

- **Shrink:** scale screen rects only — UVs, texture pages and CLUTs are
  untouched, so there are no VRAM/CLUT collisions by construction (the one
  hazard found earlier, CLUT rows overlapping the stage-name atlas, stays
  avoided). A clean integer scale is 0.75: pitch 72, field x0 = 102
  (6 slots x 75px frames, symmetric margins), both frames 75x40 (the boss
  row gets the full-height frame instead of Mode 1's squashed 28px row),
  portraits 63x35 in both rows at frame+3 inset, bottom inset 2 (boss:
  dedicated Mode 2 full-head set uploaded to (768,256) at init, quantized
  to the existing CLUTs 348-359; the helper swaps boss portrait/badge
  UVs+tpage between the (704,256) Mode 1 set and the (768,256) Mode 2 set
  per frame), badges 30x41 in both rows (boss badges likewise from the
  dedicated 40x54 Mode 2 textures).
  Rows stack flush above the speed/power band: boss frame y177 (bottom 217
  = band top, zero gap), vanilla frame y137 abutting it, band y217 flush
  with the screen bottom. Badges protrude only ~5px above their frames
  (boss badge overlaps the row above by ~2px, modestly, as in Mode 1).
  Cursor rects scale with the frames (tag 44x26 → 33x20 at slotX+42, frame
  75x40). Name labels move up to y92 in Mode 2 (font x64/360 unchanged) to
  clear the raised badges. Side pieces abut the field exactly (left x70 =
  102-32, right x537 = field right edge), and the "Hold SELECT to go back"
  prompt returns in Mode 2 (the boss row no longer covers the bottom-left).
  The band pieces scale to the field width (x102..537, height 23) with the
  +速/+力 footer sprites scaled onto their black shaft ends (x173/424,
  y211, ~42x12) and drawn in Mode 2.
- **Side borders:** today the 32x57 pieces (`gCharSelectBottomFrameSprites`
  entries 2/3, page 896,256 UV (176,146)-(208,203) / mirrored, CLUT 146)
  flank only the vanilla row at (0,152) and (608,152); the boss row sits on
  the bottom-band pieces instead. Mode 2 stretches the existing pair into
  single continuous columns (y137..240, x = fieldX-32 and fieldRight) so
  both rows and the bottom corner read as one border with no seam; the
  side UVs are windowed (texture rows 0..34) so the piece's internal
  divider lands exactly on the band junction at y217; the right piece's
  U window is also inset 2 texels (207->205, 175->177) so hardware
  texture filtering at its edges only ever blends the piece's own
  texels, never the neighboring band texture's gold-trim columns.
- **Camera pullback:** the select camera is applied per frame in
  `UpdateCharacterSelectFrame` (`select_scene.c`): `gCameraNode.localMatrix.t`
  is set from disc keyframe track keys (`t = (-x, y, -z)`, rotation from the
  same keys; FOV fixed at 45). Scaling `t` uniformly by ~1.30 moves the
  camera radially out from the showcase origin: aim and elevation are
  preserved (rotation keys unchanged), the screen-space gradient backdrop
  is unaffected, and at every key distance (~3000 intro to ~6500 2P hold)
  the models (roots at ±900 from centre) stay well inside the frustum —
  no near/far clipping risk at 1.25x–1.35x. The pullback gates on
  Mode 2 + the VS scope above, and skips the stage phase.
- **Live switching:** all rects above are plain mutable globals rewritten
  per frame from `CharSelectLayoutMode()`, so an F1 change applies on the
  next frame with no re-init.

## Remaining work

- Tune the pullback around 1.25x–1.35x in-game (currently 13/10 in
  `select_scene.c`, one place).

## Variants

Two patch streams, selected by the launcher like the Opposite Costume
variants: `char_select_layouts_bosses.txt` when Bosses Select is enabled
(full two-row layout above), and `char_select_layouts.patch` otherwise
(vanilla-only: the single shrunk row at y166 over the same band, no boss
sprites). All three modes work in both variants; without Bosses Select the
screens simply have only the vanilla characters.

Disable or remove this patch and rebuild to restore the baseline; the
setting then simply has no effect.
