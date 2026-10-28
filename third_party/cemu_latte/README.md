# cemu_latte — Cemu's Latte shader code and AddrLib (MPL-2.0)

The decompiler is used only by the **PC-side** shader translator
(`tools/latte/`). The Switch runtime links the parts it needs at draw time
through `src/gfx/latte` (`splatnx_cemu_latte`): fetch-shader parsing, the
shader identity hashes, GX2 texture registers and AddrLib detiling.

- Source: [Cemu-nx](https://github.com/NaGaa95/Cemu-nx) commit
  `4b465cf525e740d183b599a3197b64c8baa381d1` (2026-10-20), itself based on
  [Cemu](https://github.com/cemu-project/Cemu). Copied via tico-Cemu
  `9e65c7f7`, whose copies are byte-identical to that Cemu-nx commit. Paths
  are kept as in Cemu's `src/` so the original `#include`s resolve.
- License: Mozilla Public License 2.0 (`LICENSE.txt`). MPL is file-level
  copyleft: these files stay MPL; the rest of splatoon_nx stays MIT.
- Files are copied unchanged, except where noted below.
- `src/glue/LatteShaderGlue.cpp`: excerpts from `LatteShader.cpp` and
  `LatteTextureLegacy.cpp` (PS input table, GX2 format reconstruction).
- `src/Cafe/HW/Latte/LatteAddrLib/`: copied unchanged from that Cemu-nx
  commit (byte-identical).
- `src/glue/LatteTextureDetile.cpp`: per-level setup and addressing from
  `LatteTextureLoader.cpp` (`LatteTextureLoader_begin` / `_GetInput`),
  copying texels as stored instead of decoding them.
- Cemu infrastructure the decompiler only touches in passing (renderer
  type, settings, logging, StringBuf, its precompiled header) is replaced by
  small MIT shims in `tools/latte/shim/`.
