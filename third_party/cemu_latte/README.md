# cemu_latte — Cemu's Latte shader decompiler (MPL-2.0)

Used only by the **PC-side** shader translator (`tools/latte/`), never linked
into the Switch runtime.

- Source: [tico-Cemu](https://github.com/hazevauks/tico-cemu) commit
  `9e65c7f7e5ae2efe7c1c1931585b8a4bbdd82c5c` (Cemu-nx / Cemu), paths kept as
  in Cemu's `src/` so the original `#include`s resolve.
- License: Mozilla Public License 2.0 (`LICENSE.txt`). MPL is file-level
  copyleft: these files stay MPL; the rest of splatoon_nx stays MIT.
- Files are copied unchanged, except where noted below.
- `src/glue/LatteShaderGlue.cpp`: excerpts from `LatteShader.cpp` and
  `LatteTextureLegacy.cpp` (PS input table, GX2 format reconstruction).
- Cemu infrastructure the decompiler only touches in passing (renderer
  type, settings, logging, StringBuf, its precompiled header) is replaced by
  small MIT shims in `tools/latte/shim/`.
