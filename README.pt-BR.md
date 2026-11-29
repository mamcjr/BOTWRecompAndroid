# BOTWRecompAndroid — Mali Edition

[English](README.md) | **Português**

Fork independente do [BOTWRecompAndroid](https://github.com/mamcjr/BOTWRecompAndroid), com foco integral em GPUs ARM Mali. O dispositivo de referência para os testes será o Motorola Edge 60, com Dimensity 7300 e Mali-G615 MC2.

## Objetivos do fork

- Melhorar desempenho sustentado, estabilidade e frame pacing em Mali.
- Otimizar a tradução NVN → Vulkan, renderização em tiles, shaders, texturas e sincronização.
- Reduzir consumo de RAM, largura de banda e pressão térmica.
- Investigar caminhos gráficos especializados para Mali, guiados por benchmarks.

O suporte a outras GPUs não é prioridade. Outras Mali também precisam de validação independente. Este fork está em desenvolvimento; os resultados do upstream não representam testes realizados neste fork.

[Releases do fork](https://github.com/VictorGNW/BOTWRecompAndroid/releases) · [Reportar problemas](https://github.com/VictorGNW/BOTWRecompAndroid/issues)

## Documentação e créditos do upstream

O histórico e as instruções originais estão disponíveis no [README do upstream](https://github.com/mamcjr/BOTWRecompAndroid/blob/main/README.pt-BR.md). Nenhum arquivo do jogo ou DLC é distribuído. Use seus próprios arquivos legalmente obtidos. Consulte [LICENSE](LICENSE) e [NOTICE.md](NOTICE.md).

## Créditos

- [peiikai](https://github.com/peiikai), pelo [LAS Recomp](https://github.com/peiikai/LASRecomp), o recompilador e o
  runtime de onde este projeto parte (MIT, ver [LICENSE](LICENSE)). O README original fica em [docs/las/](docs/las/).
- [LASRecompAndroid](https://github.com/mamcjr/LASRecompAndroid), o porte dele para Android: o app, a compilação do
  código do jogo no celular, os controles de toque, os mods, a compatibilidade do driver e os menus em português.
- [Revivedx](https://github.com/Revivedx), pelo [SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp) (MIT),
  a referência para a 1.8.2: ritmo de quadros, resolução interna, as correções do kernel do SDK 20, setjmp.
- [Nycolazs](https://github.com/Nycolazs), pelo LASRecomp-Android-Plus (MIT): compatibilidade de drivers Vulkan.
- A decompilação [zeldaret/botw](https://github.com/zeldaret/botw) e o [open-ead/sead](https://github.com/open-ead/sead),
  pelo que se sabe do código do jogo.
- O launcher do Dusklight, o estilo da tela inicial.
- Upscaling e anti-aliasing: [AMD FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (MIT),
  [Qualcomm Snapdragon GSR](https://github.com/SnapdragonStudios/snapdragon-gsr) (BSD-3-Clause),
  [SMAA](https://github.com/iryoku/smaa) (MIT).
- Bibliotecas: [SDL](https://libsdl.org) (zlib), [Dear ImGui](https://github.com/ocornut/imgui) (MIT),
  [libadrenotools](https://github.com/bylaws/libadrenotools) (BSD-2-Clause), [volk](https://github.com/zeux/volk) (MIT),
  [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) (MIT),
  [shaderc](https://github.com/google/shaderc) (Apache 2.0), [FFmpeg](https://ffmpeg.org) (LGPL),
  [LZ4](https://github.com/lz4/lz4) (BSD-2-Clause), [Capstone](https://www.capstone-engine.org) (BSD-3-Clause),
  [Unicorn](https://www.unicorn-engine.org) (GPLv2, compilado do código-fonte por `android/deps/build_unicorn.sh`),
  [Python](https://www.python.org) (PSF) e [Zig](https://ziglang.org) (MIT) para a compilação no celular.
- O driver Turnip do [Mesa](https://www.mesa3d.org) (MIT), que os jogadores carregam por conta própria.
- Fontes: [Baloo 2](https://github.com/EkType/Baloo2) (OFL), DejaVu Sans (licença Bitstream Vera). O robô do Android
  é reproduzido ou modificado a partir de trabalho criado e compartilhado pelo Google (CC BY 3.0).
- Contribuições por pull request:
  - [3122380113](https://github.com/3122380113): a compilação sem FFmpeg de volta
    ([#97](https://github.com/mamcjr/BOTWRecompAndroid/pull/97)); o som que voltava mudo depois de o app ficar em
    segundo plano ([#96](https://github.com/mamcjr/BOTWRecompAndroid/pull/96)).
  - [todwang96](https://github.com/todwang96): o heap da GPU ligado no Adreno 7xx com o Turnip, sem ele o texto ficava em
    branco ([#103](https://github.com/mamcjr/BOTWRecompAndroid/pull/103)).
  - [Ureta93](https://github.com/Ureta93): arquivos de configuração salvos com quebras de linha do Windows
    ([#187](https://github.com/mamcjr/BOTWRecompAndroid/pull/187)).
  - [Propinbo](https://github.com/Propinbo): o Link volta a se desfazer em luz na viagem rápida, em vez de ficar azul
    chapado e sumir ([#210](https://github.com/mamcjr/BOTWRecompAndroid/pull/210)); quadros de 30 fps exibidos por igual
    em telas de 60 Hz, sem o tranco de 50 / 16,7 ms ([#183](https://github.com/mamcjr/BOTWRecompAndroid/pull/183)); sem
    erros de validação de pontos e cópias vazias ([#255](https://github.com/mamcjr/BOTWRecompAndroid/pull/255)); um
    benchmark embutido ([#278](https://github.com/mamcjr/BOTWRecompAndroid/pull/278)).
  - [ilovz73ai-sketch](https://github.com/ilovz73ai-sketch): o movimento do celular na tela interna de um dobrável
    ([#284](https://github.com/mamcjr/BOTWRecompAndroid/pull/284)).
  - [3122380113](https://github.com/3122380113): o toque de três dedos do quadro de diagnóstico com os controles de toque
    escondidos ([#252](https://github.com/mamcjr/BOTWRecompAndroid/pull/252)).
- Feito com o [Claude Code](https://claude.com/claude-code) (Anthropic).

*The Legend of Zelda* e *Breath of the Wild* são marcas da Nintendo. Este projeto não é afiliado nem endossado pela
Nintendo.
