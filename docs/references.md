# Referências

## Fontes principais

| Projeto | O que usamos como referência | Licença |
|---|---|---|
| [centollOS/SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD) | Wind Waker HD recompilado no Switch com deko3d: janela de 4 GiB + `svcMapProcessCodeMemory`, title-takeover, shaders Cemu→GLSL→uam offline, render thread no núcleo 2, áudio via audout com ~80 ms | MPL-2.0 |
| [ZeldaWWHDRecomp/ZeldaWWHDRecomp](https://github.com/ZeldaWWHDRecomp/ZeldaWWHDRecomp) | upstream do anterior (PC); estrutura de runtime/HLE | ver repositório |
| [ApfelTeeSaft/RebrewU](https://github.com/ApfelTeeSaft/RebrewU) | recompilador estático Wii U (RPX → C++); ABI `GuestCPU` / `rebrewu_mem_base` / `rebrewu_call_import` que nosso runtime implementa | **sem licença declarada** — não copiar código; usar como ferramenta externa |
| [PC-PORTERS/SplatPC](https://github.com/PC-PORTERS/SplatPC-Splatoon-Native-PC-Port) | port de Splatoon para PC com RebrewU + Vulkan; perfis de função (`profiles/agmp-v16.*`, EUR v16) | sem licença declarada |

## Otimização (para fases futuras)

* [bejeweled3-nx — optimising functions](https://github.com/ChanseyIsTheBest/bejeweled3-nx/blob/main/docs/optimising-functions.md) — substituir funções quentes recompiladas por versões nativas.
* [nfsmw-nx — HowToDeko3d](https://github.com/StevensND/nfsmw-nx/blob/deko3d-implementation/docs/HowToDeko3d.md) e [deko3d devlog](https://github.com/StevensND/nfsmw-nx/blob/deko3d-implementation/docs/deko3d-devlog.md) — armadilhas práticas do deko3d.
* [sa2-nx — deko3d renderer guide](https://github.com/ChanseyIsTheBest/sa2-nx/blob/main/docs/deko3d-renderer-guide.md) — organização de um renderer deko3d.

## Documentação técnica

* Layouts de estruturas Cafe/GX2/VPAD: cabeçalhos do [wut](https://github.com/devkitPro/wut) e [decaf-emu](https://github.com/decaf-emu/decaf-emu).
* PM4 / registradores Latte (R6xx/R7xx): "R6xx/R7xx 3D Register Reference" da AMD e `Cemu/src/Cafe/HW/Latte`.
* Formato ZArchive (.wua): [Exzap/ZArchive](https://github.com/Exzap/ZArchive).
* deko3d: [devkitPro/deko3d](https://github.com/devkitPro/deko3d) e exemplos `switch-examples/graphics/deko3d`.
