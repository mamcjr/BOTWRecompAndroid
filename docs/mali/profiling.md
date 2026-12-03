# Profiling e protocolo de validação

Fontes:
- [Arm Performance Studio](https://developer.arm.com/tools-and-software/arm-performance-studio)
- [Arm Performance Advisor](https://developer.arm.com/tools-and-software/performance-advisor)
- [Android Vulkan profiling e captura](https://developer.android.com/games/develop/vulkan/tools-and-advanced-features)
- [Android Performance Analyzer](https://developer.android.com/blog/posts/introducing-android-performance-analyzer-the-next-evolution-in-profiling-for-android)

Ferramentas: Streamline para contadores e timeline, Mali Offline Compiler para análise estática, AGI/RenderDoc para captura quando suportados, Vulkan validation com best practices para revisão. Disponibilidade de contadores e permissões depende do aparelho e driver.

Protocolo proposto: fixar commit, versão do jogo, save/cena, resolução e refresh; comparar baseline e alteração em pelo menos três repetições. Separar cache frio/quente; medir santuário, mundo aberto, menus e sessão sustentada. Registrar FPS real, tempos p50/p95/p99, GPU/CPU time, RSS/PSS, memória gráfica quando disponível, temperatura e clocks. 30 FPS = orçamento de 33,33 ms; 60 FPS = 16,67 ms. Não misturar FPS gerado e real.

Antes de merge: comparar imagens, logs, estabilidade, memória e comportamento térmico. Não declarar ganho sem resultados reproduzíveis. Registrar limitações e regressões. O dispositivo de referência não representa todas as Mali.

## Encerramento de passes e feedback

Com `LARECOMP_VK_PROF=1`, `pass ends total` e os campos por causa contam somente encerramentos efetivos de passes NVN gerenciados pelo executor no intervalo. `timed-split` identifica uma submissão que interrompeu um passe pelo limite de tempo. `reconfigure` identifica um passe encerrado ao iniciar outro. `pass invalidations` registra pedidos de reconfiguração e pode divergir do número de encerramentos.

`fbcopy` conta snapshots criados ou atualizados. Um snapshot que encerra um passe incrementa `pass ends … feedback`. Se o passe já estiver fechado na hora da cópia, inclusive após um upload, o snapshot incrementa `feedback closed`. A soma desses dois contadores deve bater com `fbcopy`. `copy-commands` conta chamadas de `vkCmdCopyImage` para snapshots, uma por mip copiado. Reutilizar um snapshot não incrementa esses contadores. Os campos medem eventos e comandos. Medir custo e tráfego requer timestamps ou contadores de GPU.

## Amostragem após limpeza de um alvo

O executor registra uma limpeza como escrita no alvo atingido. Assim, o primeiro draw que amostra essa textura no mesmo passe considera a dependência, mesmo com os canais de escrita do draw desativados. Isso abrange clears incorporados às operações de carga, clears explícitos e clears por draw com máscara. Uma área de limpeza vazia deixa a máscara de escritas como estava.

No teste de regressão com Vulkan simulado, tanto o clear completo na abertura quanto o clear parcial por scissor falhavam antes da correção. Com a política de cópia, ambos passaram a tirar um snapshot antes da leitura. O controle com área vazia continuou sem cópia. O impacto no tempo de GPU e a saída visual no Mali dependem de medição em hardware.
