#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pack translated shaders into shadercache.bin (format version 2).

Input: latte_translate's <name>.meta files and compile_uam.sh's <name>.dksh
files (same base names). Shaders whose DKSH is missing (uam failed) are
skipped and listed.

Format (little-endian):
  u32 magic 'SNXS', u32 version 2, u32 count
  count x { u32 type (0 VS, 1 GS, 2 PS), u64 cemu base hash, u64 cemu aux hash,
            u32 meta size, u32 dksh size, meta bytes, dksh bytes, pad to 4 }
Entries are sorted by (type, base, aux) for binary search at load. The meta
layout is documented in tools/latte/latte_translate.cpp (WriteMeta).

Usage: pack_shader_cache.py <meta dir> <dksh dir> <out shadercache.bin> [<meta dir> <dksh dir> ...]
Extra pairs add more sources (e.g. translated console harvests); the first
entry seen for a (type, base, aux) wins.
"""
import pathlib
import struct
import sys


def main(out_path, sources):
    entries, missing, seen = [], [], set()
    for meta_dir, dksh_dir in sources:
        collect(pathlib.Path(meta_dir), pathlib.Path(dksh_dir), entries, missing, seen)
    entries.sort(key=lambda e: e[:3])
    write(out_path, entries, missing)


def collect(meta_dir, dksh_dir, entries, missing, seen):
    for meta_path in sorted(meta_dir.glob('*.meta')):
        meta = meta_path.read_bytes()
        if meta[:4] != b'SNXM' or struct.unpack_from('<I', meta, 4)[0] != 2:
            raise SystemExit(f'{meta_path}: not a version 2 shader meta')
        shader_type, base, aux = struct.unpack_from('<IQQ', meta, 8)
        dksh_path = dksh_dir / (meta_path.stem + '.dksh')
        if not dksh_path.exists():
            missing.append(meta_path.stem)
            continue
        if (shader_type, base, aux) in seen:
            continue
        seen.add((shader_type, base, aux))
        entries.append((shader_type, base, aux, meta, dksh_path.read_bytes()))


def write(out_path, entries, missing):
    out = bytearray(b'SNXS' + struct.pack('<II', 2, len(entries)))
    for shader_type, base, aux, meta, dksh in entries:
        out += struct.pack('<IQQII', shader_type, base, aux, len(meta), len(dksh)) + meta + dksh
        out += b'\0' * (-len(out) % 4)
    pathlib.Path(out_path).write_bytes(out)

    by_type = [sum(1 for e in entries if e[0] == t) for t in range(3)]
    print(f'{len(entries)} shaders ({by_type[0]} VS, {by_type[1]} GS, {by_type[2]} PS), '
          f'{len(out) / (1 << 20):.1f} MiB -> {out_path}')
    if missing:
        print(f'{len(missing)} without DKSH (uam failed): {", ".join(missing)}')


if __name__ == '__main__':
    args = sys.argv[1:]
    if len(args) < 3 or len(args) % 2 == 0:
        raise SystemExit(__doc__)
    main(args[2], [(args[0], args[1])] + [(args[i], args[i + 1]) for i in range(3, len(args), 2)])
