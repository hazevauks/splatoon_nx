# Arquitetura do splatoon_nx

Port por **recompilação estática** do Splatoon (Wii U, `Gambit.rpx`) para o
Nintendo Switch (Horizon OS, AArch64). O código PowerPC do jogo é traduzido
para C++ *offline* (RebrewU); este repositório contém o **runtime** que faz
esse C++ rodar no Switch: memória, sistema operacional (Cafe OS), gráficos,
áudio, input e arquivos.

```
                     ┌───────────────────────────────────────────────┐
  Gambit.rpx ──RebrewU──▶ C++ gerado (gen/, NUNCA no git)            │
                     │   lê/escreve memória via rebrewu_mem_base       │
                     │   chama imports via trampolins pré-link (rbrew_dispatch) │
                     └──────────────┬────────────────────────────────┘
                                    │ GuestCPU* (r3..r10, f1..f8)
       ┌────────────────────────────┼─────────────────────────────────┐
       │ HLE (src/os/hle)  registro módulo.símbolo → função host      │
       ├──────────┬─────────────┬──────────────┬────────────┬─────────┤
       │ coreinit │ gx2         │ vpad/padscore│ snd_core   │ nn_*    │
       │ threads  │ → PM4       │ → InputMapper│ (TODO)     │ (stubs) │
       │ sync/mem │ → Processor │ + Gamepad-   │            │         │
       │ FS/time  │ → deko3d    │   Screen     │            │         │
       └────┬─────┴──────┬──────┴──────┬───────┴────────────┴─────────┘
            │ libnx      │ deko3d      │ hid
            ▼            ▼             ▼
                    Horizon OS (Switch)
```

## 1. Memória (Cafe → Horizon)

O código recompilado endereça a memória do guest como `base + endereço_32bits`.
Reservamos uma janela de **4 GiB** de espaço virtual (`virtmemFindCodeMemory`)
e mapeamos memória real só nas regiões abaixo (`svcMapProcessCodeMemory` +
`svcSetProcessMemoryPermission(RW)`); qualquer outro endereço causa falha
imediata — um bounds check gratuito.

| Região      | Endereço guest | Tamanho | Uso |
|-------------|----------------|---------|-----|
| CODE        | `0x02000000`   | .text   | `.text` do RPX (legível p/ jump tables) |
| MEM2        | `0x10000000`   | 1 GiB   | `.rodata/.data/.bss` + heap padrão (`cos.xml max_size = 0x40000000`) |
| RUNTIME     | `0x60000000`   | 64 MiB  | objetos do runtime visíveis ao guest (OSThread do main, imports de dados, thunks) |
| OVERLAY     | `0xA0000000`   | 448 MiB | overlay arena (`OSEnableOverlayArena`); o Splatoon cria um heap sead fixo aqui |
| LOADER      | `0xC0000000`   | 1 MiB   | stubs `.fimport_*/.dimport_*` (em `0xC00066C0..` no Gambit.rpx) |
| FG BUCKET   | `0xE0000000`   | 64 MiB  | foreground bucket |
| MEM1        | `0xF4000000`   | 32 MiB  | EDRAM do Wii U (aqui RAM comum) |
| SHARED      | `0xF8000000`   | 32 MiB  | fontes do sistema (`OSGetSharedData`) |

Total ≈ 1,6 GiB + pools do deko3d (~300 MiB) → **exige modo title-takeover**
(segurar R ao abrir um jogo e iniciar o hbmenu). Em modo applet há só ~440 MiB.

Heaps (`MEMCreateExpHeapEx`, `MEMCreateFrmHeapEx`, base heaps, e os ponteiros
de função `MEMAllocFromDefaultHeap*`, que são *imports de dados*) são geridos
no host (`src/os/memory/guest_heap.cpp`) — metadados fora da memória do guest,
O(log n), testados no host.

## 2. Threads e sincronização

| Cafe OS | Horizon / libnx |
|---|---|
| 3 núcleos Espresso, núcleo 1 = principal | núcleos 0–2 (o 3 é do sistema) |
| prioridade 0 (alta)…31, padrão 16 | `0x24 + p/2` (padrão libnx = `0x2C`) |
| afinidade CPU0/1/2 | `svcSetThreadCoreMask` |
| `OSCreateThread` cria suspensa | `threadCreate` + `threadStart` no `OSResumeThread` |
| `OSExitThread` | exceção C++ capturada no trampolim da thread |
| OSMutex/OSFastMutex (recursivos) | Mutex libnx + dono/profundidade |
| OSCondition (`OSSignalCond` acorda todos) | CondVar libnx |
| OSSemaphore / OSEvent / OSMessageQueue | Mutex + CondVar (fila continua na memória do guest) |
| `OSDisableInterrupts` | lock global recursivo (único equivalente seguro em host preemptivo) |
| OSAlarm | thread host com fila ordenada, callbacks numa pilha guest própria |

Objetos de sync do guest são **identificados pelo endereço**; o primitivo real
fica numa tabela lateral (16 shards). Blocos liberados do heap limpam a tabela
(`ForgetSyncObjects`).

> **Gargalo:** chamadas recursivas do guest viram recursão C++ no host, então
> a pilha host de cada thread guest é de 4 MiB.

## 3. Endianness (BE → LE)

O PowerPC do Wii U é **big-endian**, o ARM64 do Switch é **little-endian**.
Regras do projeto:

1. A memória do guest permanece **sempre BE**. O código recompilado lê/escreve
   via `mem_read_*/mem_write_*` (com swap); o código HLE usa `be<T>`
   (`src/common/bswap.h`) em todas as structs do guest.
2. Formatos de arquivo (RPX, SARC, Yaz0, BFRES, ZArchive) são lidos com
   `load_be<T>()` — nunca com cast direto.
3. Dados de GPU (vértices, índices, uniforms) estão BE na memória do guest e
   precisam de swap antes do Maxwell: uniforms em palavras de 32 bits;
   vértices **por atributo** (buffers intercalados misturam `float32` com
   cores de 8 bits); índices 16/32 bits conforme `GX2IndexType`.
4. Texturas BCn/RGBA8 são byte-oriented — não precisam de swap, só *detiling*.

> **Gargalo:** swap por draw custa CPU. Plano: cache de buffers por
> (endereço, tamanho) invalidado por `GX2Invalidate`, e/ou swap no shader
> (buscar `uint` e aplicar `bitfieldExtract`/byteswap no GLSL traduzido).

## 4. Gráficos: GX2 → PM4 → deko3d

O `Gambit.rpx` importa `GX2BeginDisplayListEx`, `GX2CallDisplayList`,
`GX2CopyDisplayList`, **`GX2PatchDisplayList`** e `GX2SetContextState`. Display
lists são PM4 bruto na memória do guest que o jogo copia e **remenda por
offset**. Por isso, como no Cemu, o HLE do GX2 **emite PM4** e um único
processador consome PM4 tanto do ring principal quanto das display lists:

```
GX2SetColorBuffer, GX2DrawEx, ...  (src/gfx/gx2/gx2_api.cpp)
        │  pacotes PM4 tipo 3 (SET_CONTEXT_REG, SET_RESOURCE, DRAW_INDEX_*,
        │  + opcodes HLE 0xE0–0xE6: clear, cópia p/ scan buffer, swap, invalidate)
        ▼
Processor (src/gfx/gx2/gx2_state.cpp) ── banco de registradores Latte (64K dwords)
        ▼
DkRenderer (src/gfx/deko/dk_renderer.cpp)
   cache de superfícies (endereço guest → DkImage)
   estados fixos decodificados de DB_DEPTH_CONTROL / CB_BLEND / PA_SU_SC_MODE_CNTL
   uniforms/vértices/índices: copia + swap num ring de upload
   scan buffers TV (1280×720) e DRC (854×480) → compositor → swapchain
```

O device deko3d é criado com `DepthMinusOneToOne | OriginLowerLeft` para
casar com as convenções GL do GX2 sem reescrever viewports.

### Shaders

deko3d só aceita DKSH (binário Maxwell). Pipeline **offline** (no PC,
`docs/build.md` → "Shaders"):

1. **Entrada:** o cache *transferable* do Cemu para o jogo (todos os shaders
   de uma jogatina, com o estado de registradores) e o harvest do console.
2. **Tradução (PC):** R7xx → GLSL com o `LatteDecompiler` do Cemu-nx
   (`third_party/cemu_latte`, MPL-2.0) → `uam` → DKSH, com um `.meta` por
   shader (bindings, layout do `ufBlock`, atributos).
3. **Empacotar:** `shadercache.bin` v2 (formato em `shader_cache.h`) no SD.

No draw, o runtime identifica os shaders **como o Cemu**: hash base
(programa + layout do fetch shader + ligação das entradas do PS + estado) e
hash aux (tipos de textura, alpha test…), calculados pelo próprio código do
Cemu (`src/gfx/latte`). Por isso o HLE do GX2 escreve os mesmos registradores
que o GX2 real. Shaders que faltam vão para `sdmc:/switch/splatoon_nx/harvest/`
como `.lsh`, a mesma entrada do tradutor.

Enquanto faltarem shaders, o draw é pulado (ou, com `SetDebugDrawMissing`,
desenhado em magenta com os shaders de fallback da RomFS, compilados pelo
`uam` no build via `nx_add_shader_program`).

> **Pendências conhecidas da GPU** (ordem sugerida): texturas (detiling AddrLib
> R600 + descriptor sets), alocador real de superfícies, cache de buffers,
> estado de contexto (`GX2SetContextState`), `GX2_PRIMITIVE_MODE_RECTS`,
> `GX2CalcSurfaceSizeAndAlignment` bit-exato, thread de GPU dedicada (como o
> SwitchWakerHD, render thread fixa no núcleo 2).

## 5. Áudio

Parcial: `src/audio/ax_hle.cpp` implementa um AX *silencioso* — o relógio de
frames (callbacks `AXRegisterAppFrameCallback` a cada 3 ms numa pilha guest
própria, das quais o driver do `nw::snd` depende para consumir seus comandos)
e um pool de 96 vozes; os parâmetros de voz são aceitos e ignorados.
`snd_core` (AX) importa 61 funções. Plano: AX voice
mixer no host → `audren` (audio_renderer) do libnx, com uma thread de frame AX
de 3 ms (o AX do Wii U gera frames de 48 kHz a cada 3 ms) e latência alvo de
~80 ms como no SwitchWakerHD. Formatos: `.bfstm` (streams), `.bars`/`.bfsar`.

## 6. Input e a tela do GamePad

* Botões mapeados por posição (layouts Nintendo iguais); `-` fica reservado.
* Giroscópio: o Splatoon mira com o giroscópio do GamePad. As unidades do
  `nn::hid` (g, rotações/s, rotações) são as mesmas do VPAD; o remapeamento
  de eixos (`AxisMap`) é o ponto que precisa de ajuste no hardware.
* Tela do GamePad (DRC), sem segunda tela no Switch:
  * **PiP** (padrão): mapa no canto; tocar nele (portátil) toca o GamePad.
  * **Toque curto em `-`:** abre/fecha o mapa em tela cheia (como o botão de
    mapa do Splatoon 2). Na TV (sem touch), um cursor virtual (analógico
    direito + ZR) substitui o toque — e esses inputs não vão para o jogo.
  * **Segurar `-`:** alterna o modo base (Só TV → PiP → Lado a lado).
* `VPADGetTPCalibratedPoint` converte de volta para o espaço 1280×720.

## 7. Arquivos

* `.wua` (ZArchive do Cemu) é montado **direto do SD**, sem extrair (blocos
  zstd de 64 KiB com cache).
* VFS com volumes Cafe (`/vol/code`, `/vol/content`, `/vol/meta`,
  `/vol/save`) e camadas: `sdmc:/switch/splatoon_nx/mods/content` sobrepõe o
  jogo.
* `.pack` = SARC BE cru; `.szs` = Yaz0 + SARC (validado contra o dump real).

## 8. Gargalos de arquitetura (resumo)

| Área | Risco | Mitigação |
|---|---|---|
| CPU | Espresso 3×1,24 GHz vs A57 3×1,02 GHz; código recompilado é ~2–3× maior | `-O3`, `-ffp-contract=off`, PGO (SwitchWakerHD usa `SwitchPgo.cmake`), hooks nativos em hot paths (math do sead) |
| Paired singles | `ps_*` do Espresso (2×float) são muito usados em math | mapear para NEON `float32x2_t` no codegen |
| Ponto flutuante | `frsp`, FPSCR, NaN/denormais | contração FMA desligada; flags FPSCR só onde o jogo lê |
| Endianness | swap em todo acesso | `REV` é 1 ciclo; evitar swaps redundantes em buffers GPU (cache) |
| Despacho | `rbrew_dispatch` (20k sites de chamada indireta) faz hash O(1); imports caem no registro HLE com `shared_mutex` | congelar o registro HLE após o boot (sem lock) ou pré-resolver trampolins numa tabela densa |
| GPU | shaders só offline | harvest + cache; tradução no PC |
| Memória | 1,6 GiB guest (com overlay arena) + GPU | title-takeover obrigatório; MEM2 configurável |
| Tiling | texturas Latte em macro-tiling 2D | detile no load (CPU) uma vez; depois cache |

Leituras recomendadas para otimização: ver `docs/references.md`.
