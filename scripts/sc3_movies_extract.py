#!/usr/bin/env python3
"""Soulcalibur III's movies from the user's own disc, with the standard library only (python3 -I).

usage: scripts/sc3_movies_extract.py <disc .iso or extracted folder> <out folder>

Writes each movie of MOVIE.AFS as <out>/<index>_<key>.sfd (Sofdec: MPEG program stream, MPEG-1/2 video, ADX sound),
<index> its place in MOVIE.AFS (two digits) and <key> the CRC-32 of its first 64 KB then its size (4 bytes, little-endian)
in 8 hex digits: the movie pack's file for it is movie_pack/<index>_<key>.mp4 (bozo/port/sc3_movies.cpp; H.264, one
picture for each of the disc's, the sound left to the disc's). Full-screen movies only (640 wide): the smaller ones
are the menus' previews, shown at the game's texture size. Also <out>/movies.txt,
one line a movie: its file, its size, its name in MOVIE.AFS's name table if it has one, and its picture's size and
frame rate as its first MPEG sequence header gives them.

The output is the user's game data: it is never committed.
"""

import argparse
import os
import struct
import sys
import zlib

SECTOR = 2048
RATES = {1: '23.976', 2: '24', 3: '25', 4: '29.97', 5: '30', 6: '50', 7: '59.94', 8: '60'}


def iso_find(f, name):
    """The (offset, size) of a file named <name> anywhere in an ISO9660 volume."""
    f.seek(16 * SECTOR)
    pvd = f.read(SECTOR)
    if pvd[1:6] != b'CD001':
        sys.exit('not an ISO9660 volume')
    todo = [struct.unpack_from('<I', pvd, 156 + 2)[0:1] + struct.unpack_from('<I', pvd, 156 + 10)]
    seen = set()
    while todo:
        lba, size = todo.pop()
        if lba in seen:
            continue
        seen.add(lba)
        f.seek(lba * SECTOR)
        data = f.read(size)
        at = 0
        while at < len(data):
            n = data[at]
            if n == 0:
                at = (at // SECTOR + 1) * SECTOR
                continue
            rec = data[at:at + n]
            ext, length, flags, nlen = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0], rec[25], rec[32]
            ident = rec[33:33 + nlen]
            if ident not in (b'\x00', b'\x01'):
                if flags & 2:
                    todo.append((ext, length))
                elif ident.split(b';')[0].decode('ascii', 'replace').upper() == name:
                    return ext * SECTOR, length
            at += n
    sys.exit('%s is not on the disc' % name)


def sequence(data):
    """Width, height and frame rate of the first MPEG sequence header (00 00 01 B3)."""
    at = data.find(b'\x00\x00\x01\xb3')
    if at < 0 or at + 8 > len(data):
        return None
    w = (data[at + 4] << 4) | (data[at + 5] >> 4)
    h = ((data[at + 5] & 0x0F) << 8) | data[at + 6]
    return w, h, RATES.get(data[at + 7] & 0x0F, '?')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('disc')
    ap.add_argument('out')
    a = ap.parse_args()
    if os.path.isdir(a.disc):
        path = next((os.path.join(a.disc, n) for n in os.listdir(a.disc) if n.upper() == 'MOVIE.AFS'), None)
        if not path:
            sys.exit('no MOVIE.AFS in ' + a.disc)
        f, base, size = open(path, 'rb'), 0, os.path.getsize(path)
    else:
        f = open(a.disc, 'rb')
        base, size = iso_find(f, 'MOVIE.AFS')
    f.seek(base)
    head = f.read(8)
    if head[:3] != b'AFS':
        sys.exit('MOVIE.AFS is no AFS archive')
    count = struct.unpack_from('<I', head, 4)[0]
    table = f.read(8 * count + 8)
    entries = [struct.unpack_from('<II', table, 8 * i) for i in range(count)]
    names = {}
    name_at, name_size = struct.unpack_from('<II', table, 8 * count)
    if 0 < name_at < size and name_size >= 48 * count:
        f.seek(base + name_at)
        raw = f.read(48 * count)
        for i in range(count):
            names[i] = raw[48 * i:48 * i + 32].split(b'\x00')[0].decode('ascii', 'replace')
    os.makedirs(a.out, exist_ok=True)
    lines = []
    for i, (off, length) in enumerate(entries):
        if length == 0:
            continue
        f.seek(base + off)
        data = f.read(length)
        key = '%08x' % zlib.crc32(struct.pack('<I', length), zlib.crc32(data[:65536]))
        name = '%02d_%s.sfd' % (i, key)
        with open(os.path.join(a.out, name), 'wb') as o:
            o.write(data)
        seq = sequence(data[:1 << 20])
        pic = '%dx%d %s fps' % seq if seq else 'no MPEG video'
        lines.append('%s  %.1f MB  %s  %s' % (name, length / 1e6, names.get(i, '-'), pic))
        print(lines[-1])
    with open(os.path.join(a.out, 'movies.txt'), 'w', encoding='utf-8', newline='\n') as o:
        o.write('\n'.join(lines) + '\n')
    print('%d movies -> %s' % (len(lines), a.out))


if __name__ == '__main__':
    main()
