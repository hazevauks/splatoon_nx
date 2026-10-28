#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract Cemu's zstd dictionaries for its shader-cache serialization.

Cemu's transferable shader cache compresses register state and shader
programs with zstd *dictionaries* embedded as C arrays in its source
(MPL-2.0): s_regDataDict in Cafe/HW/Latte/Common/RegisterSerializer.cpp and
s_shaderDict in Cafe/HW/Latte/Common/ShaderSerializer.cpp. They are not
vendored here; this script copies them out of a Cemu checkout into local
files for tools/cemu_shader_cache.cpp. Both arrays are themselves zstd
frames (the tool decompresses them, like Cemu does at boot).

Usage: extract_cemu_dicts.py <cemu>/src <out_dir>
  -> <out_dir>/cemu_reg_dict.zst, <out_dir>/cemu_shader_dict.zst
"""
import pathlib
import re
import sys

ARRAYS = {
    'cemu_reg_dict.zst': ('Cafe/HW/Latte/Common/RegisterSerializer.cpp', 's_regDataDict'),
    'cemu_shader_dict.zst': ('Cafe/HW/Latte/Common/ShaderSerializer.cpp', 's_shaderDict'),
}


def extract(source: str, name: str) -> bytes:
    # The definition (not the `extern` declaration): `const uint8 name[...] = ... { 0x.., ... };`
    m = re.search(r'const\s+uint8\s+' + name + r'\s*\[[^\]]*\]\s*=[^{]*\{(.*?)\};', source, re.S)
    if not m:
        raise SystemExit(f'{name} not found')
    return bytes(int(v, 16) for v in re.findall(r'0x([0-9A-Fa-f]{1,2})\b', m.group(1)))


def main(src_dir, out_dir):
    src, out = pathlib.Path(src_dir), pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    for file_name, (rel, array) in ARRAYS.items():
        data = extract((src / rel).read_text(encoding='utf-8', errors='replace'), array)
        if data[:4] != b'\x28\xb5\x2f\xfd':
            raise SystemExit(f'{array}: not a zstd frame')
        (out / file_name).write_bytes(data)
        print(f'{array}: {len(data)} bytes -> {out / file_name}')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(*sys.argv[1:3])
