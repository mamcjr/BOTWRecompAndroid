# Android: Vulkan, drivers e pacing

Fontes oficiais:
- [Android: Vulkan em engines nativas](https://developer.android.com/games/develop/vulkan/native-engine-support)
- [Ferramentas e recursos avançados](https://developer.android.com/games/develop/vulkan/tools-and-advanced-features)
- [Android Frame Pacing / Swappy](https://developer.android.com/games/sdk/frame-pacing)
- [Extensões de frame pacing](https://developer.android.com/games/develop/vulkan/frame-pacing-extensions)

Registrar API Vulkan, vendor/device ID, driverVersion, driverID quando disponível, features, extensões, formatos e limites. Android API e versão Vulkan são independentes. Turnip não é driver Mali. Tratar driver OEM como baseline; não assumir que Mesa PanVK funciona no Android alvo.

Investigar swapchain, orientação/pre-rotation, refresh rate, filas e latência. Acquire/present não substituem sincronização explícita. Avaliar Swappy ou extensões de timing se disponíveis e compatíveis com a lógica do jogo.

Registrar estado térmico, clocks quando acessíveis, pressão de memória e comportamento em background/foreground. Não desativar proteção térmica. Testar desempenho sustentado e recuperação após menus e carregamentos.
