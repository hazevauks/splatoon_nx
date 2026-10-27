#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Derive RebrewU `--analyzer-entries` candidates from an RPX.

RebrewU's own discovery misses functions that are only reached indirectly
(callbacks stored in tables, addresses built with lis/addi). Its
--analyzer-entries option accepts extra starts but re-checks each one:
  1. something references the address (a relocation or a code-address word
     in data), or it is only reached by cross-function tail branches, and
  2. the previous instruction is a separator with no fallthrough
     (blr / b / ba / bctr, without link).

This script emits every address that satisfies (2) and the reference half of
(1), computed from the RPX alone. RebrewU then applies the full checks, so
the list only has to be a superset.

Jump-table case labels pass both checks (referenced from .rodata, preceded
by a `b` out of the previous case) but are interior labels, so pass the
inventory of a baseline `rebrewu audit` run (no entries) to drop them:

Usage: derive_entries.py Gambit.rpx out.entries [baseline/inventory.json]
"""
import json
import struct
import sys
import zlib

SHT_RELA, SHT_NOBITS = 4, 8
SHF_ALLOC, SHF_EXEC, SHF_ZLIB = 0x2, 0x4, 0x08000000
R_ADDR32, R_ADDR16_LO, R_ADDR16_HI, R_ADDR16_HA = 1, 4, 5, 6


def sections(data):
    shoff, = struct.unpack_from('>I', data, 0x20)
    shentsize, shnum = struct.unpack_from('>HH', data, 0x2E)
    out = []
    for i in range(shnum):
        name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from(
            '>10I', data, shoff + i * shentsize)
        body = b''
        if typ != SHT_NOBITS and size:
            body = data[off:off + size]
            if flags & SHF_ZLIB:
                body = zlib.decompress(body[4:])
        out.append(dict(type=typ, flags=flags, addr=addr, data=body, link=link, info=info))
    return out


def is_separator(word):
    """blr, b/ba (no link), bctr — unconditional, no fallthrough."""
    op = word >> 26
    if op == 18:                       # b / ba / bl / bla
        return not (word & 1)
    if op == 19:
        xo = (word >> 1) & 0x3FF
        bo = (word >> 21) & 0x1F
        lk = word & 1
        if lk or (bo & ~1) != 20:      # branch-always only
            return False
        return xo in (16, 528)         # bclr (blr), bcctr (bctr)
    return False


def main(rpx_path, out_path, audit_path=None):
    data = open(rpx_path, 'rb').read()
    secs = sections(data)
    code = [s for s in secs if s['flags'] & SHF_ALLOC and s['flags'] & SHF_EXEC and s['data']
            and 0x02000000 <= s['addr'] < 0x10000000]

    def in_code(a):
        return any(s['addr'] <= a < s['addr'] + len(s['data']) for s in code)

    def word_at(a):
        for s in code:
            if s['addr'] <= a < s['addr'] + len(s['data']) - 3:
                return struct.unpack_from('>I', s['data'], a - s['addr'])[0]
        return None

    referenced = set()
    # Relocation targets (symbol value + addend) that land in code.
    for s in secs:
        if s['type'] != SHT_RELA:
            continue
        symtab = secs[s['link']]['data']
        for off in range(0, len(s['data']) - 11, 12):
            r_off, info, addend = struct.unpack_from('>IIi', s['data'], off)
            typ, sym = info & 0xFF, info >> 8
            if typ not in (R_ADDR32, R_ADDR16_LO, R_ADDR16_HI, R_ADDR16_HA):
                continue
            value, = struct.unpack_from('>I', symtab, sym * 16 + 4)
            target = (value + addend) & 0xFFFFFFFF
            if target % 4 == 0 and in_code(target):
                referenced.add(target)
    # Code-address words in allocated, non-executable data.
    for s in secs:
        if not (s['flags'] & SHF_ALLOC) or s['flags'] & SHF_EXEC or not s['data']:
            continue
        if not (0x10000000 <= s['addr'] < 0x60000000):
            continue
        d = s['data']
        for off in range(0, len(d) - 3, 4):
            w, = struct.unpack_from('>I', d, off)
            if w % 4 == 0 and in_code(w):
                referenced.add(w)

    # Targets of unconditional, non-linking relative branches (`b`): possible
    # tail calls into functions that nothing else references. RebrewU keeps
    # them only if *every* incoming branch crosses a function boundary.
    tail_targets = set()
    for s in code:
        d = s['data']
        for off in range(0, len(d) - 3, 4):
            w, = struct.unpack_from('>I', d, off)
            if w >> 26 != 18 or w & 3:          # b only (no AA, no LK)
                continue
            disp = w & 0x03FFFFFC
            if disp & 0x02000000:
                disp -= 0x04000000
            target = (s['addr'] + off + disp) & 0xFFFFFFFF
            if in_code(target):
                tail_targets.add(target)

    candidates = referenced | tail_targets
    entries = sorted(a for a in candidates if a >= 4 and (p := word_at(a - 4)) is not None and is_separator(p))

    dropped = 0
    if audit_path:
        audit = json.load(open(audit_path))
        jump_targets = {t for ind in audit['indirect'] for t in ind.get('local_targets', [])}
        before = len(entries)
        entries = [a for a in entries if a not in jump_targets]
        dropped = before - len(entries)
    with open(out_path, 'w') as f:
        f.write('# Splatoon AGME01/AGMP01 v16 (Gambit.rpx SHA-256 45ECD1ED...08E5) analyzer entries.\n')
        f.write('# Derived by tools/derive_entries.py: (referenced or b-target) + preceded by a separator.\n')
        if audit_path:
            f.write('# Jump-table case labels from a baseline RebrewU audit are excluded.\n')
        f.write('# RebrewU re-verifies every entry (corroboration only).\n')
        for a in entries:
            f.write(f'{a:08x}\n')
    print(f'{len(referenced)} referenced, {len(tail_targets)} tail-branch targets, {len(entries)} candidates '
          f'({dropped} jump-table labels dropped) -> {out_path}')


if __name__ == '__main__':
    main(*sys.argv[1:4])
