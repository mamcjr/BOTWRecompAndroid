# Arquitetura Mali

## Referências
- [Arm Vulkan best practices e catálogo de documentação](https://developer.arm.com/mobile-graphics-and-gaming/vulkan-api-best-practices-on-arm-gpus)
- [Arm Performance Studio e treinamento de arquitetura](https://developer.arm.com/tools-and-software/arm-performance-studio)

## Notas para o fork
A G615 integra a quarta geração Valhall. Renderização em tiles permite manter parte dos dados de attachments em memória interna; transferências para RAM externa custam energia e largura de banda. A configuração MC2 possui dois shader cores; não extrapolar desempenho a partir de GPUs com mais cores. Dimensões de tiles e capacidade interna não devem ser hardcoded.

Investigar: número de passes, bytes de read/write externos, overdraw, carga de geometria e fragmentos, trabalho compute concorrente. Separar hipóteses de arquitetura de comportamento observado no driver.
