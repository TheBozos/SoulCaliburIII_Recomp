#!/usr/bin/env python3
"""R-AE's code past .text, made code for the recompiler.

usage: scripts/sc3_rae_code.py <SCES_533.12 of R-AE> <out.elf> <end>

The Resurrected Arcade Edition mod (v0.2) puts a routine of its own right after the European ELF's .text: from
0x467290 (.text's last two words, zeros on the PAL disc) to 0x46730C, over the first words of .vutext (0x467300). The
game reaches it from one patched jump (0x1E6480: a fighter number's class, back to 0x1E6550). bozo-recomp takes the
executable sections as code and leaves the VU ones out, so the routine had no generated code past .text's end and the
game stopped when it went there (FAULT: jump to 0x467298 or 0x467304, now and then in fights and menus).

The copy written here differs from the disc's ELF in two section headers only: .text ends at `end` (past the routine),
.vutext starts there. The loaded bytes are the same; the game still runs the disc's ELF.
"""

import struct
import sys


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    end = int(sys.argv[3], 0)
    data = bytearray(open(sys.argv[1], 'rb').read())
    shoff, = struct.unpack_from('<I', data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x2E)
    sections = [list(struct.unpack_from('<10I', data, shoff + i * shentsize)) for i in range(shnum)]
    names = sections[shstrndx][4]

    def name(s):
        start = names + s[0]
        return bytes(data[start:data.index(b'\0', start)]).decode('ascii', 'replace')

    text = next((i for i, s in enumerate(sections) if name(s) == '.text'), None)
    vutext = next((i for i, s in enumerate(sections) if name(s) == '.vutext'), None)
    if text is None or vutext is None:
        print('sc3_rae_code: no .text or .vutext', file=sys.stderr)
        return 1
    # Fields: name, type, flags, addr, offset, size, link, info, addralign, entsize.
    t, v = sections[text], sections[vutext]
    if not t[3] + t[5] <= v[3] < end < v[3] + v[5] or v[3] - t[3] != v[4] - t[4]:
        print('sc3_rae_code: %#x is not inside .vutext right after .text' % end, file=sys.stderr)
        return 1
    cut = end - v[3]
    t[5] = end - t[3]
    v[3], v[4], v[5] = v[3] + cut, v[4] + cut, v[5] - cut
    for i in (text, vutext):
        struct.pack_into('<10I', data, shoff + i * shentsize, *sections[i])
    # A loaded, executable segment no section covers (R-AE v0.3: the mod's code at 0x654000, past .bss): a section of
    # its own, named .text too, so that the recompiler takes it as code. The section headers move to the file's end.
    phoff, = struct.unpack_from('<I', data, 0x1C)
    phentsize, phnum = struct.unpack_from('<HH', data, 0x2A)
    added = []
    for i in range(phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, _, p_flags, _ = struct.unpack_from('<8I', data, phoff + i * phentsize)
        if p_type != 1 or not p_flags & 1 or not p_filesz:
            continue
        if any(s[2] & 2 and s[3] < p_vaddr + p_filesz and p_vaddr < s[3] + s[5] for s in sections):
            continue
        added.append([t[0], 1, 6, p_vaddr, p_offset, p_filesz, 0, 0, 4, 0])
    if added:
        table = b''.join(struct.pack('<10I', *s) for s in sections + added)
        while len(data) % 4:
            data.append(0)
        struct.pack_into('<I', data, 0x20, len(data))
        struct.pack_into('<H', data, 0x30, shnum + len(added))
        data += table
    with open(sys.argv[2], 'wb') as out:
        out.write(data)
    print('sc3_rae_code: .text ends at %#x, .vutext starts there' % end)
    for s in added:
        print('sc3_rae_code: the segment at %#x (%#x bytes) made code' % (s[3], s[5]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
