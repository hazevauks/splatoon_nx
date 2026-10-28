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

Pré-requisito: Switch com Atmosphère (CFW) e hbmenu.

### Pasta `SD_CARD` (staging)

Todo build do Switch copia o NRO para `SD_CARD/` na raiz do projeto, que
espelha o cartão SD (ignorada pelo git). Desativar com
`-DSPLATNX_SD_CARD_DIR=`.

| Build | Arquivo em `SD_CARD/switch/splatoon_nx/` |
|---|---|
| `build-nx-game` (com código do jogo) | `splatoon_nx.nro` |
| `build-nx` (bootstrap, tela de teste) | `splatoon_nx_bootstrap.nro` |

No hbmenu aparecem como *Splatoon* e *Splatoon (bootstrap)*, autor
*hazevauks*. O ícone vem de `res/icon.jpg` (JPEG 256×256), que é arte do jogo
e por isso fica fora do git; sem ele (ex.: no CI) o NRO usa o ícone padrão do
libnx.

O jogo é copiado uma única vez, à mão (o `.wua` é lido direto do SD, sem
extrair):

```bash
cp "Splatoon (USA) (En,Fr,Es) (Rev 2).wua" SD_CARD/switch/splatoon_nx/game.wua
```

Depois, copie **o conteúdo** de `SD_CARD/` para a raiz do cartão (mesclando
com a pasta `switch/` existente). Layout final:

```
sdmc:/switch/splatoon_nx/splatoon_nx.nro
sdmc:/switch/splatoon_nx/splatoon_nx_bootstrap.nro
sdmc:/switch/splatoon_nx/game.wua            ← seu dump (ou game/{code,content,meta})
sdmc:/switch/splatoon_nx/shadercache.bin     ← gerado pelo pipeline de shaders (ainda não existe)
sdmc:/switch/splatoon_nx/mods/content/...    ← opcional, sobrepõe o jogo
sdmc:/switch/splatoon_nx/mlc01/               ← armazenamento do sistema (layout do mlc01 do Cemu)
sdmc:/switch/splatoon_nx/logs/               ← criado pelo NRO
sdmc:/switch/splatoon_nx/save/               ← criado pelo NRO
```

**`mlc01/`** é o armazenamento do sistema do Wii U. O NRO grava nele (a
biblioteca de Mii, FFL, cria seu banco `FFL_HDB.dat` em
`usr/save/00050010/1004a100/user/common/db/` no boot). Opcional: os recursos de
Mii do título de sistema `0005001B10056000` (pasta `content/` com
`FFLResHigh.dat`…, do seu próprio console, mesmo caminho do Cemu) em
`mlc01/sys/title/0005001b/10056000/content/` — só são usados para desenhar os
Miis.

O `.wua` tem ~1,5 GiB, então funciona em cartão FAT32 (limite de 4 GiB por
arquivo) ou exFAT. Para atualizar só o NRO, use o nxlink
(`nxlink -s SD_CARD/switch/splatoon_nx/splatoon_nx.nro`, com o hbmenu
aberto e pressionando Y) em vez de tirar o cartão.

### Executar

Abra em **modo title-takeover**: segure R ao abrir qualquer jogo instalado →
hbmenu → *Splatoon NX*. Pelo álbum (modo applet) só há ~440 MiB e o NRO
recusa iniciar. Logs em `sdmc:/switch/splatoon_nx/logs/`.

## Código do jogo (recompilação)

### Versão do jogo e perfil `agme-v16`

O dump desta máquina é **USA (AGME01, `0005000010176900`), title_version
16**, e o `Gambit.rpx` dele é **byte-idêntico** ao EUR (AGMP01) v16 que o
SplatPC suporta — SHA-256 `45ECD1ED…308E5`. O executável do Splatoon é
region-free; as regiões diferem só no `content/`. (O `.wua` também traz um
`app.xml`/`cos.xml` de outro título, `0005001010060000`, na mesma pasta
`code/`; as ferramentas ficam com o primeiro, o do Splatoon, e renomeiam
duplicatas para `.dupN`.)

[`profiles/agme-v16.entries`](../profiles/agme-v16.entries) é a lista de
inícios de função extras (`--analyzer-entries`) derivada **do próprio RPX**
por [`tools/derive_entries.py`](../tools/derive_entries.py): endereços
referenciados por relocação/dados ou alvos de `b` (tail call), precedidos
por `blr`/`b`/`bctr`, menos os rótulos de jump table de uma auditoria base.
O RebrewU re-verifica cada entrada. Resultado no analisador:

| Perfil | Funções |
|---|---|
| nenhum | 94 988 |
| SplatPC `agmp-v16` (curado) | 96 300 |
| **`agme-v16` (nosso)** | **96 491** — contém as 96 300 + 191 que passam nas mesmas verificações |

### Passo a passo

1. Recompilador: o fork do RebrewU que vem no SplatPC (`recompiler/`, tem
   `--analyzer-entries`, `--hooks` e shards). Clone **fora** deste repositório
   e compile com o clang64 (o código assume os includes transitivos do MSVC,
   daí o `-include algorithm`):

   ```bash
   git clone https://github.com/PC-PORTERS/SplatPC-Splatoon-Native-PC-Port ../SplatPC
   cmake -S ../SplatPC/recompiler -B ../SplatPC/recompiler/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS="-include algorithm"
   cmake --build ../SplatPC/recompiler/build --target rebrewu
   ```

2. (Opcional) regenerar o perfil — só se o RPX mudar:

   ```bash
   ../SplatPC/recompiler/build/bin/rebrewu audit --rpx dump/<titulo>/code/Gambit.rpx -o gen-work/audit-base
   python tools/derive_entries.py dump/<titulo>/code/Gambit.rpx profiles/agme-v16.entries gen-work/audit-base/inventory.json
   ```

3. Recompilar (~4 min, ~444 MB de C++ em 590 shards):

   ```bash
   ../SplatPC/recompiler/build/bin/rebrewu recompile --rpx dump/<titulo>/code/Gambit.rpx --analyzer-entries profiles/agme-v16.entries -o gen
   ```

4. Compilar o NRO com o jogo (shell do devkitPro; ~45 min a `-O2` em 4 núcleos;
   `-DSPLATNX_GAME_OPT=-O3` troca o nível):

   ```bash
   cmake -B build-nx-game -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake -DSPLATNX_GENERATED_DIR=$PWD/gen
   cmake --build build-nx-game -j4
   ```

### Como o código gerado se liga ao runtime

* `#include <rebrewu_runtime.h>` resolve para **nosso**
  [`src/runtime/rebrewu_runtime.h`](../src/runtime/rebrewu_runtime.h)
  (`CPUState`, acessos BE à memória, comparações, `rlwinm`, `fctiwz`, e as
  instruções *paired-single* decodificadas em tempo de compilação via
  `rbrew_ps_constant<palavra>`), escrito a partir dos manuais do 750CL. O
  header do port do SplatPC não tem licença e não é usado.
* `Gambit_game_register` registra as ~96,5 mil funções numa tabela hash
  (`src/runtime/rebrewu_runtime.cpp`); `rbrew_dispatch` / `rbrew_call_indirect`
  consultam essa tabela e, se não acharem, o registro de HLE.
* **Imports:** o código recompilado usa os endereços **pré-link** do RPX —
  chamadas vão para trampolins em `0x02D0xxxx` e variáveis importadas (ex.:
  `MEMAllocFromDefaultHeap` em `0x02D0B8F8`) são lidas ali também. O loader
  extrai esses *aliases* das relocações (`REL24` e pares `HA/LO`,
  `RpxImage::ImportAliases`), o HLE é ligado neles e os valores das variáveis
  são escritos no endereço pré-link (`hle::BindImports`). Os stubs vazios que
  o RebrewU gera em `0xC000xxxx` são ignorados no registro.
* `Gambit_data.cpp` (cópia de `.rodata/.data`) é excluído do build: o loader
  mapeia as seções direto do RPX.

🚫 **Nunca** faça commit de `*.wua`, `*.rpx`, `dump/`, `gen/`, caches de
shader ou qualquer arquivo derivado do jogo (o `.gitignore` já bloqueia).
Por isso o CI compila só o runtime; o NRO completo é compilado localmente
(ou num *self-hosted runner* com o dump).

## Shaders (pipeline offline, em construção)

Entrada principal: o cache *transferable* do Cemu para o Splatoon
(`<titleid>_shaders.bin`), que guarda todo shader Latte usado numa jogatina
completa — programas R7xx crus, fetch shaders e o estado de registradores
necessário para recompilá-los. O pacote de shaders do tico-Cemu já traz um
(`shader_packs/deko/0005000010176900.zip`). Tudo fica em `gen-work/`
(ignorado pelo git: são dados derivados do jogo).

```bash
python tools/extract_cemu_dicts.py ../tico-Cemu/src gen-work/cemu   # dicionários zstd do Cemu (MPL-2.0)
./build-host/cemu_shader_cache gen-work/cemu/0005000010176900_shaders.bin \
    gen-work/cemu/cemu_reg_dict.zst gen-work/cemu/cemu_shader_dict.zst \
    --extract gen-work/cemu/splatoon_shaders
# Splatoon USA: 3134 vertex + 2962 pixel shaders, 0 geometry
```

Cada `.lsh` extraído tem tipo, hashes do Cemu, o estado de registradores
compactado e os programas (fetch + vertex, ou pixel).

Depois, decompilar para GLSL e compilar para DKSH:

```bash
./build-host/latte_translate gen-work/cemu/splatoon_shaders gen-work/cemu/glsl_uam
DEVKITPRO=/c/msys64/opt/devkitpro bash tools/latte/compile_uam.sh gen-work/cemu/glsl_uam gen-work/cemu/dksh 4
```

`latte_translate` usa o decompilador do Cemu (`third_party/cemu_latte`,
MPL-2.0, só no PC) e já escreve GLSL aceito pelo `uam`: o layout de recursos
do Vulkan sem o `set` (o deko3d liga recursos por estágio) e os builtins de
vértice/instância com nomes do GL. Ao lado de cada `.glsl` vai um `.meta`
com o contrato do shader (bindings de texturas e uniform blocks, layout do
`ufBlock`, uniforms remapeados, locations dos atributos).

```bash
python tools/latte/pack_shader_cache.py gen-work/cemu/glsl_uam gen-work/cemu/dksh_all gen-work/cemu/shadercache.bin
# Splatoon USA: 6088 shaders (3126 VS + 2962 PS), 50.8 MiB
```

Pendências:
- 8 vertex shaders usam 17 atributos e o `uam` do devkitPro aceita 16;
  falta compilar um `uam` com o patch de 32 atributos (o mesmo do Cemu-nx /
  tico-Cemu, `uam-32-vertex-attributes.patch`).
- O runtime já lê o `shadercache.bin` v2 e acha os shaders pelos hashes do
  Cemu (a porta dos hashes reproduz 6096/6096 base e 6095/6096 aux do cache
  do Cemu). Falta ligar os recursos de cada shader conforme o `.meta`
  (ufBlock, uniform buffers, atributos crus, texturas) para desenhar.

Shaders que o console não achar no cache ficam em
`sdmc:/switch/splatoon_nx/harvest/*.lsh`; copie para o PC, traduza e compile
essa pasta como acima e empacote junto com o cache do Cemu (pares extras de
pastas `meta dksh` no fim; a primeira entrada de cada hash vence):

```bash
./build-host/latte_translate gen-work/harvest1 gen-work/harvest1_glsl
DEVKITPRO=/c/msys64/opt/devkitpro bash tools/latte/compile_uam.sh gen-work/harvest1_glsl gen-work/harvest1_dksh 8
python tools/latte/pack_shader_cache.py gen-work/cemu/glsl_v2 gen-work/cemu/dksh_all gen-work/shadercache.bin \
    gen-work/harvest1_glsl gen-work/harvest1_dksh
```

## CI (GitHub Actions)

`.github/workflows/build.yml`:
* **switch** — container oficial `devkitpro/devkita64`, gera `splatoon_nx.nro`
  (artefato por 7 dias; o upload não derruba o build se a cota de artefatos
  da conta estiver cheia).
* **host-linux / host-windows** — compila as ferramentas de PC e roda os testes.
