"""sc3_buttons_embed: the controller button pages (bozo/buttons/<style>.png, scripts/sc3_buttons.py) as a C++ source of
byte arrays, built into the program (bozo/port/sc3_buttons.cpp): sc3_buttons_<style>[] and sc3_buttons_<style>_size.

  python scripts/sc3_buttons_embed.py <out.cpp> <page.png>...
"""
import os
import sys


def main():
    out, pages = sys.argv[1], sys.argv[2:]
    lines = ['// Made by scripts/sc3_buttons_embed.py from bozo/buttons/: do not edit.', '']
    for page in pages:
        name = 'sc3_buttons_' + os.path.splitext(os.path.basename(page))[0]
        with open(page, 'rb') as f:
            data = f.read()
        lines.append('extern const unsigned char %s[];' % name)
        lines.append('extern const unsigned long %s_size;' % name)
        lines.append('const unsigned char %s[] = {' % name)
        for at in range(0, len(data), 24):
            lines.append('    ' + ','.join(str(b) for b in data[at:at + 24]) + ',')
        lines.append('};')
        lines.append('const unsigned long %s_size = %d;' % (name, len(data)))
        lines.append('')
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, 'w', newline='\n') as f:
        f.write('\n'.join(lines))
    return 0


if __name__ == '__main__':
    sys.exit(main())
