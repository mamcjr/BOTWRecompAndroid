# Vulkan: render passes, memória e sincronização

Fontes:
- [Arm Vulkan best practices](https://developer.arm.com/mobile-graphics-and-gaming/vulkan-api-best-practices-on-arm-gpus)
- [Arm: mapeamento de barreiras ao hardware Mali](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-synchronization-how-pipeline-barriers-map-to-mali-gpu-hardware)
- [Khronos: pipeline barriers](https://docs.vulkan.org/samples/latest/samples/performance/pipeline_barriers/README.html)
- [Vulkan specification](https://docs.vulkan.org/spec/latest/index.html)

Checklist de investigação NVN → Vulkan:
- Medir encerramentos de passes, cópias de feedback e readbacks; investigar fusão apenas com equivalência semântica.
- Usar load/store apropriados à vida útil do attachment. Não descartar resultados consumidos posteriormente.
- Avaliar attachments transitórios e subpasses, condicionados a suporte e uso real.
- Revisar dependências por recurso e estágio; agrupar barreiras quando correto. Não remover sincronização necessária.
- Comparar dynamic rendering e render passes tradicionais por driver; não presumir superioridade universal.
- Reutilizar alocações, staging e descriptors quando vida útil permitir; rastrear heaps, orçamento e fragmentação.
- Cache de pipelines deve distinguir dispositivos, drivers e versões de shaders; controlar tamanho e invalidar quando necessário.

Critério: validação Vulkan sem novos erros, equivalência visual e benchmark A/B antes de ativação padrão.
