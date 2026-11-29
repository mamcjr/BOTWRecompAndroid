# Shaders e texturas

Fontes: [Arm Performance Studio (Mali Offline Compiler e treinamento)](https://developer.arm.com/tools-and-software/arm-performance-studio), [Arm GPU Best Practices](https://developer.arm.com/mobile-graphics-and-gaming/vulkan-api-best-practices-on-arm-gpus), [Vulkan specification](https://docs.vulkan.org/spec/latest/index.html).

Auditar SPIR-V gerado: registradores, spills, operações de textura, divergência, precisão e compilação de variantes. FP16 exige suporte e avaliação da precisão; evitar redução indiscriminada. Offline Compiler estima custos, não substitui medição real.

Consultar formatos com vkGetPhysicalDeviceFormatProperties2 e vkGetPhysicalDeviceImageFormatProperties2. Não presumir BCn disponível; investigar conversão para ETC2/EAC ou ASTC conforme qualidade e suporte. Preservar sRGB, canais, alpha, mipmaps e normal maps. Comparar custo de transcodificação, memória, tempo de carregamento e aparência com fallback descomprimido. Cache deve identificar conteúdo, formato e versão do conversor.

Avaliar VRS somente se features e propriedades necessárias estiverem presentes; não pressupor suporte na G615 MC2. Medir custo de upscaling e frame generation separadamente do FPS real.
