"""sc3_buttons: the controller button pages the port can draw instead of the game's (SC3_BUTTONS, bozo/port/sc3_buttons.cpp),
made from Kenney's Input Prompts (www.kenney.nl, CC0: public domain): bozo/buttons/<style>.png, the game's button page
(128 x 64: Start, Select, square, triangle, cross, circle; R1, R2, L1, L2, R3, L3; the right and left sticks, the d-pad)
four times larger, each button in its cell (PlayStation's and Xbox's also as bozo/buttons/<style>_filled.png: their face
buttons in colour, the symbol cut out of them, rather than dark with the symbol in colour); and bozo/buttons/<style>_dpad.png, the d-pads the game's font holds (8 in a
row, 96 x 96 each: all its directions lit, up and down, left and right, up, down, left, right, none).

  python scripts/sc3_buttons.py <Kenney Input Prompts folder> [--out bozo/buttons]

Then writes them into bozo/port/sc3_buttons_art.cpp (scripts/sc3_buttons_embed.py), built into the program. Needs
rsvg-convert (librsvg) and Pillow. The pages and that source are in the repository: run it only to make them again.
"""
import argparse
import os
import subprocess
import sys
import tempfile

from PIL import Image

SCALE = 4
PAGE = (128, 64)
# Each button fills its cell as the game's own does (1:1: the same size and place, only the drawing changes); the empty
# row and column between the game's cells stay empty here too (the port reads each button the same way, either page).
MARGIN = 0.0

# The game's cells (left, top, right, bottom, inclusive, in its 128 x 64 page), in the page's order.
CELLS = {
    'start': (1, 5, 20, 16), 'select': (22, 5, 41, 16),
    'square': (43, 1, 62, 20), 'triangle': (64, 1, 83, 20), 'cross': (85, 1, 104, 20), 'circle': (106, 1, 125, 20),
    'r1': (1, 22, 20, 41), 'r2': (22, 22, 41, 41), 'l1': (43, 22, 62, 41), 'l2': (64, 22, 83, 41),
    'r3': (85, 22, 104, 41), 'l3': (106, 22, 125, 41),
    'stick_r': (1, 43, 20, 62), 'stick_l': (22, 43, 41, 62), 'dpad': (43, 43, 62, 62),
}

# The face buttons: a dark button ringed with its symbol's colour, its symbol or letter in the controller's own colour
# (Kenney's coloured buttons are a pale disc with the symbol cut out of it). The colours are those of Xelu's controller
# prompts (CC0, drawn from the controllers: PS3 / PS4, Xbox Series), the reference set game prompts use; Sony and
# Microsoft publish none for the buttons.
# Their button: a dark grey top in a thin ring of the symbol's colour.
FACE = '#2F2F2F'
COLOURS = {
    'playstation': {'triangle': '#49DA7C', 'circle': '#E23838', 'cross': '#7EABE2', 'square': '#D08ED2'},
    'xbox': {'triangle': '#EEB135', 'circle': '#E33535', 'cross': '#87D638', 'square': '#4196F3'},
}


def recoloured(svg, colour, work, filled=False):
    """The button's SVG made again: its disc (the path's round outline) dark, its symbol (the rest, holes kept) in colour;
    filled: the disc in colour, its symbol cut out of it (transparent)."""
    import re
    text = open(svg, encoding='utf-8').read()
    d = re.search(r' d="([^"]+)"', text).group(1)
    parts = ['M' + p for p in d.split('M') if p.strip()]
    disc = [p for p in parts if 'Q56 42' in p]
    symbol = [p for p in parts if 'Q56 42' not in p]
    out = os.path.join(work, 'recoloured.svg')
    if filled:
        with open(out, 'w', encoding='utf-8') as f:
            f.write('<svg width="64" height="64" xmlns="http://www.w3.org/2000/svg">'
                    '<path fill="%s" fill-rule="evenodd" d="%s"/></svg>' % (colour, ' '.join(disc + symbol)))
        return out
    with open(out, 'w', encoding='utf-8') as f:
        f.write('<svg width="64" height="64" xmlns="http://www.w3.org/2000/svg">'
                '<path fill="%s" d="%s"/><circle cx="32" cy="32" r="22.4" fill="%s"/>'
                '<path fill="%s" fill-rule="evenodd" d="%s"/></svg>'
                % (colour, ' '.join(disc), FACE, colour, ' '.join(symbol)))
    return out


# Each style's buttons (Kenney's file names), at the same place on the controller as the PlayStation's: Xbox's A where
# the cross is, the Switch's B there.
STYLES = {
    'playstation': ('PlayStation Series', {
        'start': 'playstation3_button_start', 'select': 'playstation3_button_select',
        'square': 'playstation_button_color_square', 'triangle': 'playstation_button_color_triangle',
        'cross': 'playstation_button_color_cross', 'circle': 'playstation_button_color_circle',
        'r1': 'playstation_trigger_r1', 'r2': 'playstation_trigger_r2', 'l1': 'playstation_trigger_l1',
        'l2': 'playstation_trigger_l2', 'r3': 'playstation_button_r3', 'l3': 'playstation_button_l3',
        'stick_r': 'playstation_stick_r', 'stick_l': 'playstation_stick_l', 'dpad': 'playstation_dpad'}),
    'xbox': ('Xbox Series', {
        'start': 'xbox_button_menu', 'select': 'xbox_button_view',
        'square': 'xbox_button_color_x', 'triangle': 'xbox_button_color_y',
        'cross': 'xbox_button_color_a', 'circle': 'xbox_button_color_b',
        'r1': 'xbox_rb', 'r2': 'xbox_rt', 'l1': 'xbox_lb', 'l2': 'xbox_lt', 'r3': 'xbox_rs', 'l3': 'xbox_ls',
        'stick_r': 'xbox_stick_r', 'stick_l': 'xbox_stick_l', 'dpad': 'xbox_dpad'}),
    'switch': ('Nintendo Switch', {
        'start': 'switch_button_plus', 'select': 'switch_button_minus',
        'square': 'switch_button_y', 'triangle': 'switch_button_x', 'cross': 'switch_button_b', 'circle': 'switch_button_a',
        'r1': 'switch_button_r', 'r2': 'switch_button_zr', 'l1': 'switch_button_l', 'l2': 'switch_button_zl',
        'r3': 'switch_stick_r_press', 'l3': 'switch_stick_l_press',
        'stick_r': 'switch_stick_r', 'stick_l': 'switch_stick_l', 'dpad': 'switch_dpad'}),
}


# The font's d-pads, in its order (a cell each). Laid out as the font has them, four times larger: from its x 68, a cell
# every 22 texels (20 wide, 2 empty), rows 670 to 693 (24 high), the d-pad 20 by 20 from row 672: the port maps the font's
# texels straight onto this page (1:1).
DPADS = ('all', 'vertical', 'horizontal', 'up', 'down', 'left', 'right', 'none')
DPAD_PITCH, DPAD_WIDTH, DPAD_HEIGHT, DPAD_TOP, DPAD_SIZE = 22, 20, 24, 2, 20
DPAD_PREFIX = {'playstation': 'playstation_dpad', 'xbox': 'xbox_dpad', 'switch': 'switch_dpad'}


def render(svg, size, work):
    out = os.path.join(work, 'icon.png')
    subprocess.run(['rsvg-convert', '-w', str(size), '-h', str(size), '--keep-aspect-ratio', '-o', out, svg], check=True)
    image = Image.open(out).convert('RGBA')
    box = image.getchannel('A').getbbox()
    return image.crop(box) if box else image


def keep(svg, vectors, style, name):
    """The vector model a button is drawn from, kept beside the pages (bozo/buttons/vector/<style>/<name>.svg)."""
    import shutil
    folder = os.path.join(vectors, style)
    os.makedirs(folder, exist_ok=True)
    shutil.copyfile(svg, os.path.join(folder, name + '.svg'))


def page(kenney, style, work, vectors, filled=False):
    folder, names = STYLES[style]
    out = Image.new('RGBA', (PAGE[0] * SCALE, PAGE[1] * SCALE), (0, 0, 0, 0))
    for cell, name in names.items():
        left, top, right, bottom = CELLS[cell]
        width, height = (right - left + 1) * SCALE, (bottom - top + 1) * SCALE
        margin = round(min(width, height) * MARGIN)
        svg = os.path.join(kenney, folder, 'Vector', name + '.svg')
        if cell in COLOURS.get(style, {}):
            svg = recoloured(svg, COLOURS[style][cell], work, filled)
        keep(svg, vectors, style, cell + ('_filled' if filled else ''))
        icon = render(svg, 1024, work)
        fit = min((width - 2 * margin) / icon.width, (height - 2 * margin) / icon.height)
        icon = icon.resize((max(1, round(icon.width * fit)), max(1, round(icon.height * fit))), Image.LANCZOS)
        out.alpha_composite(icon, (left * SCALE + (width - icon.width) // 2, top * SCALE + (height - icon.height) // 2))
    return out


def dpads(kenney, style, work, vectors):
    folder = STYLES[style][0]
    out = Image.new('RGBA', (DPAD_PITCH * len(DPADS) * SCALE, DPAD_HEIGHT * SCALE), (0, 0, 0, 0))
    for i, variant in enumerate(DPADS):
        # All lit: the plain d-pad (the help lines' icon), not Kenney's all-pressed one.
        name = DPAD_PREFIX[style] if variant == 'all' else '%s_%s' % (DPAD_PREFIX[style], variant)
        svg = os.path.join(kenney, folder, 'Vector', name + '.svg')
        keep(svg, vectors, style, 'dpad_' + variant)
        icon = render(svg, 1024, work)
        size = DPAD_SIZE * SCALE
        fit = min(size / icon.width, size / icon.height)
        icon = icon.resize((max(1, round(icon.width * fit)), max(1, round(icon.height * fit))), Image.LANCZOS)
        left, top = i * DPAD_PITCH * SCALE, DPAD_TOP * SCALE
        out.alpha_composite(icon, (left + (size - icon.width) // 2, top + (size - icon.height) // 2))
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('kenney', help="Kenney's Input Prompts folder (its 'PlayStation Series', 'Xbox Series', 'Nintendo Switch')")
    parser.add_argument('--out', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'bozo', 'buttons'))
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    vectors = os.path.join(args.out, 'vector')
    pages = []
    with tempfile.TemporaryDirectory() as work:
        for style in STYLES:
            path = os.path.join(args.out, style + '.png')
            page(args.kenney, style, work, vectors).save(path, optimize=True)
            pages.append(path)
            print('%s: %s' % (style, path))
            if style in COLOURS:
                path = os.path.join(args.out, style + '_filled.png')
                page(args.kenney, style, work, vectors, True).save(path, optimize=True)
                pages.append(path)
                print('%s, filled buttons: %s' % (style, path))
            path = os.path.join(args.out, style + '_dpad.png')
            dpads(args.kenney, style, work, vectors).save(path, optimize=True)
            pages.append(path)
            print('%s d-pads: %s' % (style, path))
    scripts = os.path.dirname(os.path.abspath(__file__))
    art = os.path.join(os.path.dirname(scripts), 'bozo', 'port', 'sc3_buttons_art.cpp')
    subprocess.run([sys.executable, os.path.join(scripts, 'sc3_buttons_embed.py'), art] + pages, check=True)
    print('built into %s' % art)
    return 0


if __name__ == '__main__':
    sys.exit(main())
