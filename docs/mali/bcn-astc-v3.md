# BCn → ASTC 4×4 no APK experimental

O APK anterior, commit `18c20b6`, já convertia BC1 para ASTC 4×4 na CPU. O novo caminho reutiliza os shaders de decodificação e o encoder ASTC de [leegao/bcn_layer shader-v3](https://github.com/leegao/bcn_layer/tree/88b682777d6a9cae1f8787edd3cc1a1ebd98527b) no upload do próprio backend NVN → Vulkan. O código do layer muda formatos e operações globalmente. Aqui o backend conhece os usos das texturas e escolhe quais imagens amostradas recebem a conversão.

| Formato sem suporte nativo | Caminho |
| --- | --- |
| BC1 | ASTC 4×4 na CPU, com o fallback anterior para RGBA8. |
| BC2, BC3 e BC7 | ASTC 4×4 na GPU para texturas 2D elegíveis, incluindo arrays e cubos. O mesmo espaço de cor UNORM ou sRGB fica no formato de destino. |
| BC4 e BC5 | R8 ou RG8 na CPU, preservando UNORM e SNORM. BC4 em R8 já ocupa 16 bytes por grupo de 4×4. Em BC5, o ganho de espaço frente a RG8 viria com perda de precisão nas normais. SNORM também exigiria adaptar o shader consumidor. |
| BC6H | RGBA16F na CPU, preservando a faixa HDR. |

O caminho exige Vulkan 1.2 ou superior, ASTC LDR, `shaderFloat16`, `shaderInt8` e suporte à combinação de formato, dimensões e usos da imagem. As três pipelines e os buffers são preparados antes de criar imagens ASTC. Falha de preparação ou de alocação da imagem mantém a decodificação na CPU. O formato nativo tem precedência quando há suporte.

O upload mantém os bytes BC originais restauráveis. Operações de render, cópia e readback solicitam o caminho regular e, se necessário, recriam a imagem a partir dos BC originais. Texturas lineares, volumétricas, esparsas ou marcadas para render/display seguem a decodificação anterior. As barreiras ordenam upload do lote, decode, encode e cópia para imagem. O buffer temporário é reutilizado e limitado a 384 KiB mais alinhamento. Uma imagem ASTC 4×4 usa 16 bytes por bloco, contra 64 em RGBA8 para o mesmo grupo de texels.

## Teste no Edge 60

O GitHub Actions publicou o APK `0.5.3-beta-mali-astcv3` do commit `243a091`, com assinatura verificada. [Baixar artefato do Actions](https://github.com/VictorGNW/BOTWRecompAndroid/actions/runs/46234800371/artifacts/15299019791).

O modo ASTC v3 vem ativo no APK experimental quando a GPU é elegível. Para comparar com o caminho anterior, inicie duas sessões com o mesmo APK, mude apenas `LARECOMP_BCN_ASTC_V3=0` ou `=1` e mantenha as outras opções iguais.

```sh
pkg=com.botwrecomp.android.mali
adb shell am force-stop "$pkg"
adb shell am start -n "$pkg/com.botwrecompandroid.BOTWRecompAndroidActivity" --es env LARECOMP_BCN_ASTC_V3=0
adb logcat -v threadtime -s BOTWRecompAndroid
```

Procure `[bcn-astc-v3]` nos logs. As primeiras conversões registram formato BC, extensão, mip, camada e quantidade de lotes. Compare tempo de carregamento, hitches ao percorrer o mundo, memória e a aparência de folhagem, transparências e texturas detalhadas. A recompressão é com perdas e o trabalho compute pode aumentar o custo do primeiro upload. Os resultados de desempenho e compatibilidade dependem do teste no aparelho.

## Verificação

Os SPIR-V foram validados para Vulkan 1.1. O teste host e o Actions cobrem o mapeamento de formatos, os lotes, a ordem das barreiras e as cópias com bordas ímpares de mips e camadas. As regressões dos caminhos de sombra BC, upload de render targets e decode BC paralelo também passaram no host.

O teste com Vulkan por software (Lavapipe) executou os três shaders de conversão e conferiu cor e alpha em todos os texels das amostras de BC2, BC3 e BC7. A amostra BC3 de 1023×67 passou por dois lotes. Como a GPU virtual não oferece imagens ASTC, o teste leu os blocos produzidos e decodificou-os na CPU. O teste da amostragem ASTC no jogo fica para o Edge 60.

Veja o código-fonte dos shaders, a licença e a reprodução da compilação em [third_party](../../third_party/bcn_layer_shader_v3/README.md).
