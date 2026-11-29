# Rodada 1 · Motorola Edge 60

Base do fork: `ce6d2fabd6877eec22fa38b35a48095568e1fa3d` (`0.5.3-beta`). Alvo de validação: Dimensity 7300, Mali-G615 MC2 e driver de sistema. O diagnóstico de outro projeto no mesmo aparelho sugere r44p1. Confirme a revisão, a API Vulkan e os recursos efetivos no log deste APK.

## Auditoria e hipóteses

| Caminho | O que o upstream já faz | O que medir |
| --- | --- | --- |
| NVN → passes em `exec.c` | Preserva o pass quando os alvos são idênticos, promove clears integrais iniciais para o load op e trata alvos duplicados no G-buffer. Também pode enviar o trabalho no meio de um pass por tempo de CPU. | Separar fim natural, corte por tempo, cópias e reinícios por feedback. Um corte pode exigir STORE e nova LOAD em uma GPU em tiles. |
| Sincronização e memória convidada | O waiter por fences evita consultar repetidamente o driver Mali no render thread. O modo de cópia já usa snapshots de constant buffers e regras de coerência e write-back. | Espera de CPU/GPU, tempo de submissão, memória e stutter. As barreiras amplas em `begin_pass` cobrem transições entre draw, cópias e compute. Uma redução exigiria rastrear dependências e aliases. |
| Renderização Vulkan | `device_compat.h` já escolhe passes clássicos no driver ARM r49+ e oferece override. `rpcompat.c` mantém caches de render passes e framebuffers. | Comparar clássico e dinâmico em uma rodada própria. O r44 permanece com a escolha upstream nesta rodada. |
| Texturas e feedback | `textures.c` já tem BC1 → ASTC quando suportado, fallback para BC e restrições a views que podem preservar AFBC. `resolve_feedback` reutiliza cópias e já oferece leitura no próprio alvo em drivers selecionados. | Frequência de cópias e defeitos visuais, especialmente terreno, sombras e efeitos. O upstream descreve casos de feedback sem garantia da especificação, então mantenha a configuração igual em A e B. |
| Shaders e pipelines | Há cache de metadados, cache do driver delimitado, prewarm, construção assíncrona, deduplicação de estado e descarte de pipelines e programas ociosos em Mali. | Correlacionar compilações, espera, memória e mapas do processo com picos de frame time antes de mudar os limites. |

Pontos de partida no histórico: `6681b37` (load op), `596615e` (BC1/ASTC), `7fd2b91` (waiter), `adbafd6` (snapshots), `9f46f29` (feedback Mali), `c1a29d9` (passes clássicos) e `f64a736` (limite de pipelines).

## Experimento

O APK da branch ativa a política experimental apenas quando o backend identifica o driver ARM Mali e usa a tradução assíncrona. A identificação reutiliza o driver ID Vulkan, com o fallback de vendor do upstream quando o ID é indisponível. A política funciona com passes clássicos e dinâmicos e independe de extensões opcionais.

O backend mantém o corte automático em 3 ms de CPU para os demais passes. Em um pass aberto com pelo menos três alvos de cor realmente vinculados e profundidade, o corte por tempo pode aguardar até o primeiro checkpoint a partir de 6 ms desde a última submissão. A checagem continua a cada 32 chamadas de draw do NVN. Se o pass já usou feedback no próprio alvo, aplica-se o corte normal. Os limites medem tempo no host, fora da GPU. Submissões em limites naturais de pass, fences do jogo, operações de cópia, flushes, regras de menus e barreiras Vulkan continuam seguindo o upstream. `LARECOMP_VK_SPLIT_US` explícito tem precedência.

A hipótese é reduzir STORE/LOAD e alguns submits nos passes com vários alvos. O atraso também pode deixar a GPU ociosa, piorar picos ou aumentar o volume de geometria intermediária de um pass. Confira essas métricas junto da imagem e da estabilidade. A leitura de feedback merece atenção mesmo com o guard, pois alterar um corte por tempo pode mudar quando os cálculos do driver acontecem.

## Teste no aparelho

O APK é assinado com a chave de debug do runner e usa `com.botwrecomp.android.mali`. Ele instala lado a lado com `com.botwrecomp.android` e tem dados, configurações e caches próprios. Importe o mesmo save e aponte para os arquivos locais do jogo dentro da edição experimental. Para A/B, use o **mesmo APK** nos dois modos. O ícone inicia com a política experimental em uma Mali elegível.

Com ADB, selecione o modo com uma inicialização a frio:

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

O resultado no Edge 60 está pendente. Esta rodada não atribui ganhos de FPS, consumo ou memória às mudanças.
