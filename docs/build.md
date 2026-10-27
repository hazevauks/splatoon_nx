# Build, ferramentas e fluxo de trabalho

## Ferramentas nesta máquina (verificado em 2026-10-27)

| Ferramenta | Onde | Versão | Status |
|---|---|---|---|
| devkitPro (msys2 próprio) | `C:\msys64\opt\devkitpro` | updater 3.0.3 | ✔ |
| devkitA64 (GCC) | `…\devkitA64` | r30, GCC 16.1.0, binutils 2.46 | ✔ atualizado |
| libnx | `…\libnx` | 4.12.0 | ✔ atualizado |
| deko3d | `…\libnx` (`libdeko3d.a`) | 0.5.0 | ✔ atualizado |
| uam (compilador de shaders) | `…\tools\bin\uam.exe` | 1.1.0 | ✔ |
| switch-tools (elf2nro, nacptool) | `…\tools\bin` | 1.13.1 | ✔ |
| switch-cmake / dkp-cmake-common-utils | | 1.5.2 / 1.5.3 | ✔ |
| portlibs: zlib / zstd / SDL2 / openal / mesa | | 1.3.1 / ✔ / 2.28.5 / 1.21.1 / 20.1.0 | ✔ |
| CMake + Ninja (para o Switch) | msys2 do devkitPro | 4.0.2 | ✔ |
| CMake + Ninja + clang (ferramentas PC) | `C:\msys64\clang64` | 4.4.4 / 1.13.2 / LLVM 23 | ✔ |
| Git / GitHub CLI | | 2.55 / 2.101 (logado) | ✔ |
| Python | | 3.12.10 | ✔ |
| devkitPPC | | r50 (r51 disponível) | desatualizado, **não usado** aqui |
| Docker / WSL | | — | não instalados (não precisa: CI usa GitHub Actions) |

Para atualizar o devkitPro: abra o shell `C:\msys64\opt\devkitpro\msys2\msys2.exe`
e rode `pacman -Syu`.

> O CMake do devkitPro **recusa** rodar fora do msys2 dele
> (`dkp-initialize-path.cmake`). Use sempre o shell do devkitPro para o build
> do Switch.

## Build do Switch (local)

No shell msys2 do devkitPro:

```bash
cd /c/Users/Usuario/Desktop/splatoon_nx
cmake -B build-nx -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake
cmake --build build-nx
# -> build-nx/splatoon_nx.nro
```

Sem `SPLATNX_GENERATED_DIR`, o NRO roda em **modo bootstrap**: monta o jogo,
carrega o `Gambit.rpx` na memória do guest e mostra uma tela de teste
(apresentação deko3d, input, giroscópio, toque e os modos da tela do GamePad).

## Ferramentas de PC

No PowerShell/Git Bash (com `C:\msys64\clang64\bin` no PATH):

```bash
cmake -B build-host -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build-host
./build-host/splatnx_tests
./build-host/wua_extract list "Splatoon (USA) (En,Fr,Es) (Rev 2).wua" code/
./build-host/wua_extract extract "Splatoon (USA) (En,Fr,Es) (Rev 2).wua" dump
./build-host/rpx_info dump/0000000000000000_v0/code/Gambit.rpx --imports
./build-host/sarc_tool list dump/0000000000000000_v0/content/Pack/Env.pack
```

## Instalação no Switch

```
sdmc:/switch/splatoon_nx/splatoon_nx.nro
sdmc:/switch/splatoon_nx/game.wua            ← seu dump (ou game/{code,content,meta})
sdmc:/switch/splatoon_nx/shadercache.bin     ← gerado pelo pipeline de shaders
sdmc:/switch/splatoon_nx/mods/content/...    ← opcional, sobrepõe o jogo
```

Abra em **modo title-takeover** (segure R ao abrir qualquer jogo → hbmenu).
Logs em `sdmc:/switch/splatoon_nx/logs/`.

## Código do jogo (recompilação)

1. Recompilador: [RebrewU](https://github.com/ApfelTeeSaft/RebrewU) (também
   usado pelo SplatPC). Clone-o **fora** deste repositório.
2. `rebrewu analyze --rpx Gambit.rpx` / `rebrewu recompile --rpx Gambit.rpx --output gen/`
3. `cmake -B build-nx … -DSPLATNX_GENERATED_DIR=$(pwd)/gen`
4. O C++ gerado precisa definir `splatnx_guest_call(GuestCPU*, uint32_t)`
   (despacho de chamadas indiretas) — escreva o adaptador para a saída do
   RebrewU em `gen/` ou peça ao recompilador.

⚠️ **Versão do jogo:** o dump desta máquina é **USA (AGME01,
`0005000010176900`), title_version 16**. Os perfis do SplatPC
(`profiles/agmp-v16.*`) são para **EUR (AGMP01) v16** — os endereços de
função diferem; geraremos um perfil `agme-v16` próprio. O `.wua` também
contém um `app.xml`/`cos.xml` de outro título (`0005001010060000`) na mesma
pasta `code/`; as ferramentas ficam com o primeiro (o do Splatoon) e renomeiam
duplicatas para `.dupN`.

🚫 **Nunca** faça commit de `*.wua`, `*.rpx`, `dump/`, `gen/`, caches de
shader ou qualquer arquivo derivado do jogo (o `.gitignore` já bloqueia).
Por isso o CI compila só o runtime; o NRO completo é compilado localmente
(ou num *self-hosted runner* com o dump).

## CI (GitHub Actions)

`.github/workflows/build.yml`:
* **switch** — container oficial `devkitpro/devkita64`, gera `splatoon_nx.nro`
  (artefato por 7 dias; o upload não derruba o build se a cota de artefatos
  da conta estiver cheia).
* **host-linux / host-windows** — compila as ferramentas de PC e roda os testes.
