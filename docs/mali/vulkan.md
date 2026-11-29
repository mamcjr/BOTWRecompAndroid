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

## Transaction Elimination, AFBC e hashes de recursos (prioridade alta de investigação)

Escopo: Mali-G57 (Valhall) e posteriores, incluindo G615 MC2; validar capacidades e comportamento por GPU e driver, sem presumir suporte uniforme. Transaction Elimination (TE) usa assinaturas/CRC de tiles para evitar escritas externas redundantes quando o conteúdo permanece igual. É gerenciada pelo hardware/driver; não implementar CRC de tiles por software. AFBC comprime imagens sem perdas quando aplicável, enquanto tile memory mantém intermediários locais; são mecanismos complementares, não garantias de redução de RAM alocada.

- Rastrear o último layout real de cada subrecurso e evitar transições desnecessárias para VK_IMAGE_LAYOUT_UNDEFINED em imagens cujo conteúdo deve ser preservado. Usar layouts compatíveis com TE conforme documentação ARM e driver; nunca sacrificar sincronização, ownership ou correção. UNDEFINED continua válido para descarte intencional.
- Preferir clears via loadOp quando apropriado, storeOp DONT_CARE apenas para resultados descartáveis, attachments transitórios e memória lazily allocated quando suportada. Investigar blits, cópias, storage writes, feedback e views que invalidem assinaturas ou impeçam AFBC; não substituir operações sem equivalência visual e semântica.
- Deduplicar texturas imutáveis por hash de conteúdo, com chave incluindo formato, dimensões, mipmaps, layers, sRGB e parâmetros de conversão. Verificar igualdade em colisões; não compartilhar recursos mutáveis sem controle de versões, aliasing e vida útil. Calcular hash preferencialmente no upload/alteração, não em todos os frames; evitar readback GPU-CPU.
- Cache BC→ASTC: incluir hash do conteúdo, formato de origem/destino, qualidade, versão do conversor e parâmetros relevantes. Limitar RAM/disco, invalidar entradas incompatíveis e medir custo de hashing versus economia. Para shaders/pipelines preservar caches existentes, incluindo estado, especializações e identidade/compatibilidade do driver; não confundir hash de recursos com TE.
- Protocolo A/B: mesma build, save, câmera, resolução, driver e clocks/condições térmicas comparáveis; três repetições com cache quente e teste separado de cache frio. Medir GPU time p50/p95/p99, tráfego externo de leitura/escrita, tiles eliminados e compressão quando contadores estiverem disponíveis, PSS/RSS, memória de texturas e custo CPU. Incluir cena estática e mundo aberto em movimento. Usar Arm Performance Studio/Streamline quando suportado; ausência de contadores não comprova TE. Validar imagem, sombras, terreno e estabilidade em G57 e G615, além de regressões em outras GPUs suportadas. Manter fallback e não habilitar alterações agressivas por padrão sem evidência.

Referência técnica: [Khronos Vulkan Samples — Layout transitions](https://docs.vulkan.org/samples/latest/samples/performance/layout_transitions/README.html). Status: proposta de investigação, não implementação ou ganho comprovado.
