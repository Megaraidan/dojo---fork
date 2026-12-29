"""Generator for the Custom Portraits mod.

Reads the Story Mode 2.0 sheet (source/story_mode_portait_2.0.png in this
folder, or the original under Custom Texutres and Images/Story Mode portait
2.0/; the legacy Alternative Portraits sheet still works as a fallback),
detects the six portrait cells (top row) and six kanji plaque cells (bottom
row), and emits:

  custom_portraits_arrays.inc  - 4bpp pixel + CLUT arrays (C source)
  custom_portraits.patch       - unified diff inserting them into
                                 decomp/src/select_scene.c (arrays+helper
                                 after gSelectAnimations, call right after
                                 the three LoadTimGroup uploads)
  previews/*.png               - the quantized art rendered through its CLUTs

Portraits keep the sheet cells' original framing: each detected cell is
resized directly to the 84x46 slot (no zoom/offset reframing, no extension,
no fills), and the vertical kanji plaque's overlap of the left ~32px is
left exactly as authored. No grading of any kind -- the sheet's colors go
straight into the median-cut palette (RGB555 conversion rounds to nearest,
the closest a PS1 CLUT entry can get). Plaques are resized whole to 40x54
(the same squash the Bosses Select badge set uses). Each image is
median-cut quantized to 15 colors; CLUT index 0 is reserved (0x0000) and
indices 1..15 carry the art. The same file's boss_pass() also regenerates
the Boss row arrays: Mode 1 from its original crop window with its own
fresh palette (Bosses Select), Mode 2 from its original 120px windows
nearest-mapped to those same CLUTs (rows 348-359 are shared by design).
The mod uploads these over the
vanilla portrait/badge rects and CLUT rows 128-133 / 134-139 on page
(896,256) in every character-select mode (Story, VS, Story Challenger,
POV VS, Practice, Link, Slash, VS with Katze), overwriting the disc TIM
upload of that visit. The upload helper is
re-run every frame from UpdateCharacterSelectFrame, token-cached on select
mode + costume bank + opposite-costume bits + last-toggle sides, so the
sheet stays in sync with character model / costume changes during select.
At init (before the
first overwrite) the helper captures the vanilla portrait pixels/CLUTs from
VRAM. Per slot it follows the effective model bank (costume bank ^
opposite-costume bit, exactly like the 3D model): story bank shows the
custom portrait, VS bank shows the captured **vanilla** one — so
Story/Slash start custom and Square switches to vanilla, while
VS/Practice/Link/POV start vanilla and Square switches to custom. Badges
stay custom in both states.

Usage: python gen_custom_portraits.py [sheet.png]
"""
import os
import re
import sys
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
_EXTERNAL_ROOT = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(HERE))),
    'Custom Texutres and Images')
EXTERNAL = os.path.join(_EXTERNAL_ROOT, 'Story Mode portait 2.0',
                        'Story Mode portait 2.0.png')
EXTERNAL_LEGACY = os.path.join(_EXTERNAL_ROOT, 'Alternative Portraits',
                               '7472785f-edc9-4957-bb6d-26dc51781836.png')

# Character order -- do not confuse the two:
#   SLOT_ORDER:  in-game / player-facing order; the array index the game's
#                portrait rect i (page (896,256)) uses.
#   SHEET_ORDER: left-to-right order on the Story Mode 2.0 sheet (both the
#                portrait row and the plaque row under it).
# Each sheet column is placed at its character's slot, for plaques exactly as
# for portraits, so every character keeps their own nameplate pairing; the
# 7th-column template cells (the red ichi cell on top, the frame cell below)
# are never read.
SLOT_ORDER = ['Red Shadow', 'Tatsumi', 'Mikado', 'Black Lotus', 'Utsusemi', 'Kannuki']
SHEET_ORDER = ['Tatsumi', 'Red Shadow', 'Black Lotus', 'Mikado', 'Kannuki', 'Utsusemi']
SHEET_TO_SLOT = {name: SLOT_ORDER.index(name) for name in SHEET_ORDER}

# No framing math and no grading: each sheet cell is resized directly to
# the slot (84x46), keeping the sheet author's framing and the intentional
# plaque overlap untouched.

PORTRAIT_W, PORTRAIT_H = 84, 46
BADGE_W, BADGE_H = 40, 54


def find_sheet():
    if len(sys.argv) > 1:
        return sys.argv[1]
    for candidate in (os.path.join(HERE, 'source', 'story_mode_portait_2.0.png'),
                      EXTERNAL,
                      os.path.join(HERE, 'source', 'alternative_portraits.png'),
                      EXTERNAL_LEGACY):
        if os.path.isfile(candidate):
            return candidate
    return EXTERNAL


def _runs(flags):
    out, s = [], None
    for i, v in enumerate(flags):
        if v and s is None:
            s = i
        if not v and s is not None:
            out.append((s, i - 1))
            s = None
    if s is not None:
        out.append((s, len(flags) - 1))
    return out


def find_cells(im):
    """Bounding boxes of the six portrait cells (top) and six plaque cells
    (below them), paired by sheet column.

    Detected per column (inked column runs over the full height, first six;
    the seventh column holds the template cells and is dropped), then split
    into stacked row runs inside each column and tightened to the ink. This
    follows the sheets' actual row gap instead of fixed band fractions --
    the Story Mode 2.0 sheet's rows sit at different heights than the legacy
    sheet's, and fixed bands would truncate the plaque tops / swallow them
    into the portrait crops. Reproduces the legacy sheet's boxes exactly."""
    W, H = im.size
    px = im.load()

    def ink(x, y):
        r, g, b = px[x, y]
        return min(r, g, b) < 210

    columns = [(x0, x1) for x0, x1 in
               _runs([any(ink(x, y) for y in range(H)) for x in range(W)])
               if x1 - x0 + 1 >= 80][:6]
    portraits, plaques = [], []
    for x0, x1 in columns:
        rows = [(y0, y1) for y0, y1 in
                _runs([any(ink(x, y) for x in range(x0, x1 + 1)) for y in range(H)])
                if y1 - y0 + 1 >= 40]
        if len(rows) < 2:
            continue
        for dest, (y0, y1) in ((portraits, rows[0]), (plaques, rows[1])):
            xs = [x for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)
                  if ink(x, y)]
            dest.append((min(xs), y0, max(xs) + 1, y1 + 1))
    if len(portraits) != 6 or len(plaques) != 6:
        raise SystemExit(f'cell detection failed: {len(portraits)} portraits, '
                         f'{len(plaques)} plaques')
    return portraits, plaques


def rgb555(r, g, b):
    # Round to nearest 5-bit channel (truncation systematically darkened
    # every channel by up to half a step -- a visible fidelity loss).
    v = (((r * 31 + 127) // 255) | (((g * 31 + 127) // 255) << 5) |
         (((b * 31 + 127) // 255) << 10))
    return v if v else 0x0001  # a 0x0000 CLUT entry reads as transparent


def edge_extend(cell, pad):
    """Edge-replicated side extension (boss slot-0 shift only; the added
    strip sits under the plaque in game)."""
    from PIL import ImageFilter
    w, h = cell.size
    out = Image.new('RGB', (w + 2 * pad, h))
    inset = 8
    left = cell.crop((inset, 0, inset + 1, h)).resize(
        (pad, h), Image.NEAREST).filter(ImageFilter.GaussianBlur(3))
    right = cell.crop((w - inset - 1, 0, w - inset, h)).resize(
        (pad, h), Image.NEAREST).filter(ImageFilter.GaussianBlur(3))
    out.paste(left, (0, 0))
    out.paste(cell, (pad, 0))
    out.paste(right, (pad + w, 0))
    return out


def quantize(crop, force_border=False):
    """Median-cut to 15 colors; returns (packed 4bpp words, 16-entry CLUT)."""
    q = crop.quantize(colors=15, method=Image.MEDIANCUT)
    pal = q.getpalette()[:15 * 3]
    clut = [0] + [rgb555(pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2])
                  for i in range(15)]
    W, H = crop.size
    idx = q.load()
    indices = [[idx[x, y] + 1 for x in range(W)] for y in range(H)]
    if force_border:
        lum = [sum(clut[i:i + 1]) for i in range(16)]
        lum = [((v & 31) * 1351 + ((v >> 5) & 31) * 2048 +
                ((v >> 10) & 31) * 696) for v in clut]
        dark = min(range(1, 16), key=lambda i: lum[i])
        for x in range(W):
            indices[0][x] = indices[H - 1][x] = dark
        for y in range(H):
            indices[y][0] = indices[y][W - 1] = dark
    words = []
    for row in indices:
        for x in range(0, W, 4):
            w = 0
            for k in range(4):
                w |= row[x + k] << (4 * k)
            words.append(w)
    return words, clut


def render_preview(words, clut, W, H, path, scale=3):
    def rgb(v):
        return ((v & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31,
                ((v >> 10) & 31) * 255 // 31)
    pal = [rgb(v) for v in clut]
    out = Image.new('RGB', (W, H))
    px = out.load()
    for y in range(H):
        for x in range(W):
            word = words[(y * W + x) // 4]
            i = (word >> ((x & 3) * 4)) & 15
            px[x, y] = pal[i] if clut[i] else (255, 0, 255)
    out.resize((W * scale, H * scale), Image.NEAREST).save(path)


def fmt_array(name, rows, per_row=16):
    lines = [f'static const unsigned short {name}[6][{len(rows[0])}] = {{']
    for r in rows:
        lines.append('    {')
        for i in range(0, len(r), per_row):
            lines.append('        ' + ','.join(f'0x{v:04x}'
                                                for v in r[i:i + per_row]) + ',')
        lines.append('    },')
    lines.append('};')
    return lines


HELPER = [
    '',
    '#ifdef TARGET_PC',
    '/* Custom Portraits: alternative portrait + plaque sheet for every',
    ' * character-select mode (Story, VS, Story Challenger, POV VS, Practice,',
    ' * Link, Slash, VS with Katze). The TIM groups are re-uploaded from disc',
    ' * on every visit, so overwriting the portrait/badge rects and CLUT rows',
    ' * 128-133 / 134-139 on page (896,256) here needs no restore path. Same',
    ' * rects and CLUT rows as vanilla, so no UV/tpage swaps are needed and',
    ' * this composes with the',
    ' * Character Select Layouts helper (which only rewrites rects).',
    ' * Sync: the init call forces the upload; UpdateCharacterSelectFrame',
    ' * re-runs this token-cached every frame, so the sheet re-uploads whenever',
    ' * the costume bank or an opposite-costume bit changes (cursor moves and',
    ' * costume toggles included), and is a no-op otherwise. The portrait set',
    ' * follows the effective model bank (gSelectCostumeBank ^ opposite bit),',
    ' * exactly like the 3D model: story bank (1) shows the custom portrait,',
    ' * VS bank (0) shows the captured vanilla one. So Story/Slash (story bank',
    ' * by default) start custom and Square switches to vanilla, while VS /',
    ' * Practice / Link / POV (VS bank by default) start vanilla and Square',
    ' * switches to custom. Badges stay custom in both states. The vanilla',
    ' * pixels/CLUTs are captured from VRAM on the forced init call, before',
    ' * the first custom overwrite of the visit. Shared-slot rule: both',
    ' * players share this portrait row, so a slot follows the side that',
    ' * toggled that character most recently (gSelectLastToggleSide, tracked',
    ' * by watching the opposite-costume bits flip; reset to 0 on init), not',
    ' * a bitwise OR of both sides. */',
    'extern short gSelectSlotToCharacter[12]; /* defined below in this file */',
    'static unsigned short sCustomVanillaPortraitPixels[6][966];',
    'static unsigned short sCustomVanillaPortraitCluts[6][16];',
    'static int gSelectLastToggleSide[PLAYABLE_CHARACTER_COUNT];',
    'static int sPrevOppositeCostume[2][PLAYABLE_CHARACTER_COUNT];',
    'static void UploadCustomPortraits(int selectMode, int force)',
    '{',
    '    static int sSyncToken = -1;',
    '    int token;',
    '    int i;',
    '    int side;',
    '    int character;',
    '    RECT rect;',
    '',
    '    if (selectMode != SELECT_MODE_STORY &&',
    '        selectMode != SELECT_MODE_VS &&',
    '        selectMode != SELECT_MODE_STORY_CHALLENGER &&',
    '        selectMode != SELECT_MODE_POV_VS &&',
    '        selectMode != SELECT_MODE_PRACTICE &&',
    '        selectMode != SELECT_MODE_LINK_VS &&',
    '        selectMode != SELECT_MODE_SLASH &&',
    '        selectMode != SELECT_MODE_VS_KATZE) {',
    '        return;',
    '    }',
    '    /* Most-recent-toggle tracking: a flipped opposite-costume bit marks',
    '     * its side as that character\'s last toggler (side 1 checked last,',
    '     * so simultaneous flips resolve to P2). ToggleSelectOppositeCostume',
    '     * itself is not patched: it may not exist in Custom-only builds. */',
    '    for (character = 0; character < PLAYABLE_CHARACTER_COUNT; character++) {',
    '        if (gSelectOppositeCostume[0][character] !=',
    '            sPrevOppositeCostume[0][character]) {',
    '            gSelectLastToggleSide[character] = 0;',
    '        }',
    '        if (gSelectOppositeCostume[1][character] !=',
    '            sPrevOppositeCostume[1][character]) {',
    '            gSelectLastToggleSide[character] = 1;',
    '        }',
    '    }',
    '    for (side = 0; side < 2; side++) {',
    '        for (character = 0; character < PLAYABLE_CHARACTER_COUNT; character++) {',
    '            sPrevOppositeCostume[side][character] =',
    '                gSelectOppositeCostume[side][character];',
    '        }',
    '    }',
    '    if (force) {',
    '        for (character = 0; character < PLAYABLE_CHARACTER_COUNT; character++) {',
    '            gSelectLastToggleSide[character] = 0;',
    '        }',
    '    }',
    '    token = (selectMode << 19) | ((gSelectCostumeBank & 1) << 18);',
    '    for (side = 0; side < 2; side++) {',
    '        for (character = 0; character < PLAYABLE_CHARACTER_COUNT; character++) {',
    '            token |= (gSelectOppositeCostume[side][character] & 1)',
    '                     << (side * PLAYABLE_CHARACTER_COUNT + character);',
    '        }',
    '    }',
    '    for (character = 0; character < PLAYABLE_CHARACTER_COUNT; character++) {',
    '        token |= (gSelectLastToggleSide[character] & 1) << (12 + character);',
    '    }',
    '    if (!force && token == sSyncToken) {',
    '        return;',
    '    }',
    '    sSyncToken = token;',
    '    if (force) {',
    '        /* Capture this visit\'s vanilla portraits before overwriting them. */',
    '        for (i = 0; i < 6; i++) {',
    '            rect.x = (short)(896 + (i % 3) * 21);',
    '            rect.y = (short)(256 + (i / 3) * 46);',
    '            rect.w = 21;',
    '            rect.h = 46;',
    '            StoreImage(&rect, (u_long *)sCustomVanillaPortraitPixels[i]);',
    '            rect.x = 1008;',
    '            rect.y = (short)(128 + i);',
    '            rect.w = 16;',
    '            rect.h = 1;',
    '            StoreImage(&rect, (u_long *)sCustomVanillaPortraitCluts[i]);',
    '        }',
    '    }',
    '    for (i = 0; i < 6; i++) {',
    '        int characterId = gSelectSlotToCharacter[i];',
    '        int opposite = 0;',
    '',
    '        int showVanilla;',
    '',
    '        if (characterId >= 0 && characterId < PLAYABLE_CHARACTER_COUNT) {',
    '            opposite = gSelectOppositeCostume[gSelectLastToggleSide[characterId]]',
    '                                   [characterId] & 1;',
    '        }',
    '        showVanilla = ((gSelectCostumeBank ^ opposite) & 1) == 0;',
    '        rect.x = (short)(896 + (i % 3) * 21);',
    '        rect.y = (short)(256 + (i / 3) * 46);',
    '        rect.w = 21;',
    '        rect.h = 46;',
    '        LoadImage(&rect, (u_long *)(showVanilla ? sCustomVanillaPortraitPixels[i]',
    '                                        : gCustomPortraitPixels[i]));',
    '        rect.x = (short)(896 + i * 10);',
    '        rect.y = 348;',
    '        rect.w = 10;',
    '        rect.h = 54;',
    '        LoadImage(&rect, (u_long *)gCustomBadgePixels[i]);',
    '        rect.x = 1008;',
    '        rect.w = 16;',
    '        rect.h = 1;',
    '        rect.y = (short)(128 + i);',
    '        LoadImage(&rect, (u_long *)(showVanilla ? sCustomVanillaPortraitCluts[i]',
    '                                        : gCustomPortraitCluts[i]));',
    '        rect.y = (short)(134 + i);',
    '        LoadImage(&rect, (u_long *)gCustomBadgeCluts[i]);',
    '    }',
    '    DrawSync(0);',
    '}',
    '#endif',
]

CALL = [
    '#ifdef TARGET_PC',
    '    /* Custom Portraits: sheet overwrite (all select modes). */',
    '    UploadCustomPortraits(selectMode, 1);',
    '#endif',
]

FRAME_CTX = [
    '    SubmitSceneDisplayList();',
    '    SubmitMenuGradientBackdrop();',
]
FRAME_CALL = [
    '#ifdef TARGET_PC',
    '    /* Custom Portraits: re-sync on model/costume changes (token-cached). */',
    '    UploadCustomPortraits(gSelectGameMode, 0);',
    '#endif',
]


# --- Boss row (Bosses Select Mode 1 + Layouts Mode 2) -----------------------
# Original framing/colors throughout, no grading or fills: Mode 1 uses its
# original crop window (cell rows 72..155 -> 84x28) with its own fresh
# median-cut palette per slot; Mode 2 uses its original per-slot windows
# pulled back slightly (120px -> 132px, same centers -> 84x46)
# nearest-mapped to those same CLUTs -- the
# two sets share CLUT rows 348-359 by VRAM design (uploaded once by
# Bosses Select; the Layouts helper uploads only Mode 2 pixels), so that
# mapping is the original wiring, not a stale remap. Anchors, VRAM pages
# and CLUT rows are untouched.
BOSS_EXTERNAL = os.path.join(_EXTERNAL_ROOT, 'Boss Select',
                             'ff7a263e-5b56-40fa-8573-ed62d204e617.png')
BOSS_SLOT_SRC = [0, 1, 2, 5, 4, 3]  # slot order Katze, Sazanka, Tsubame, Hanzaki, Hongou, Kindachi
BOSS_CROP_TOP = [70, 74, 99, 74, 69, 78]  # original Mode 2 windows (120px tall, eyes ~36% down)
BOSS_WIN_H = 132  # Mode 2 pullback: window widened 120 -> 132px around the same per-slot center
# Per-slot Mode 2 overrides (win_h, shift_x in cell coords; negative shift_x
# moves the window left in the source so the face lands further right in the
# output, clear of the plaque). Slot 0 (Katze): taller window + left shift so
# his eye clears the plaque's right edge; all other slots use the defaults.
BOSS_MODE2_OVERRIDES = {0: {"win_h": 144, "shift_x": -24}}


def _get_patch_array(path, name):
    text = open(path, encoding='utf-8').read()
    i = text.index('static const unsigned short ' + name)
    j = text.index('};', i)
    return [int(x, 16) for x in re.findall(r'0x([0-9a-f]{4})', text[i:j])]


def _nearest_map(crop, clut16):
    def rgb(v):
        return ((v & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31,
                ((v >> 10) & 31) * 255 // 31)
    pal = [rgb(v) for v in clut16[1:]]
    W, H = crop.size
    px = crop.load()
    indices = []
    for y in range(H):
        row = []
        for x in range(W):
            r, g, b = px[x, y]
            best, bestd = 1, 1 << 30
            for k, (pr, pg, pb) in enumerate(pal):
                d = (r - pr) ** 2 + (g - pg) ** 2 + (b - pb) ** 2
                if d < bestd:
                    bestd, best = d, k + 1
            row.append(best)
        indices.append(row)
    words = []
    for row in indices:
        for x in range(0, W, 4):
            w = 0
            for k in range(4):
                w |= row[x + k] << (4 * k)
            words.append(w)
    return words


def _replace_patch_array(path, declarator, rows, array_name):
    """Replaces one '+'-prefixed array block in a patch text file, in place."""
    lines = open(path, encoding='utf-8').read().splitlines(keepends=True)
    start = next(i for i, l in enumerate(lines) if declarator in l)
    end = next(i for i in range(start, len(lines)) if '};' in lines[i])
    lines[start:end + 1] = ['+' + l + '\n' for l in fmt_array(array_name, rows)]
    with open(path, 'w', encoding='utf-8') as f:
        f.writelines(lines)


def boss_pass(prev_dir):
    sheet = os.path.join(HERE, 'source', 'boss_select_sheet.png')
    if not os.path.isfile(sheet):
        sheet = BOSS_EXTERNAL
    bosses_patch = os.path.join(HERE, '..', 'Bosses Select', 'boss_select.patch')
    layouts_txt = os.path.join(HERE, '..', 'Character Select Layouts',
                               'char_select_layouts_bosses.txt')
    if not (os.path.isfile(sheet) and os.path.isfile(bosses_patch)
            and os.path.isfile(layouts_txt)):
        print('boss pass skipped: boss sheet/patch/layouts file not found')
        return
    im = Image.open(sheet).convert('RGB')
    portrait_cells, _ = find_cells(im)
    portraits, portraits_m1, new_cluts = [], [], []
    for slot, si in enumerate(BOSS_SLOT_SRC):
        x0, y0, x1, y1 = portrait_cells[si]
        cell = im.crop((x0, y0, x1, y1))
        cw, ch = cell.size
        # Mode 1 original framing: rows 72..155 of the cell -> 84x28, with
        # its own fresh median-cut palette (the shared CLUTs, rows 348-359).
        m1 = cell.crop((0, 72, cw, 72 + 83)).resize((84, 28), Image.LANCZOS)
        words_m1, clut = quantize(m1)
        portraits_m1.append(words_m1)
        new_cluts.append(clut)
        # Mode 2 framing: the original 120px window pulled back slightly
        # (132px tall, centered on the original window's center so the
        # per-slot anchor does not shift), nearest-mapped to the same CLUTs
        # the Mode 1 set uses (shared rows, by design). Per-slot overrides
        # may widen/shift the window (slot 0 only, via BOSS_MODE2_OVERRIDES).
        ov = BOSS_MODE2_OVERRIDES.get(slot, {})
        win_h = ov.get("win_h", BOSS_WIN_H)
        shift_x = ov.get("shift_x", 0)
        top = min(max(BOSS_CROP_TOP[slot] + 60 - win_h // 2, 0), ch - win_h)
        if shift_x:
            pad = -shift_x + 56  # extension canvas; window starts at pad+shift_x
            ext = edge_extend(cell, pad)
            m2 = ext.crop((pad + shift_x, top,
                           pad + shift_x + cw, top + win_h)).resize(
                (PORTRAIT_W, PORTRAIT_H), Image.LANCZOS)
        else:
            m2 = cell.crop((0, top, cw, top + win_h)).resize(
                (PORTRAIT_W, PORTRAIT_H), Image.LANCZOS)
        words = _nearest_map(m2, clut)
        portraits.append(words)
        render_preview(words, clut, PORTRAIT_W, PORTRAIT_H,
                       os.path.join(prev_dir, f'boss_preview_{slot}.png'))
    assert [len(r) for r in portraits] == [966] * 6
    assert [len(r) for r in portraits_m1] == [588] * 6
    _replace_patch_array(bosses_patch, 'gBossPortraitCluts[6][16]',
                         new_cluts, 'gBossPortraitCluts')
    _replace_patch_array(bosses_patch, 'gBossPortraitPixels[6][588]',
                         portraits_m1, 'gBossPortraitPixels')
    _replace_patch_array(layouts_txt, 'gBossPortraitPixelsMode2[6][966]',
                         portraits, 'gBossPortraitPixelsMode2')
    cols = [Image.open(os.path.join(prev_dir, f'boss_preview_{s}.png')) for s in range(6)]
    contact = Image.new('RGB', (sum(c.width for c in cols) + 8 * 5,
                                max(c.height for c in cols)), (255, 255, 255))
    x = 0
    for col in cols:
        contact.paste(col, (x, 0))
        x += col.width + 8
    contact.save(os.path.join(prev_dir, 'boss_contact_sheet.png'))
    print('boss pass: rewrote boss CLUTs + Mode 1 pixels (Bosses Select) and '
          'Mode 2 pixels (Character Select Layouts)')


def main():
    sheet_path = find_sheet()
    im = Image.open(sheet_path).convert('RGB')
    print('sheet:', sheet_path, im.size)
    portrait_cells, plaque_cells = find_cells(im)
    print('portrait cells:', portrait_cells)
    print('plaque cells:  ', plaque_cells)

    portraits, portrait_cluts, badges, badge_cluts = [None] * 6, [None] * 6, [None] * 6, [None] * 6
    print('sheet -> slot:', ', '.join(
        f'{name} (sheet {i + 1}) -> slot {SHEET_TO_SLOT[name] + 1}'
        for i, name in enumerate(SHEET_ORDER)))
    prev_dir = os.path.join(HERE, 'previews')
    os.makedirs(prev_dir, exist_ok=True)
    for sheet_idx, (portrait_cell, plaque_cell) in enumerate(
            zip(portrait_cells, plaque_cells)):
        character = SHEET_ORDER[sheet_idx]
        slot = SHEET_TO_SLOT[character]
        x0, y0, x1, y1 = portrait_cell
        # Original framing: the sheet cell resized directly to the slot.
        crop = im.crop((x0, y0, x1, y1)).resize(
            (PORTRAIT_W, PORTRAIT_H), Image.LANCZOS)
        words, clut = quantize(crop)
        portraits[slot] = words
        portrait_cluts[slot] = clut
        render_preview(words, clut, PORTRAIT_W, PORTRAIT_H,
                       os.path.join(prev_dir, f'portrait_preview_{slot}.png'))

        x0, y0, x1, y1 = plaque_cell
        crop = im.crop((x0, y0, x1, y1)).resize(
            (BADGE_W, BADGE_H), Image.LANCZOS)
        words, clut = quantize(crop, force_border=True)
        badges[slot] = words
        badge_cluts[slot] = clut
        render_preview(words, clut, BADGE_W, BADGE_H,
                       os.path.join(prev_dir, f'badge_preview_{slot}.png'))

    assert all(r is not None for r in portraits + badges)

    # Contact sheet in SLOT order (portrait over its plaque), for eyeballing
    # the mapping/framing without the game.
    contact_cols = []
    for slot in range(6):
        p = Image.open(os.path.join(prev_dir, f'portrait_preview_{slot}.png'))
        b = Image.open(os.path.join(prev_dir, f'badge_preview_{slot}.png'))
        col = Image.new('RGB', (max(p.width, b.width), p.height + b.height + 6),
                        (255, 255, 255))
        col.paste(p, (0, 0))
        col.paste(b, ((col.width - b.width) // 2, p.height + 6))
        contact_cols.append(col)
    contact = Image.new('RGB', (sum(c.width for c in contact_cols) + 8 * 5,
                                max(c.height for c in contact_cols)),
                        (255, 255, 255))
    x = 0
    for col in contact_cols:
        contact.paste(col, (x, 0))
        x += col.width + 8
    contact.save(os.path.join(prev_dir, 'contact_sheet.png'))

    assert [len(r) for r in portraits] == [966] * 6
    assert [len(r) for r in badges] == [540] * 6

    array_lines = (fmt_array('gCustomPortraitPixels', portraits) +
                   fmt_array('gCustomPortraitCluts', portrait_cluts) +
                   fmt_array('gCustomBadgePixels', badges) +
                   fmt_array('gCustomBadgeCluts', badge_cluts))
    with open(os.path.join(HERE, 'custom_portraits_arrays.inc'), 'w') as f:
        f.write('\n'.join(array_lines) + '\n')

    # Hunk 1: arrays + helper after the gSelectAnimations declaration (the
    # context is identical with or without Bosses Select / Layouts applied).
    hunk1_old = [
        'static int gDefaultSelection[2][2]; /* only [0] is used */',
        'static struct MenuAnimState gSelectAnimations[MENU_ANIM_SLOT_COUNT];',
        '',
    ]
    hunk1_new = hunk1_old[:2] + array_lines + HELPER + ['']
    # Hunk 2: call right after the three TIM group uploads (those three lines
    # are contiguous in every mod configuration).
    tim_lines = [
        '    LoadTimGroup((unsigned short *)(mainCursor + ((SelectTimArchiveHeader *)mainCursor)->uiTimOffsets[0]), 0);',
        '    LoadTimGroup((unsigned short *)(mainCursor + ((SelectTimArchiveHeader *)mainCursor)->uiTimOffsets[1]), 0);',
        '    LoadTimGroup((unsigned short *)(mainCursor + ((SelectTimArchiveHeader *)mainCursor)->uiTimOffsets[2]), 0);',
    ]
    hunk2_new = tim_lines + CALL
    # Hunk 3: sync hook in UpdateCharacterSelectFrame after the menu update
    # (token-cached, so costume toggles sync the same frame; the context
    # lines are identical in every mod configuration, unlike the
    # ReloadSelectFighterModels body which Opposite Costume rewrites).
    hunk3_new = FRAME_CTX + FRAME_CALL

    out = ['--- a/src/select_scene.c', '+++ b/src/select_scene.c']
    out.append(f'@@ -171,{len(hunk1_old)} +171,{len(hunk1_new)} @@')
    out += [' ' + l for l in hunk1_old[:2]]
    out += ['+' + l for l in hunk1_new[2:-1]]
    out.append(' ')
    out.append(f'@@ -202,{len(tim_lines)} +202,{len(hunk2_new)} @@')
    out += [' ' + l for l in tim_lines]
    out += ['+' + l for l in CALL]
    out.append(f'@@ -330,{len(FRAME_CTX)} +330,{len(hunk3_new)} @@')
    out += [' ' + l for l in FRAME_CTX]
    out += ['+' + l for l in FRAME_CALL]
    with open(os.path.join(HERE, 'custom_portraits.patch'), 'w') as f:
        f.write('\n'.join(out) + '\n')
    boss_pass(prev_dir)
    print('wrote custom_portraits_arrays.inc, custom_portraits.patch, previews/')


if __name__ == '__main__':
    main()
