# splatoon_nx

Port não oficial do **Splatoon (Wii U)** para o **Nintendo Switch** por
recompilação estática do `Gambit.rpx` (PowerPC → C++ → AArch64), com
renderização em **deko3d**.

> Este repositório não contém código, assets nem arquivos da Nintendo.
> Você precisa do seu próprio dump do jogo. Nada derivado do dump
> (`.wua`, `.rpx`, código recompilado, caches de shader) deve ser commitado.

## Estado

| Módulo | Estado |
|---|---|
| Ferramentas PC (`wua_extract`, `sarc_tool`, `rpx_info`) | ✔ funcionando contra o dump real |
| Loader RPX (zlib, imports, 402 508 relocações do Gambit.rpx) | ✔ validado no host |
| Memória guest (janela 4 GiB, MEM1/MEM2, heaps Exp/Frm) | ✔ compila; heaps testados no host |
| Threads / sync / tempo / alarms (coreinit → libnx) | ✔ compila; falta teste com código do jogo |
| FS (`FSOpenFile`… → VFS, `.wua` direto do SD) | ✔ |
| GX2 → PM4 → deko3d (alvos, clears, estados, draws, scan buffers, compositor) | 🟡 bring-up (sem texturas ainda) |
| Shaders (cache do Cemu → R7xx→GLSL→uam→DKSH no PC) | 🟡 tradutor pronto (6 096 shaders do Splatoon → GLSL); falta empacotar e ligar no renderer |
| Input (VPAD, giroscópio, toque, tela do GamePad com PiP/mapa/cursor) | ✔ compila; ajuste de eixos no hardware |
| Áudio (AX → audren) | 🟡 AX silencioso: relógio de frames de 3 ms e vozes; mixer pendente |
| Código recompilado (RebrewU, perfil `agme-v16` = 96 491 funções, runtime próprio) | 🟡 gera e compila; não testado no console |

## Início rápido

* Build e ferramentas: [docs/build.md](docs/build.md)
* Arquitetura e gargalos: [docs/architecture.md](docs/architecture.md)
* Referências: [docs/references.md](docs/references.md)

## Estrutura

```
src/common     byteswap (be<T>), log
src/assets     Yaz0, SARC, ZArchive (.wua), VFS com volumes Cafe
src/loader     RPX/RPL (ELF32 BE + extensões Cafe)
src/os         memória guest, HLE registry, coreinit (threads, sync, tempo, MEM, FS), proc_ui
src/gfx/gx2    estruturas GX2, emissor/processador PM4, formatos
src/gfx/deko   backend deko3d, cache de shaders
src/input      HID → VPAD, tela do GamePad (DRC)
src/platform   main do Switch
src/runtime    interface do código recompilado (CPUState, despacho, paired singles)
profiles       perfil de funções do Gambit.rpx (agme-v16)
tools          ferramentas de PC (wua_extract, sarc_tool, rpx_info, cemu_shader_cache, latte/ tradutor de shaders)
third_party    cemu_latte: decompilador de shaders do Cemu (MPL-2.0, só no PC)
tests          testes de host
```
