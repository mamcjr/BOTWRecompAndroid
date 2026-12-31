# BOTWRecompAndroid

[English](README.md) | **Português**

[![Listed on PlayPorted](https://playported.com/badge.svg)](https://playported.com/ports/754-the-legend-of-zelda-breath-of-the-wild/) [![Discord](https://img.shields.io/badge/Discord-Mamcjr%20Ports-5865F2?logo=discord&logoColor=white)](https://discord.gg/XvfThEkx8S)

Um porte de *The Legend of Zelda: Breath of the Wild* (Nintendo Switch, versões **1.0.0, 1.6.0, 1.8.2 e 1.9.0**) para
Android. **Não é emulação do Switch**: o código do jogo pode ser recompilado em C para o celular ou, no modo nativo
experimental, executado diretamente na CPU ARM64. A API gráfica do jogo (NVN) é traduzida para Vulkan.

O projeto parte do motor do **[LAS Recomp](https://github.com/peiikai/LASRecomp)**, de peiikai (uma recompilação de
*Link's Awakening*), e do seu porte para Android, o **[LASRecompAndroid](https://github.com/mamcjr/LASRecompAndroid)**.

> [!WARNING]
> **Beta.** Testado principalmente em um celular (POCO F7 Ultra, Adreno 830, driver Mesa Turnip). O desempenho e a
> compatibilidade variam entre aparelhos; espere bugs, sobretudo em GPUs ainda não testadas fisicamente. Veja as
> [notas da 0.9.6-beta](https://github.com/mamcjr/BOTWRecompAndroid/releases/tag/v0.9.6-beta) e as
> [notas de desenvolvimento](docs/BOTW-PORT.md).

## Plataforma suportada

Android é o único alvo do aplicativo. Os ports e pacotes desktop foram descontinuados em 2026-10-22.
Windows, Linux e macOS podem continuar sendo usados como ambientes de desenvolvimento com o Android SDK/NDK.

## Estado

- **Jogável** da tela de título até o mundo, com saves, no POCO F7 Ultra testado. As quatro versões listadas são
  suportadas no modo recompilado. O modo nativo foi testado com 1.0.0 e 1.9.0; 1.6.0 e 1.8.2 ainda precisam de testes
  nesse modo.
- **Código do jogo:** escolha o modo Recompilado (compila o código uma vez no celular) ou Nativo experimental (dispensa
  essa compilação). Quem configurou o modo Recompilado pode alternar para o Nativo depois.
- **Arquivos do jogo:** copie os dados extraídos para a pasta do app ou, desde a **0.2.3-beta**, use-os no lugar, sem
  uma cópia extra de cerca de 16 GB. Usar no lugar exige acesso a todos os arquivos do Android, e a pasta original
  precisa continuar disponível.
- **DLC, saves e mods:** instale os dados extraídos do seu Passe de Expansão; importe ou exporte saves em ZIP ou importe
  uma pasta de saves de emulador; use mods, inclusive os que adicionam arquivos e pastas de mod do DLC. O uso de mods
  no lugar ainda precisa de mais testes.
- **Vídeo e controles:** opção de 60 fps nas versões do jogo compatíveis e cutscenes a 60 fps experimentais,
  proporção livre da tela, resoluções interna e de saída, upscaling FSR 1 ou Snapdragon GSR 1, FXAA/SMAA, controles de
  toque e físicos e giroscópio. O app oferece escolha de driver Vulkan e opções de compatibilidade.
- **Geração de quadros (LSFG), opcional:** a geração de quadros do Lossless Scaling com o seu próprio `Lossless.dll`
  (Lossless Scaling para Windows, não incluído; coloque-o em `Download/`, `LSFG/` ou `Documents/Emulation/bios/`), de 2x a
  4x, em Vídeo. O código da geração de quadros é GPL-3.0-or-later, então **um APK com ele é GPL-3.0-or-later como um
  todo**: veja o [NOTICE.md](NOTICE.md).
- **S2NFG e S2NSR, opcionais e experimentais (0.9.0):** geração de quadros a partir da profundidade e da câmera do próprio
  jogo, sem `Lossless.dll`, e um upscaler que roda uma rede pequena na NPU do celular (só Snapdragon 8 Gen 2, 8 Gen 3,
  8 Elite e 8 Elite Gen 5). Os dois vêm do Swap2-Native e ficam desligados por padrão. Os APKs das releases levam o
  runtime QNN da Qualcomm, proprietário, para a NPU: veja o [NOTICE.md](NOTICE.md).
- **0.3.0:** crashes e travamentos depois de 30+ minutos nas GPUs Mali, a dissolução da viagem rápida, folhas
  surgindo no chão, as janelas do estábulo e as telas de carregamento na proporção livre, taxa de 40 / 45 fps, 30 fps
  uniformes em telas de 60 Hz, botões de toque para as flechas e o álbum, e duas opções em Compatibilidade do driver:
  as variáveis do próprio driver e a memória do jogo por arquivo compartilhado para Mali e Xclipse (experimental).
- **0.3.2:** menos crashes com a câmera do Slate, as sombras vermelhas no Adreno 840 corrigidas, o HUD da proporção
  livre sem pulos depois da pausa, a luneta com barras e o inventário sem piscar, uma opção para deixar o minimapa
  embaixo com os controles de toque, e a mira firme ao girar o celular.
- **0.3.3:** menos crashes em sessões longas na Mali, a grama preta na Mali corrigida, e menos memória usada em
  celulares com menos de 6 GB de RAM.
- **0.3.4:** o perfil de economia de RAM agora é ativado automaticamente só em aparelhos com até 4 GB. Os de 6 GB
  voltam às configurações normais de texturas, buffers e cache; a opção manual continua disponível.
- **0.4.0:** geração de quadros opcional (LSFG, com o seu próprio `Lossless.dll`), um overlay novo (compacto /
  detalhado, com gráficos), o FPS não fica mais preso abaixo do normal depois de um menu ou de salvar, e o limite de
  pipelines no Xclipse e em toda GPU que não é Adreno.
- **0.4.1:** modo de pouca RAM mais rápido em aparelhos de 4 GB (Galaxy Tab A9+: de ~5 para 11-15 fps no mundo, sem
  o chão faltando nem as letras piscando nos menus), vibração nos motores do controle ou no do celular, 30 fps quando
  o celular esquenta demais, o jogo pausado em segundo plano, e telas 4:3 / 16:10 com faixas em vez da imagem
  espremida.
- **0.4.2:** mais rápido nos celulares com Turnip em que a GPU esperava pela CPU (Galaxy Tab A9+: de ~15 para ~19 fps
  no mundo), economia de RAM escolhida em Vídeo (Automático / Ligado / Desligado) e saída Automática em 720p com a
  economia de RAM ligada.
- **0.4.3:** a geração de quadros pede ao Android a taxa de tela de que precisa (60 fps x 2: 120 Hz) e passa a
  funcionar em telas rápidas que o Android deixava a 60 Hz; o menu diz quando nenhum quadro gerado cabe.
- **0.4.4:** velocidade normal logo depois de um menu (antes ficava ~12 s mais lento depois de cada um), sem ficar
  muito tempo a 20 fps depois de um engasgo, geração de quadros em GPUs sem descritores nulos (Mali) e um botão
  para importar o Lossless.dll.
- **0.4.5:** shaders liberados ao reiniciar o jogo e, na Mali e nas outras GPUs não Adreno, depois de minutos sem
  uso (#450); FXAA e FSR 1 mais leves; relógio do modo Nativo certo nos MediaTek; o áudio auxiliar e a reverberação
  3D do jogo (vindos do TOTKDroid).
- **0.4.6:** a água que perdia a colisão depois de um tempo (#296), velocidade normal 1 s depois de carregar em
  vez de 10 (#465), controles de toque escondidos por um sensor de digital (#477), sem fechar com os vídeos ou o
  arquivo da DLC faltando ou danificado, travas mais seguras no modo Nativo na 1.0.0 / 1.6.0, filtro bilinear em
  GPUs Mali que não o têm para alguns formatos, e pré-aquecimento de pipelines opcional.
- **0.4.7:** o mapa e o minimapa escuros com a Economia de RAM ligada (#471 #478), a opção Vídeo > Sombras,
  Taxa de quadros 40 / 45 pela maior taxa da tela, menos esperas por shaders (os urgentes primeiro, um cache da
  tradução), slots de textura na Mali sem esperas, e um relatório de travamento no log (#401).
- **0.4.8:** correções para threads do jogo que podiam esperar para sempre (esperas com prazo resistem a uma
  mudança de hora, uma espera cancelada não parece mais uma trava obtida), um relatório de travamento que mostra
  onde está a thread principal do jogo (#401), slots de textura sem esperas em toda GPU, e o trabalho de compute
  na Mali encadeado sem barreiras a mais.
- **0.4.9:** Configurações > Turnos por núcleo como no Switch (experimental, desligado), para o travamento
  depois de alguns minutos (#401); um relatório de travamento mais completo; aspecto Livre em telas mais
  quadradas que 16:9 (#474); e as constantes dos shaders na Mali copiadas só onde mudam.
- **0.4.10:** uma correção para o travamento depois de alguns minutos na Mali e no driver de fábrica da
  Qualcomm (#401): o que os shaders gravam volta para a memória do jogo palavra por palavra, sem desfazer o
  que o próprio jogo escreveu.
- **0.4.11:** num Adreno 6xx com 8 GB de RAM ou menos, o Automático deixa a memória do jogo fora da GPU, e o
  jogo não fecha mais depois de alguns minutos por falta de memória na GPU (#520); um pipeline que falha por
  falta de memória é criado de novo em vez de ficar perdido.
- **0.4.12:** Configurações > Controles > **Eixos do giroscópio do controle**, para controles cujo giroscópio
  informa os eixos em outra ordem (#511, #521); **Esperar a tela (FIFO)** na tela inicial, ligado por padrão no
  Adreno 7xx, onde a imagem congelava enquanto o jogo seguia (#367); o grupo do minimapa em cima não sobe e desce
  mais nos santuários (#261); Mali: menos mapeamentos de memória criados pelo rastreio de escrita e alvos inteiros de
  16 / 8 bits desenhados certo; PRs #507, #537 e #480.
- **0.4.13:** uma correção para o travamento depois de alguns minutos de luta na Mali (#401): o que os shaders gravam
  volta para a memória do jogo palavra por palavra, sem desfazer o que o próprio jogo escreveu, agora também nas Malis
  sem a arena de memória global; Mali: leitura direta da imagem desenhada no Automático (#549), render passes
  clássicos nos drivers r49+ (PR #534) e texturas comprimidas decodificadas em 4 threads (PR #531).
- **0.5.0:** amiibo (#181): um leitor virtual - com a runa amiibo ativa, toque de novo no botão da runa (ou abra o
  menu) e escolha a figura em Configurações > Controles > amiibo; cada figura dá seus itens uma vez por dia, e os dados
  do Lobo Link ficam salvos. Menus: as listas rolam com o dedo, e as configurações do overlay ficam recolhidas.
- **0.5.1:** um crash com os alvos da Pedra Sheikah (Magnesis, câmera) num ator que já tinha sumido (#415, #596;
  correção do SavageWindRecomp); o movimento dos controles Nintendo no Android (eixos, relógio, viés do giroscópio;
  PR #545); o mapa centralizado em 16:9 em telas estreitas, opcional (PR #574); Mali: a thread de espera da GPU ligada
  por padrão (PR #466). O código do jogo precisa ser compilado de novo uma vez.
- **0.5.2:** mods de código (#390): mods com pasta `exefs` (patches IPS do código do jogo e módulos extras como o
  `subsdk6`) agora funcionam, nos modos Recompilado e Nativo - por exemplo, a tradução árabe que forma o próprio texto;
  mais um crash com os alvos da Pedra Sheikah coberto (#401). O código do jogo precisa ser compilado de novo uma vez.
- **0.5.3:** Compatibilidade do driver > **Profundidade de 16 bits (sombras)**: D16, D32 ou D24. O Automático dos
  Huawei Maleoon agora é D24 em vez de D32, que deixava cenas inteiras escuras (#516; o 920C da #240 recusa D16 e D32).
- **0.5.4:** o código próprio de um mod (módulos `exefs/subsdkN`) só carrega quando você liga a nova linha dele na
  página de Mods - módulos feitos só para o Switch, como o do BOTW Optimizer, paravam o jogo depois de Jogar (#602); o
  crash do ator que já sumiu coberto em nove pontos, também no modo Nativo (#611, #401); os Huawei Maleoon não seguem
  mais os caminhos da Mali (#240); correção do ADPF (#544). O código do jogo precisa ser compilado de novo uma vez.
- **0.6.0:** **co-op (experimental, só na versão 1.9.0 do jogo)**: até 4 celulares na mesma Hyrule, no mesmo Wi-Fi
  ou pela internet (códigos de convite e de resposta, IPv6, Tailscale); quem entra pode jogar no mundo do anfitrião e
  levar de volta o que o seu Link ganhou; inimigos, baús, hora e clima compartilhados, Feras Divinas, raios e mais (um
  port do SavageWind-Coop). Menus e tela inicial novos; câmera direta e botão do mapa nos controles touch (#623,
  #629); Mali: acertos do cache resolvidos na hora no r49+ (PR #529). O código do jogo precisa ser compilado de novo
  uma vez.
- **0.6.1:** co-op com PC: **Jogar com PC (Savage Wind Co-op 0.3.0)** entra ou cria uma sala para o Savage Wind
  Co-op 0.3.0 no mesmo Wi-Fi (dois jogadores, cada um no próprio mundo); o passo a passo do co-op está neste README.
- **0.6.2:** salas mistas de Android e PC para até quatro jogadores na versão 1.9.0 do jogo. Voz cifrada entre
  Androids, com microfone aberto ou segurar para falar, moderação do anfitrião e volumes separados de música e efeitos.
  Correção das listras ao abrir overlays no Turnip com Adreno 740 e One UI 9.
- **0.6.3:** um mod cujo código próprio trava o jogo ao iniciar tem esse código desligado na próxima abertura, e a
  tela inicial diz qual mod foi (#656). O jogo fica na memória enquanto o app está em segundo plano (um serviço em
  primeiro plano, do BananaNative). Texturas BC3 e BC5 como ASTC nas GPUs sem BC (PR #579), leitura de um alvo
  depois de um clear no mesmo passo pelo caminho de feedback (do PR #612) e duas opções da Mali, desligadas por
  padrão (PRs #652, #653).
- **0.6.4:** importar saves guarda as três últimas cópias dos saves de antes, e **Restaurar saves anteriores** os
  traz de volta (#600). **Buscar controle**, em Configurações > Controles, diz se o Android vê o controle e se o jogo
  o usa (#642). **Centralizar o mapa em 16:9** funciona também em telas mais largas que 16:9 (#620). As GPUs Huawei
  Maleoon usam render passes clássicos no Automático, para o fechamento ao entrar no mundo (#240, #301). Um convite
  do co-op colado pelo teclado do celular entra inteiro, e não 31 caracteres por vez (#666). Co-op: jogar com um PC
  agora usa o Savage Wind Co-op 0.3.5. Os outros jogadores aparecem como setas no minimapa e no mapa (Opções > Co-op >
  Jogadores no mapa). Um baú travado aberto para outro jogador é liberado depois de uns 20 s quando o item dele não
  chega, e o baú de ferro de santuário não flutua mais ao ser liberado.
- **0.6.5:** mods do BCML (.bnp, Switch) são importados pela página Mods e mesclados com os seus arquivos do jogo a
  cada início (#695, #708). Arquivos do Wii U (Cemu) num mod ficam de fora, com um aviso (#693). Cada mod mostra a
  sua posição na ordem e setas para subir e descer (#699, #709). Uma página de Cheats com 7 cheats prontos para a
  1.9.0 e arquivos de cheat do Atmosphere (#692). Vídeo > Cor (saturação, contraste, brilho) (#694). Saves resistem a
  uma queda no meio do salvamento (#697). Anti zona morta nos analógicos e controles que o SDL não reconhece (#698,
  #370). A 1.6.0 preenche telas largas com a proporção Livre (#702). O overlay mostra o driver que você escolheu
  (#710). Cada versão também traz um APK com o nome do AnTuTu (#696, #684).
- **0.7.0:** Vídeo > Taxa de quadros 120 em telas de 120 Hz (1.8.2 / 1.9.0); quente demais, desce primeiro para 60.
  O co-op com o PC usa o Savage Wind Co-op 0.6 (#726), e o co-op não fecha mais com um mod do BCML ligado. A pasta de
  dados do jogo aparece no app Arquivos do Android (#711, #600, #589). O cache de pipelines é um arquivo por driver, os
  shaders são compilados no modo de ponto flutuante do sistema, e os pacotes de driver Qualcomm 891.x carregam no
  Android 15. Mali: 32 janelas de memória aprendidas (#674, #607) e varyings lineares na tela na G1-Ultra (#706);
  Maleoon: vertex bindings sem buracos (#643, #636). Estilos do overlay (só a taxa, fundo, cores), teclas para
  controles em modo teclado (#675), o log gravado no HarmonyOS (#634). Cenas e conversas mantêm um só intervalo de
  quadros até o fim (#678).
- **0.7.1:** no co-op, os inimigos ganham mais vida quanto mais jogadores houver na sala (**Configurações >
  Multijogador > Vida dos inimigos**, +50% por jogador extra no padrão, escolha do anfitrião; a mesma regra do Savage
  Wind Co-op 0.6, então a escolha de um anfitrião no PC agora vale também no celular) (#733). Os celulares de uma sala
  precisam da 0.7.1: um celular com a 0.7.0 não entra numa sala da 0.7.1.
- **0.8.0:** Vídeo > Filtro de ampliação da imagem final (Vizinho mais próximo, Bilinear, Bicúbico, AMD FSR 1) e
  Vídeo > Efeitos (bloom, profundidade de campo, oclusão de ambiente, luz de lampiões e tochas, raios de luz, cada um
  ligado ou desligado); 1% Low no overlay de desempenho. As correções da lógica do jogo para taxas altas de quadros do
  SavageWind (1.8.2 / 1.9.0) e o decodificador Yaz0 dele, menos travadinhas de CPU (Domínio Zora). Mali: a geometria
  esticada do MaliSX2 e a cena preta depois de santuários (#607). Co-op: Savage Wind Co-op 0.6.3 / 0.6.4 com o PC
  (tipo de golpe, armas dos inimigos), as correções de Feras Divinas e do avatar da 0.6.4. **Importar arquivo de
  cheats** na aba Cheats (#735), mods de pasta com arquivos maiores (#725), pasta do jogo sem System/Version.txt
  (#712), um botão do Discord. O modo Recompilado compila o código do jogo de novo uma vez.
- **0.8.1:** correção do crash no Android 11 ao carregar driver customizado (#790, #786), do flicker do filtro bicúbico
  na Mali-G720 (#784) e dos mods Switch AAMP rejeitados como Wii U (#793). Otimizações portadas do TOTKDroid 0.5.6-beta:
  loader NSO via `mmap`, arena RomFS de 1 MB + busca binária de overlays e ícones, cache LRU de ícones touch, encoder
  BC1→ASTC 4×4 rápido, `stage_set_fast` padrão, pré-rotação de swapchain na Mali, switches MHGU (`IPA+VSTRIM`),
  workaround do erratum Arm r42–r47 3787671, fallback `VK_KHR_vertex_attribute_divisor`, saída 540p + escala do
  compositor Display, além do cache de shaders do Mesa na pasta de cache do app (#783) e correções #752/#789/#782.
  Atualizar da 0.8.0-beta não precisa recompilar o código do jogo.
- **0.8.2:** correção da água branca/leitosa em lagos e oceanos na Mali e outras GPUs sem *heap import* (PanVK, Arm
  Mali, Xclipse, Maleoon), mantendo o período de estabilização do Sync lag em 300 quadros após cada carregamento (e
  preservando 30 quadros no Turnip/Adreno). `cache/panvk_cs_hangs.txt` agora é versionado pela string do driver PanVK,
  limpando automaticamente bloqueios antigos ao atualizar para drivers mais novos (ex.: FristOneRR v4.0.1 / Mesa 27.0).
  Atualizar da 0.8.0-beta / 0.8.1-beta não precisa recompilar o código do jogo.
- **0.9.0:** S2NFG (Vídeo > Geração de quadros > Gerador) e S2NSR (Vídeo > Upscaler), novos e experimentais. A chuva e outras partículas voltam à velocidade normal no Turnip (#272, #740). Novas opções de toque, todas
  desligadas por padrão: tocar para manter o escudo ou a corrida, correr pelo analógico, direcional sempre visível,
  layout de montaria, controles escondidos nas cenas (#721). Vídeo: grama desligada, saída em 1440p / 810p / 630p,
  ampliação bicúbica, resolução dinâmica mínima, consumo em watts no overlay. As cópias extras de imagem da 0.8.1 no
  Turnip ficam desligadas por padrão, cerca de 1,5 ms de GPU a menos por quadro numa Adreno 830 (#805). Mali: gravação
  de memória mais segura (#731), menos janelas de iluminação de fora (#607), e uma compilação travada no driver não
  congela mais o jogo. Co-op com PC no Savage Wind Co-op 0.6.9.1, com rupees e chaves pequenas de baús compartilhadas.
  Nomes de cheats em chinês, japonês, coreano e russo (#791). Atualizar da 0.8.x não recompila o código do jogo.
- **0.9.1:** a chuva e o clarão da bomba remota também ficam na velocidade normal na Adreno 750 com Turnip (#824, #687).
  O clarão da abertura do mapa não volta mais em momentos aleatórios (#788). Toque: com o direcional sempre visível, um
  dedo na metade direita da tela gira a roda de runas. Atualizar da 0.8.x ou da 0.9.0-beta não precisa recompilar o
  código do jogo.
- **0.9.2:** corrige um fechamento que veio com a 0.9.0-beta em alguns celulares, principalmente ao abrir o inventário
  ou a troca de flechas (#831). Atualizar da 0.8.x ou da 0.9.x não precisa recompilar o código do jogo.
- **0.9.3:** a tela inicial prepara os shaders do jogo antes de você jogar, e eles ocupam menos espaço (#852, #861). O
  cache de shaders também é salvo depois dos 64 MB: antes, quem jogava por muito tempo compilava os mesmos shaders a
  cada abertura (#858). Cheats que mudam o código do jogo funcionam no modo Nativo (#846). Na 1.6.0, acabou a sombra
  em metade da tela ao olhar para baixo em 16:10 (#839). A 20 e 30 fps, o **Clock mínimo da GPU** não gasta mais
  energia à toa (#860). Menus em indonésio (#843). Nas Adreno, no PanVK e no driver da Arm para Mali até o r32, partes
  do Link não somem mais quando ele leva um golpe. **No modo Recompilado, o app pede para compilar o código do jogo de
  novo uma vez**; o modo Nativo não precisa.
- **0.9.4:** a tela inicial volta a aparecer inteira com **Ampliação para a tela** em **Tela**: os botões ficavam fora
  da tela (#873). Atualizar da 0.9.3 não compila o código do jogo nem prepara os shaders de novo.
- **0.9.5:** um **Benchmark** em Vídeo mede o seu celular com as suas configurações e mostra um relatório (#880). As
  Xclipse rodam mais rápido com o driver RADV e têm sombras do sol suaves (#751, #863, de @brLFC). O co-op funciona com
  o Savage Wind Co-op 0.6.0 a 0.7.9 no PC, ainda sem teste com um PC de verdade nas 0.7.x (#828, #883). Corrigidos: o
  giroscópio que parava ao mirar com o arco (#877), a imagem que congelava nas Adreno 8xx (#878) e o minimapa que se
  mexia ao escolher uma runa (#879). Os shaders são preparados de novo uma vez; o código do jogo não é compilado de novo
  para quem vem da 0.9.3 ou da 0.9.4.
- **0.9.6:** dá para exportar as configurações e o layout dos controles de toque para um arquivo e importar de novo, no
  mesmo celular ou em outro (#888). Os menus estão traduzidos por completo nos outros 12 idiomas, e as letras em russo,
  japonês, coreano e chinês não ficam mais pequenas demais (#892, italiano quase todo de @sempakf139-eng). A página de
  Cheats aparece em todas as versões do jogo, e um arquivo de cheats feito para outra versão é recusado (#887). Com as
  Sombras desligadas, não chove mais dentro dos estábulos e das casas (#893). Atualizar da 0.9.5 não compila o código do
  jogo nem prepara os shaders de novo.
- **Problemas conhecidos:** a grama baixa só aparece de perto; reflexos da água podem acompanhar a câmera; o fundo
  do menu de pausa pode ficar preto no driver padrão da Qualcomm; no driver da Arm para Mali mais novo que o r32 e nas
  Xclipse, partes do Link podem sumir por alguns segundos no primeiro golpe que ele leva.

> [!IMPORTANT]
> Como o LAS Recomp, este projeto é feito quase todo com IA (Claude, da Anthropic, pelo Claude Code), dirigido,
> testado e revisado por um humano.

> [!NOTE]
> **Nenhum arquivo do jogo ou DLC vem incluído.** Você precisa dos seus próprios arquivos do jogo, obtidos legalmente
> e extraídos (`exefs` e `romfs`). O app não abre NSP/XCI nem usa `prod.keys`. Não serão dadas instruções de como
> obter os arquivos.

## Touch Controls Overhaul

Desde a **0.2.12-beta**, enquanto você joga no mundo, os controles de toque mostram o que cada botão faz, com os
ícones do próprio jogo lidos dos seus arquivos. Os menus do jogo continuam com os botões clássicos.

![Controles de toque no mundo](docs/images/touch-controls-overhaul.jpg)

- **Seu equipamento nos botões:** o ataque, o arco e o escudo mostram o que está equipado, e o poder mostra a runa
  selecionada (1.6.0, 1.8.2 e 1.9.0).
- **Leque de runas:** toque no poder para usar a runa; segure para abrir um leque com as suas runas e solte sobre a que
  quiser.
- **Gestos:**
  - **Arco e arremessar:** segure e arraste o mesmo dedo para mirar (com o controle por movimento ligado, mova o celular; um deslize rápido do dedo também mira, até ele descansar); a sensibilidade fica em Controles.
    Enquanto segura, um ✕ cancela o tiro ou o arremesso; com o arco puxado, um botão de flechas troca as flechas.
  - **Parry:** deslize o dedo sobre o escudo erguido.
  - **Magnésis e câmera:** com a Magnésis selecionada, uma cruz direcional move o objeto; com a runa da câmera, um
    botão − abre o álbum.
  - **Câmera:** arraste em qualquer ponto da metade direita.
  - **Troca de arma e de escudo:** segure e escolha com um segundo dedo.
  - **Surf com escudo:** toque duas vezes no escudo e segure.
- **Minimapa no alto:** com os controles de toque na tela, o minimapa, a hora, a temperatura e o sensor vão para o
  canto superior direito. Com um controle, ficam no lugar de sempre. Toque duas vezes no minimapa para abrir o mapa; o botão da
  Sheikah Slate abre a luneta.
- **Seu próprio layout:** em **Controles**, edite o layout de ação ou o clássico. Arraste os botões, e selecione um
  para aumentá-lo ou diminuí-lo com **−** e **+**.
- **Guarde ou compartilhe:** **Arquivos > Configurações** exporta suas configurações, o mapeamento dos botões e o layout
  touch num arquivo, e importa um: tudo, ou só o layout touch. **Controles > Importar layout touch** também funciona
  durante o jogo.

![Leque de runas](docs/images/touch-controls-overhaul-runes.jpg)

## Instalando (beta)

1. Baixe o APK em [Releases](https://github.com/mamcjr/BOTWRecompAndroid/releases) e instale (Android 11+, ARM64 e
   Vulkan). Tenha a sua própria pasta extraída com `exefs` e `romfs`.
   Cada release também tem um APK `-antutu`: o mesmo app com o nome de pacote do AnTuTu (`com.antutu.ABenchMark`), já
   que alguns sistemas mantêm o clock da GPU mais alto para um benchmark (45 -> 60 fps num POCO X8 Pro com HyperOS,
   [#684](https://github.com/mamcjr/BOTWRecompAndroid/issues/684)). Ele é instalado como outro app, com arquivos do
   jogo, saves e configurações próprios, e não pode ser instalado enquanto o AnTuTu de verdade estiver.
2. Em **Arquivos do jogo**, escolha **Código do jogo**: **Nativo (experimental)** dispensa a compilação no celular;
   **Recompilado** compila uma vez. Em **Arquivos do jogo**, escolha **Copiar** ou **Usar no lugar** e selecione a pasta
   extraída. Usar no lugar pede acesso a todos os arquivos do Android; mantenha a pasta no mesmo local. Copiar exige
   cerca de 16 GB adicionais para os dados do jogo, e o modo Recompilado também precisa de espaço para o código gerado.
3. Se você possui o Passe de Expansão, instale o `romfs` extraído do DLC em **Configurações > DLC > Instalar DLC**.
   Para trazer saves, use **Configurações > Saves** para importar um ZIP ou uma pasta de saves de emulador.
4. Em celulares com Adreno, um driver Mesa Turnip pode ter desempenho melhor que o driver do sistema. Selecione-o em
   **Configurações > Arquivos > Driver Vulkan**. Se o app informar que o driver Vulkan é antigo ao abrir, toque e
   segure o ícone do app e escolha **Escolher driver** antes de iniciar o jogo.

Ao atualizar de uma versão anterior à 0.6.0-beta, a tela inicial pede para compilar o código do jogo de novo uma vez.
Ao atualizar para a 0.8.0-beta ou para a 0.9.3-beta no modo Recompilado, o app pede para compilar o código do jogo de novo
uma vez (novas correções da lógica do jogo). O modo Nativo não precisa. Vindo da 0.6.5-beta, os shaders são
compilados novamente uma vez (o cache agora é um por driver), então os primeiros minutos podem ter travadinhas. Para relatar um problema, abra uma
[issue](https://github.com/mamcjr/BOTWRecompAndroid/issues) com celular, GPU, driver, versão do jogo e um log de
**Configurações > Arquivos > Salvar um arquivo de log**.

## Co-op (experimental)

Até 4 celulares na mesma Hyrule, sem servidor nosso: os celulares conversam direto entre si. **Só na versão 1.9.0 do
jogo**, e todos os celulares de uma sala precisam da versão 0.7.1-beta ou mais recente. É um port do lado do jogo do
[SavageWind-Coop](https://github.com/Jaumjvrs/SavageWind-Coop). Pode haver dessincronias.

**Em cada celular, uma vez:**

1. Abra **Configurações > Multijogador**, ligue **Ativar co-op** e reinicie o jogo.
2. Na mesma página, escolha um **Apelido** e a **Cor do marcador**.

**Mesmo Wi-Fi:**

1. O anfitrião carrega o save, abre **Configurações > Multijogador** e, em **Criar uma sala**, toca em **Criar sala**
   (deixe o **Código da sala** vazio para gerar um código). O botão só fica ativo depois que um save é carregado.
2. Os outros também carregam um save, abrem a mesma página, acham a sala em **Salas nesta rede** e tocam em
   **Entrar**. Se a lista ficar vazia, digite o endereço do anfitrião em **Entrar em uma sala > Endereço ou link** e
   toque em **Entrar na sala**.

**Pela internet:**

1. O anfitrião cria a sala **com um Código da sala**.
2. Na sala, em **Jogar pela internet**, o anfitrião toca em **Gerar código de convite**, depois em **Copiar código de
   convite**, e manda o código para os amigos. O código contém o IP do anfitrião: mande só para quem você conhece.
3. Cada amigo copia o código, toca em **Colar convite** em **Entrar em uma sala** e depois em **Entrar na sala**.
4. Se não conectar, o amigo toca em **Copiar código de resposta** e manda esse código de volta; o anfitrião toca em
   **Colar código de resposta**. Se o app avisar que uma conexão direta provavelmente não funciona nessa rede, use o
   [Tailscale](https://tailscale.com/) em todos os celulares (a sala mostra o **Endereço da VPN (Tailscale)** para
   entrar) ou o mesmo Wi-Fi. Endereços IPv6 também funcionam.
5. O uso de dados móveis é de cerca de 0,3 a 1 GB por hora em cada celular.

**Mundo de quem:** depois de conectar, o convidado escolhe **Entrar no mundo do anfitrião** (jogar no mundo do
anfitrião com o próprio Link: corações, vigor, itens e armaduras; o que o Link dele ganhar volta para o save dele ao
sair, e o progresso do mundo fica com o anfitrião) ou **Só conectar** (cada um no próprio mundo, vendo os outros). O
save do convidado nunca é alterado enquanto ele está no mundo do anfitrião.

**Compartilhado:** os outros Links com equipamento e animações, inimigos (dano exato), baús, itens e progresso, hora e
clima, lua de sangue, cavalos, runas, flechas, fogo e grama, NPCs, as Feras Divinas e o castelo, labirintos de
giroscópio e raios.

**Vida dos inimigos:** os inimigos compartilhados ganham mais vida para cada jogador além do primeiro. O anfitrião
escolhe quanto em **Configurações > Multijogador > Vida dos inimigos** (Desligado, de +25% a +200%; +50% no padrão:
2 jogadores 1,5x, 4 jogadores 2,5x), e vale para todos na sala, PCs incluídos. A vida sobe quando alguém entra,
mantendo o dano já feito, e só volta a descer quando a sala acaba.

**Com um PC:** até quatro jogadores no mesmo Wi-Fi com a versão 1.9.0 do jogo em todos os aparelhos.
No PC, use [Savage Wind](https://github.com/Revivedx/SavageWindRecomp) 0.7.3-beta.1 com
[SavageWind-Coop](https://github.com/Jaumjvrs/SavageWind-Coop) 0.7.9 (da 0.6.0 à 0.7.8 também conectam, cada uma com a versão do Savage Wind que ela pede; a 0.5.8.2 e as anteriores não conectam mais).

1. **Celular hospeda:** carregue um save, abra **Configurações > Multijogador > Criar sala** e use o endereço e o código
   exibidos para entrar pelo menu Co-op do PC. Se deixar o campo vazio, o app gera um código. Celulares entram pela
   lista de salas ou pelo endereço. Só um anfitrião Android com esta atualização aceita PCs na mesma sala que celulares.
2. **PC hospeda:** no celular, abra **Jogar com um PC**, preencha o endereço IPv4 e o código exibidos no PC e use
   **Entrar na sala do PC**. Repita em cada celular que quiser entrar.

Enquanto houver PC na sala, cada jogador permanece no próprio mundo. O co-op sincroniza jogadores e eventos
compatíveis, como dano e inimigos. Para PCs, use endereço IPv4 e código manualmente.

Se algo der errado, abra uma [issue](https://github.com/mamcjr/BOTWRecompAndroid/issues) com o log de **cada** celular
(**Configurações > Arquivos > Salvar um arquivo de log**).

### Voz da sala no Android (experimental)

Em **Áudio → Chat por voz**, escolha se você quer ouvir automaticamente ao entrar e ajuste o volume dos outros jogadores. O microfone começa desligado. Na lista de **Jogadores**, ao lado do ping, toque no microfone da sua linha para ativá-lo. Em **Áudio → Modo do microfone**, escolha **Segurar para falar** ou **Microfone aberto**. O botão touch fica ao lado do analógico de movimento. Segure-o no primeiro modo ou toque para silenciar e reativar no modo aberto. O alto-falante controla a voz só para você. O anfitrião pode silenciar o microfone de um convidado para a sala e usar o **X** para removê-lo.

Em salas Android com código, o canal cifrado é negociado automaticamente usando o código que o jogo já usa para entrar. O anfitrião pode desligar a voz sem encerrar a partida. O PC pode continuar na partida mista, com voz entre os Androids. A compilação usa o Opus instalado por `android/deps/build_deps.sh`.

O app ativa a supressão de ruído do Android quando o aparelho oferece esse efeito. Em **Áudio**, os controles
**Música** e **Efeitos sonoros** entram em vigor ao reiniciar o jogo.

## Testando no Android (desenvolvedores)

Com o Android SDK / NDK, um celular no adb e o seu dump em `Dump/`:

```bash
cd android/botwrecompandroid && ./gradlew assembleStandardDebug    # o app
android/build_gamelib.sh Dump/01007EF00011E000/exefs  # o código do jogo (cerca de uma hora)
android/push_game.sh Dump/01007EF00011E000           # arquivos e código do jogo para o celular
android/run_boot.sh 120                               # abre o jogo, log em android/out/boot.log
```

O app tem dois flavors: `standard` (`com.botwrecomp.android`) e `antutu` (`com.antutu.ABenchMark`, versão com
`-antutu`, #684). Os scripts `android/*.sh` aceitam `BOTW_PKG=com.antutu.ABenchMark` para o segundo.

**Releases** levam os dois APKs. `./gradlew assembleRelease` gera os dois, assinados com a chave de
`~/.botwrecompandroid/keystore.properties`: `app/build/outputs/apk/standard/release/app-standard-release.apk` como
`BOTWRecompAndroid-<versão>.apk` e `app/build/outputs/apk/antutu/release/app-antutu-release.apk` como
`BOTWRecompAndroid-<versão>-antutu.apk`. As notas dizem que o `-antutu` não pode ser instalado junto com o AnTuTu de
verdade. O S2NSR precisa de duas coisas que nunca ficam neste repositório: `-PbotwQnn=<pasta do SDK Qualcomm AI Engine
Direct>` põe no APK o runtime da Qualcomm e o helper da NPU, e `-PbotwS2nsr=<s2nsr.ndsw>`, a rede treinada com o jogo. Sem
eles o app compila e roda igual, sem o S2NSR.

## Apoie o projeto

O BOTWRecompAndroid é um projeto gratuito e independente. Se você gosta dele e quer apoiar seu desenvolvimento, pode
me apoiar pelo GitHub, pelo Ko-fi, pelo Buy Me a Coffee ou via **Pix**. Esse apoio me ajuda a dedicar tempo à correção de bugs, à melhoria do desempenho e da
compatibilidade e às próximas versões. O patrocínio é totalmente opcional: não libera recursos exclusivos nem garante
correções específicas. Relatos de bugs, testes em outros aparelhos e contribuições também ajudam muito.

A meta atual do projeto é adquirir um **POCO X7 Pro (US$ 455)**, um celular de teste equipado com processador MediaTek Dimensity e GPU Mali para facilitar testes locais e otimizar o desempenho dos ports (BOTWRecompAndroid, TOTKDroid, LASRecompAndroid e Swap2-Native). O selo abaixo mostra o total arrecadado somando todas as plataformas; eu atualizo à mão.

[![Meta POCO X7 Pro](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2Fmamcjr%2FBOTWRecompAndroid%2Fmain%2F.github%2Fdonation-goal.json&query=%24.raised&prefix=%24&color=2EA043&logo=xiaomi&logoColor=white&label=Meta%20POCO%20X7%20Pro&suffix=%20%2F%20%24455)](https://github.com/mamcjr/BOTWRecompAndroid/blob/main/.github/donation-goal.json)

[![Patrocine no GitHub](https://img.shields.io/badge/Patrocine-no%20GitHub-EA4AAA?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/mamcjr)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-mamcjr-FF5E5B?logo=kofi&logoColor=white)](https://ko-fi.com/mamcjr)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-mamcjr-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/mamcjr)
[![Pix](https://img.shields.io/badge/Pix-Chave%20Aleat%C3%B3ria-32BCAD?logo=pix&logoColor=white)](#apoie-o-projeto)

> **Chave Pix (chave aleatória):** `6c326b56-6caf-4c3a-bcf7-1fa8ad2abd16`

## Créditos

- [peiikai](https://github.com/peiikai), pelo [LAS Recomp](https://github.com/peiikai/LASRecomp), o recompilador e o
  runtime de onde este projeto parte (MIT, ver [LICENSE](LICENSE)). O README original fica em [docs/las/](docs/las/).
- [LASRecompAndroid](https://github.com/mamcjr/LASRecompAndroid), o porte dele para Android: o app, a compilação do
  código do jogo no celular, os controles de toque, os mods, a compatibilidade do driver e os menus em português.
- [Jaumjvrs](https://github.com/Jaumjvrs), pelo [SavageWind-Coop](https://github.com/Jaumjvrs/SavageWind-Coop) (MIT),
  o mod de co-op do PC do qual o co-op daqui é um port.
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
