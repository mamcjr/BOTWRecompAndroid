# RAM temporária e sombras distantes no Edge 60

Esta rodada usa duas mudanças independentes no APK experimental para o driver ARM Mali.

| Caminho | Mudança | Limite |
| --- | --- | --- |
| RAM transitória | Reutiliza o menor buffer livre que cabe no pedido. Nas submissões, confere até uma vez por segundo se há buffers extras ociosos há pelo menos 10 s. Preserva até dois buffers do tamanho regular. Buffers grandes de um pico podem ser retirados mesmo quando o conjunto restante é pequeno. | Usa a sequência de conclusão da fila e finaliza as cópias de volta para a CPU antes de liberar um buffer. A quantidade devolvida é a das alocações do app. O RSS pode variar conforme o alocador e o driver. |
| GPU | No jogo 1.8.2, pula os draws da terceira cascata do sol somente quando o pass usa a última camada de um alvo de profundidade D16 de 896×896 e três camadas. Os clears e as duas cascatas próximas seguem o fluxo normal. | Objetos distantes podem perder parte da sombra. A medida cobre esse pass, e o shader de iluminação continua amostrando a camada. O ganho total depende da cena e do driver. |

O limite anterior de 300 quadros só conferia a ociosidade quando a alocação entrava no caminho lento. A 10 FPS, 300 quadros levam 30 s. O caminho novo usa o relógio do host e faz a conferência durante submissões regulares.

A otimização da terceira cascata parte de uma [identificação já documentada no projeto](../OTIMIZACOES-ADRENO750-2026-11.md). Ela preserva as dimensões físicas e a quantidade de camadas do alvo, de modo que as coordenadas e os descritores usados pelo shader continuam válidos. As outras versões do jogo mantêm as três cascatas.

## Comparação no aparelho

Mantenha o mesmo save, câmera e configurações com **Sombras ligadas**. Use o mesmo APK em todos os testes. Altere um controle por rodada, iniciando o processo novamente para aplicar:

| Controle | Ligado | Desligado | Procure no log |
| --- | --- | --- | --- |
| `LARECOMP_MALI_TRANSIENT_TRIM` | `1`, padrão no experimental para Mali | `0`, política anterior | `[mali-ring] retired … MiB` e tamanho do `ring` |
| `LARECOMP_MALI_SKIP_FAR_SHADOW` | `1`, padrão no experimental para Mali com jogo 1.8.2 | `0`, cascata distante ativa | `[mali-shadow] far_cascade_draws_skipped` |

O APK usa o pacote `com.botwrecomp.android.mali`. Uma captura útil é medir PSS e GPU antes de teleportar e novamente após 30–60 s no mesmo ponto. Para o A/B de GPU, compare um trecho quente com visibilidade de objetos distantes. A redução de memória depende de quanto fica ocioso depois do carregamento. Um caminho que utiliza seus buffers continuamente pode não apresentar redução relevante.

Os testes automatizados verificaram a reutilização por tamanho, a preservação de buffers em voo, a ordem da cópia de volta para CPU, o envelhecimento dos buffers e os critérios de identificação da cascata. Também passaram as regressões de timing dos passes, conversão BCn, escala e upload de render targets com Vulkan simulado. O tempo de GPU, o RSS e a qualidade no Edge 60 ficam para a medição em hardware.
