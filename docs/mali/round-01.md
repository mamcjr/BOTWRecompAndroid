# Rodada 1 · Motorola Edge 60

A rodada parte de `ce6d2fabd6877eec22fa38b35a48095568e1fa3d` (`0.5.3-beta`). O teste usa o Dimensity 7300, a Mali-G615 MC2 e o driver de sistema. O diagnóstico de outro projeto no mesmo aparelho sugere r44p1. Confirme a revisão, a API Vulkan e os recursos efetivos no log deste APK.

## Auditoria e hipóteses

| Caminho | O que o upstream já faz | O que medir |
| --- | --- | --- |
| NVN → passes em `exec.c` | Preserva o pass quando os alvos são idênticos, promove clears integrais iniciais para o load op e trata alvos duplicados no G-buffer. Também pode enviar o trabalho no meio de um pass pelo tempo decorrido no host. | Separar fim natural, corte por tempo, cópias e reinícios por feedback. Um corte pode exigir STORE e nova LOAD em uma GPU em tiles. |
| Sincronização e memória convidada | O waiter por fences evita consultar repetidamente o driver Mali no render thread. O modo de cópia já usa snapshots de constant buffers e regras de coerência e write-back. | Espera de CPU/GPU, tempo de submissão, memória e stutter. As barreiras amplas em `begin_pass` cobrem transições entre draw, cópias e compute. Uma redução exigiria rastrear dependências e aliases. |
| Renderização Vulkan | `device_compat.h` já escolhe passes clássicos no driver ARM r49+ e oferece override. `rpcompat.c` mantém caches de render passes e framebuffers. | Comparar clássico e dinâmico em uma rodada própria. O r44 permanece com a escolha upstream nesta rodada. |
| Texturas e feedback | `textures.c` já tem BC1 → ASTC quando suportado, fallback para BC e restrições a views que podem preservar AFBC. `resolve_feedback` reutiliza cópias e já oferece leitura no próprio alvo em drivers selecionados. | Frequência de cópias e defeitos visuais, especialmente terreno, sombras e efeitos. O upstream descreve casos de feedback sem garantia da especificação, então mantenha a configuração igual em A e B. |
| Shaders e pipelines | Há cache de metadados, cache do driver delimitado, prewarm, construção assíncrona, deduplicação de estado e descarte de pipelines e programas ociosos em Mali. | Correlacionar compilações, espera, memória e mapas do processo com picos de frame time antes de mudar os limites. |

A auditoria partiu dos commits `6681b37` (load op), `596615e` (BC1/ASTC), `7fd2b91` (waiter), `adbafd6` (snapshots), `9f46f29` (feedback Mali), `c1a29d9` (passes clássicos) e `f64a736` (limite de pipelines).

No caminho de execução, `cmdbuf.c` grava as operações NVN e `exec_list` as interpreta. `CMD_SET_RENDER_TARGETS` altera o estado e sinaliza troca de alvos. `begin_pass` concretiza a troca no próximo draw ou clear. Cópia, compute e readback também podem encerrar o pass para acessar as imagens com dependências próprias. O corte de `split_long_pass` se distingue desses casos porque a decisão vem do relógio do host. Ele chama `renderer_submit`, que fecha o pass, submete uploads e comandos, sinaliza o progresso e faz o pass ser reaberto no draw seguinte. A mudança atua nessa decisão de tempo.

Antes de combinar passes ou restringir `vk_full_barrier`, seria necessário identificar cada subrecurso lido ou escrito, inclusive views alias, a arena da memória convidada, uploads e cópias de feedback. Os contadores desta rodada ajudam a decidir se o próximo alvo deve ser esse rastreamento, o envio em partes ou a pressão de pipelines e texturas.

## Experimento

O APK da branch ativa a política experimental apenas quando o backend identifica o driver ARM Mali e usa a tradução assíncrona. A identificação reutiliza o driver ID Vulkan, com o fallback de vendor do upstream quando o ID é indisponível. A política funciona com passes clássicos e dinâmicos e independe de extensões opcionais.

O backend mantém o corte automático em 3 ms desde a última submissão para os demais passes. Em um pass aberto com pelo menos três alvos de cor realmente vinculados e profundidade, o corte por tempo pode aguardar até o primeiro checkpoint a partir de 6 ms desde a última submissão. A checagem continua a cada 32 chamadas de draw do NVN. Se o pass já usou feedback no próprio alvo, aplica-se o corte normal. Os limites medem tempo no host, fora da GPU. Submissões em limites naturais de pass, fences do jogo, operações de cópia, flushes, regras de menus e barreiras Vulkan continuam seguindo o upstream. `LARECOMP_VK_SPLIT_US` explícito tem precedência.

A hipótese é reduzir STORE/LOAD e alguns submits nos passes com vários alvos. O atraso também pode deixar a GPU ociosa, piorar picos ou aumentar o volume de geometria intermediária de um pass. Confira essas métricas junto da imagem e da estabilidade. A leitura de feedback merece atenção mesmo com o guard, pois alterar um corte por tempo pode mudar quando os cálculos do driver acontecem.

## Teste no aparelho

O GitHub Actions concluiu a compilação de `18c20b610d860ea2aedcb28f19b64b89530f2ab4`, verificou a assinatura, confirmou o pacote experimental e conferiu os componentes do gerador de código. O ZIP contém o APK ARM64, `SHA256SUMS` e `COMMIT`. [Artefato do Actions](https://github.com/VictorGNW/BOTWRecompAndroid/actions/runs/46214868438/artifacts/15290669176).

O APK é assinado com a chave de debug do runner e usa `com.botwrecomp.android.mali`. Ele instala lado a lado com `com.botwrecomp.android` e tem dados, configurações e caches próprios. Importe o mesmo save e aponte para os arquivos locais do jogo dentro da edição experimental. Para A/B, use o **mesmo APK** nos dois modos. O ícone inicia com a política experimental em uma Mali elegível.

Com ADB, selecione o modo com uma inicialização a frio.

```sh
pkg=com.botwrecomp.android.mali
activity="$pkg/com.botwrecompandroid.BOTWRecompAndroidActivity"
adb shell am force-stop "$pkg"
adb shell am start -n "$activity" --es env LARECOMP_MALI_TILE_SPLIT=0
# Na repetição B, troque 0 por 1 e execute force-stop antes de iniciar.
adb logcat -v threadtime -s BOTWRecompAndroid
```

- A = `0` (corte do upstream), B = `1` (política experimental). O log inicial `[mali-tiles]` mostra a política efetiva e o modo de renderização. `[vk-cap]` registra GPU, driver, versão e capacidades.
- Mantenha escala interna, limite de FPS, refresh, driver e feedback iguais. Faça uma primeira passagem com cache frio separada e depois três pares com cache quente, alternando A/B. Use o mesmo save, câmera e trajeto. Inclua mundo aberto com vegetação, santuário, mapa/inventário e 15 minutos de jogo para detectar regressão térmica. Desative geração de quadros para medir o jogo base.
- Registre frame time p50/p95/p99, FPS do jogo, hitches, memória, temperaturas e variações visuais. Use a exportação de logs ou o [benchmark upstream](../BENCHMARK.md). Para confirmação de largura de banda, use contadores de leitura/escrita externa da GPU quando disponíveis.
- Nas linhas periódicas `[mali-tiles]`, compare `timed_split`, `mrt_split`, `boundary_submit`, `color_load`, `ds_load`, `feedback_copy` e `inplace_break` por quadro da janela. `deferred_check` conta checkpoints adiados. Um mesmo pass pode aparecer em mais de um checkpoint. `ds_load` e `ds_clear` contam profundidade e stencil como aspectos separados. Esses contadores registram operações solicitadas ao Vulkan, sem estimar bytes físicos, energia ou taxa de acerto da compressão.
- Se houver artefatos, travamento ou `VK_ERROR_DEVICE_LOST`, registre a cena e repita com A. Depois avalie a execução com validation layers separadamente das medições. Deixe o A/B de passes clássicos vs. dinâmicos e o de feedback para comparações independentes.

## Verificação

O teste `tools/test_mali_tile_split.py` executa a política de produção com relógio e submits simulados, nas duas configurações de build. Cobre a janela de 3–6 ms, feedback, menus, async, ausência de pass, cenário sem MRT, precedência de ajuste explícito, modo baseline e driver fora da família. O Actions verifica a assinatura, o pacote Android e os componentes necessários para gerar o código do jogo no telefone. O artefato leva o SHA-256 e o commit da compilação.

### Resultados automatizados

| Verificação | Resultado |
| --- | --- |
| Política de submissão, modos experimental e normal | Passou localmente e no Actions. |
| Sintaxe dos dois arquivos Vulkan alterados | Clang do NDK r30, Android ARM64, nos dois modos. O aviso de qualificador em `g_dump_sampled` também ocorre no commit-base. |
| Load/upload de render targets | Passou com Vulkan simulado, zero hazards detectados. |
| Regressões de Vulkan e memória | Passaram cache de render passes clássicos, vertex input dinâmico, buffer copy, snapshots de constant buffers, cache de objetos, fila de compilações, cache de metadados, prewarm, BC paralelo, BC1 → ASTC e sombras BC. |
| Diagnósticos e tradução | Passaram trace do benchmark, 8 casos de timing de GPU, 16 de compatibilidade Vulkan, 33 de inicialização, 31.040 de descriptors, 17 de cache de shaders, 12 de tabelas de constantes, filtros sem linear nativo e aspecto de tela estreita. |
| ASTC | 336 imagens e 1.678.320 texels sem diferenças contra astcenc `20004bb` com C++20. O teste aleatório parou quando o executável de referência retornou erro ao decodificar os blocos inválidos. |
| Shader int32 | 253.952 vetores aritméticos e 186 shaders passaram. Para o `glslc` do NDK foi usado o modo legado do teste, que omite uma extensão de shadow LOD fora dos casos cobertos. |
| Importação de ROMFS e companion | Testes sintéticos de ROMFS e 24 testes JS passaram. |
| Binários de teste Android | Snapshot de comandos, persistência de cache Vulkan, proteção do workspace, afinidade, ciclo de vida NVN, movimento e trace compilaram para ARM64. Execução por ADB depende de aparelho. |
| Testes com falhas já presentes na base | Os testes de upload cache, scroll touch, compilação quente/fria e SIMD falharam por divergências nas funções e stubs dos harnesses. As mesmas falhas foram reproduzidas em `ce6d2fa`. |
| Fuzz diferencial do tradutor Maxwell | O commit de referência `652e234` exigido pelo script está ausente do histórico do fork. Os shaders sintéticos foram verificados pelo teste int32 acima. |

Os testes host que normalmente usam caminhos do Android rodaram em diretórios temporários. As verificações com chamadas específicas do Bionic ou Vulkan simulado usaram stubs no host.

O resultado no Edge 60 está pendente. Os efeitos em FPS, consumo e memória só podem ser atribuídos à mudança após o A/B no aparelho.
