# Custom Portraits

Alternative character portraits + matching color-coded vertical kanji plaques
for every character-select mode, generated from
`source/story_mode_portait_2.0.png` (the Story Mode 2.0 sheet under
`Custom Texutres and Images/Story Mode portait 2.0/`). Note the sheet's
left-to-right order (Tatsumi, Red Shadow, Black Lotus, Mikado, Kannuki,
Utsusemi) differs from the in-game slot order (Red Shadow, Tatsumi, Mikado,
Black Lotus, Utsusemi, Kannuki): the generator places each sheet column at
its character's slot — plaques exactly like portraits, so every character
keeps their own nameplate pairing (Kannuki's plaque is 風門 on this sheet).
The legacy sheet remains at `source/alternative_portraits.png` as a fallback.

## Mode gate

The custom sheet is uploaded in **all** character-select modes
(`UploadCustomPortraits(selectMode, …)` in `select_scene.c`, called right
after the three `LoadTimGroup` uploads; the gate lists all eight
`SelectGameMode` values explicitly). Which portrait a slot shows follows
the character's **effective model bank** (`gSelectCostumeBank ^ opposite
bit`, the same expression the 3D model uses): story bank → custom sheet,
VS bank → vanilla snapshot (see sync below). Defaults per mode:

| Play mode | Select mode | Default bank | Default portrait |
| --- | --- | --- | --- |
| Story / Challenger / Slash | `STORY`, `STORY_CHALLENGER`, `SLASH` | story | **custom** |
| VS / VS-Katze / POV VS | `VS`, `VS_KATZE`, `POV_VS` | VS | vanilla |
| Practice/Training | `PRACTICE` | VS | vanilla |
| Link | `LINK_VS` | VS | vanilla |

The vanilla-row boss portraits/badges (Bosses Select, pages (704,256) /
(768,256)) are a separate set and are unaffected; Character Select Layouts
Mode 2 scales the same vanilla-row rects, so the custom sheet composes with
it unchanged.

## How it works

- `InitCharacterSelectScene` re-uploads the disc TIM groups on **every**
  visit, so the mod simply overwrites the portrait/badge rects and CLUT
  rows **128–133 (portraits) / 134–139 (badges)** on page **(896,256)**
  after those uploads. No restore path is needed: the helper captures the
  visit's vanilla pixels/CLUTs first (for the Square-toggle swap below),
  and the next visit's TIM upload restores vanilla fresh anyway.
- Same VRAM rects and CLUT rows as vanilla ⇒ **no UV/tpage/CLUT swaps** and
  no changes to `select_ui.c`. This mod never edits the lines inside
  `ApplyCharSelectLayout` that Character Select Layouts touches, and its
  hunks anchor on context that is identical in every mod configuration
  (the `gSelectAnimations` declaration, the three `LoadTimGroup` lines, and
  `UpdateCharacterSelectFrame`), so it composes cleanly when applied after
  Character Select Layouts (sorted-name order in `launcher.pyw`). It works
  with Bosses Select enabled or disabled.
- **Model/costume sync:** the init call forces the upload.
  `UpdateCharacterSelectFrame` re-runs the helper every frame after the
  menu update, token-cached on (select mode, costume bank, opposite-costume
  bits, last-toggle sides). Square (Parry) flips `gSelectOppositeCostume[side][characterId]`
  and reloads the 3D model with the other costume bank; the same frame the
  helper re-uploads and that slot switches portrait set to match the model:
  story-bank model → custom sheet, VS-bank model → **vanilla portrait**
  (captured from VRAM at init, before the first overwrite; badges stay
  custom in both states). Hence Story/Slash start custom (Square → vanilla)
  while VS/Practice/Link/POV start vanilla (Square → custom). The portrait
  row is shared by both players, so a slot follows the side that toggled
  that character **most recently** (`gSelectLastToggleSide[char]`, reset to
  0 on scene init and tracked by watching the opposite-costume bits flip —
  `ToggleSelectOppositeCostume` itself is not patched, since it doesn't
  exist in Custom-only builds), never a bitwise OR of both sides. Plain
  frames are a no-op. The gate above still applies at every call.
- Assets: sheet cells are used at their **original framing** — resized
  directly to the vanilla 84×46 slot with no reframing, extension, or fill,
  and no grading of any kind (no autocontrast, lift, gamma, or saturation
  changes), so the sheet's colors go straight into the median-cut palette
  (RGB555 rounds to nearest). The vertical plaque's overlap of the left
  ~32px is left as authored. Plaques are resized whole to 40×54. Each image
  is median-cut quantized to 15 colors (CLUT index 0 reserved), badge
  borders forced to the darkest entry. The generator's boss pass likewise
  restores the Boss row's original windows (Mode 1: rows 72–155 → 84×28
  with its own fresh palette; Mode 2: the original 120px windows → 84×46,
  nearest-mapped to those same shared CLUTs). No new CLUT rows, no new
  VRAM pages.

## Regenerating

Drop a PNG at `source/story_mode_portait_2.0.png` (top row: six portraits
left→right Tatsumi, Red Shadow, Black Lotus, Mikado, Kannuki, Utsusemi;
bottom row: the six matching plaques in the same column order; the seventh
template cells — the red 壱 cell and the frame cell — are ignored; an
explicit path may be passed as the script argument), then:

```
python gen_custom_portraits.py
```

This rewrites `custom_portraits_arrays.inc`, `custom_portraits.patch`, the
Boss Mode 1/Mode 2 arrays in the Bosses Select / Character Select Layouts
patches, and `previews/*.png` (the quantized art rendered through its
CLUTs). Re-apply mods and rebuild from the launcher afterwards.

## Files

- `custom_portraits.patch` — the mod (3 hunks in `src/select_scene.c`)
- `custom_portraits_arrays.inc` — generated arrays, for inspection
- `gen_custom_portraits.py` — generator (sheet → arrays + patch + previews)
- `source/story_mode_portait_2.0.png` — current source sheet (Story Mode 2.0)
- `source/alternative_portraits.png` — legacy sheet (fallback only)
- `previews/` — generated previews
