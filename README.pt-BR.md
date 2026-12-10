# Driveclub — Daedalus Android · Bionic

Port Android de **Driveclub (PS4), versão 1.28**, com **runtime Android/Bionic nativo**, **recompilação ARM64 AOT local** e **renderização Vulkan**.

**Versão 0.1.0 · build 103 (ARM64 AOT)**

[Downloads / Releases](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/releases) · [Código-fonte da versão](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/tree/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329) · [Branch Android](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/tree/android-balanced-perf) · [Notas da versão](RELEASE_NOTES.md)

[English](README.md) | **Português (Brasil)**

Fork mantida por **[erickmendes22](https://github.com/erickmendes22) — [Daedalus Emulator](https://www.youtube.com/@daedalusemulator)**, baseada no projeto original [OverkillLabs3/driveclub-recomp](https://github.com/OverkillLabs3/driveclub-recomp) para Windows e Linux.

## Runtime nativo Android/Bionic

O código x86-64 original do jogo é recompilado localmente para ARM64 nativo (AOT), substituindo o FEX como backend padrão. O launcher prepara o executável e os módulos no aparelho, aplica os patches compatíveis escolhidos, compila e valida o código nativo e reaproveita o cache de compilação compatível. Os arquivos grandes permanecem na instalação selecionada. Os serviços de sistema do PS4 são reimplementados no runtime, e o renderizador baseado no shadPS4 traduz os comandos gráficos para Vulkan.

O port não depende de streaming, não é um emulador genérico de PS4 e não distribui arquivos ou imagens preparadas do jogo.

## Principais recursos

- Launcher temático de Driveclub, menu durante o jogo, enquadramento de tela e entrada direta opcional.
- AOT ARM64 local com progresso, retomada de cache compatível e validação do código compilado.
- Driver Vulkan do sistema, **Turnip Gen8 V39-patched** integrado para Adreno compatível e importação de drivers ZIP personalizados, com validação.
- **FSR 3.1:** AA nativo, Qualidade, Equilibrado e Desempenho; modo sem upscale com resolução manual. GSR 2 removido.
- Resolução interna manual em 540p, 720p, 900p ou 1080p; saída em 720p ou 1080p. Presets de upscale temporal calculam a resolução interna.
- Cadência original de 30 FPS, 60 FPS fixos, FPS desbloqueado e modo variável com limites de 40/45/60/90/120 FPS. Limites altos são experimentais.
- Patches de sombras, reflexos (incluindo SSR), pós-processamento, geometria distante e modo foto.
- Otimizações de sincronização, gravação de comandos Vulkan, shaders e cache de texturas; VRS 2×2 opcional, ADPF e afinidade de threads de gravação conforme suporte.
- Controles de corrida na tela com volante, setas ou inclinação, tamanho e visibilidade ajustáveis, sensibilidade de direção, posição do volante editável, aceleração e freio analógicos e suporte a controles físicos.
- HUD Compacto, Detalhado ou Oculto. FPS e tempo de quadro reais; CPU, GPU e RAM no modo detalhado. Métricas indisponíveis são sinalizadas e a GPU pode ser estimada.
- Seleção de pasta com o jogo extraído, instalação de PKGs compatíveis, atualizações, backup/importação de saves, histórico de logs e captura de diagnóstico gráfico.
- Seleção unificada de idioma entre aplicativo e jogo, com 21 idiomas e modo automático.

## Presets FSR 3.1

| Preset | Entrada para saída 720p | Entrada para saída 1080p |
| --- | --- | --- |
| Desativado | Resolução manual | Resolução manual |
| AA nativo | Resolução manual | Resolução manual |
| Qualidade | 856 × 480 | 1280 × 720 |
| Equilibrado | 752 × 424 | 1128 × 632 |
| Desempenho | 640 × 360 | 960 × 544 |

As dimensões seguem o alinhamento validado nos [testes de resolução do FSR](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/tests/test_fsr_render_size.py). O AA nativo atua na resolução de renderização. O FSR mantém os passes de desfoque e profundidade de campo necessários à reconstrução temporal; o patch incompatível que os remove é desativado ao selecionar FSR. Alterações de resolução ou patches podem exigir nova preparação.

## Idiomas

Japonês, inglês (EUA e Reino Unido), francês, espanhol (Espanha e América Latina), alemão, italiano, neerlandês, português (Brasil e Portugal), russo, coreano, chinês tradicional e simplificado, finlandês, sueco, dinamarquês, norueguês, polonês e turco.

O modo automático acompanha o idioma do Android e utiliza inglês para idiomas não suportados. A mesma seleção vale para o jogo na próxima abertura; os textos dependem dos arquivos instalados, com alternativas caso o idioma escolhido não esteja disponível. A build 103 amplia a tradução dos menus principais, mas textos secundários ainda podem permanecer em inglês ou na tradução anterior.

## Requisitos

- **Android 11 ou superior** (API 30).
- Aparelho **ARM64 (arm64-v8a)** compatível com o perfil ARMv8.2 do runtime.
- **Páginas de memória de 4 KB** para o renderizador atual.
- GPU e driver Vulkan compatíveis. O Turnip integrado é destinado a dispositivos Adreno suportados; a compatibilidade depende do GPU, driver e versão do Android.
- Sua própria cópia de **Driveclub 1.28** extraída ou PKGs locais compatíveis. O instalador aceita CUSA00003 e CUSA00093 em formatos FPKG completos suportados; nem todos os formatos ou executáveis regionais foram validados.

O port ainda é experimental. O desempenho depende do aparelho, driver, resolução e conteúdo. FPS selecionado não é garantia de desempenho; recursos exclusivos do PC e funcionalidades online do projeto original não estão implicitamente validados no Android.

## Instalação

1. Baixe o APK ARM64 assinado em [Releases](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/releases), quando estiver publicado. Os artefatos de CI no Actions podem utilizar uma assinatura diferente da original.
2. Abra o launcher e selecione a pasta do jogo extraído ou utilize a instalação por PKG.
3. Confirme a versão **1.28**. Aplique a atualização por PKG ou escolha uma pasta de atualização existente, se necessário. Pastas que já contenham a atualização podem ser usadas diretamente.
4. Configure driver, gráficos e controles em **Sistema**.
5. Toque em **Jogar**. A preparação, recompilação ARM64 e validação são executadas no aparelho, com reaproveitamento de cache compatível.
6. Use o menu durante o jogo para ajustar controles, HUD e tela, capturar diagnóstico e voltar à garagem.

Exporte seus saves antes de desinstalar. Para atualizar por cima, utilize uma versão mais nova com o mesmo certificado de assinatura original.

## Créditos

- **[erickmendes22 / Daedalus Emulator](https://github.com/erickmendes22)** — manutenção desta fork, integração Android, launcher, controles e otimizações.
- **[OverkillLabs3/driveclub-recomp](https://github.com/OverkillLabs3/driveclub-recomp)** e colaboradores — port nativo original para PC, runtime, implementação do jogo e arte utilizada pelo launcher.
- **[shadPS4](https://github.com/shadps4-emu/shadPS4)** — base do renderizador Vulkan e tradução de shaders.
- **[ducvd89/Bloodborne-Android](https://github.com/ducvd89/Bloodborne-Android)** — infraestrutura Android/Bionic e backend ARM64.
- **[ducvd89/Bloodborne-android-rebuild-tool](https://github.com/ducvd89/Bloodborne-android-rebuild-tool/tree/6ebb33b0c729a3942fddaa03965360c699d7d900)** — recompilador ARM64 AOT original, com a variante e os arquivos de link adaptados no [The Last of Us Remastered Android](https://github.com/erickmendes22/tlou-remastered-android/tree/95e133397cc8efbcbf55ac947dd517f4afe5bd11/android/aot).
- **[Daedalus GoW III](https://github.com/erickmendes22/gow3_android_daedalus_fork)** — referência do perfil de compilação AOT e integração Bionic de PKG.
- **[videobitva/orbis](https://github.com/videobitva/orbis/tree/13f1294a87a53d54f82feec56acbfd03f50667a9)** — parsers Orbis PKG/PFS.
- **[bylaws/libadrenotools](https://github.com/bylaws/libadrenotools)** e **[liblinkernsbypass](https://github.com/bylaws/liblinkernsbypass)** — carregamento de drivers Vulkan personalizados.
- **[StevenMXZ](https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/tag/v39)** e **[Mesa / Turnip](https://gitlab.freedesktop.org/mesa/mesa)** — driver integrado Turnip Gen8 V39-patched e seus componentes de origem.
- **[AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)** — tecnologia FSR.
- **Kravickas, TonySSS, ZipperedRain, kalaposfos, squidbus, illusion e u/Charlie_Muggins** — patches comunitários, conforme créditos do projeto original.
- **[FEX-Emu](https://github.com/FEX-Emu/FEX)** — backend histórico de tradução de CPU utilizado durante o desenvolvimento anterior.
- **[SDL3](https://github.com/libsdl-org/SDL)**, **[FFmpeg](https://ffmpeg.org)**, Vulkan Memory Allocator e demais bibliotecas de origem.

Consulte a [documentação AOT](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/docs/android-aot.md), a [proveniência PKG/PFS](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/android/pkg/vendor/SOURCE.md), os [avisos do Turnip](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/android/third_party/turnip-gen8-v39-patched/NOTICE.txt) e a [proveniência do loader Vulkan](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/android/third_party/adrenotools/UPSTREAM.md) para revisões e licenças dos componentes.

## Suporte e desenvolvimento

**YouTube:** [@daedalusemulator](https://www.youtube.com/@daedalusemulator)  
**Problemas e sugestões:** [GitHub Issues](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/issues)

Informe aparelho, Android, GPU, driver, versão do jogo, número da build, opções gráficas e logs exportados. Em caso de defeito visual, envie também o diagnóstico gráfico, quando disponível.

[Instruções de build Android](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/docs/android-aot.md) · [Validação CI da build 103](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/48463705531) · [Documentação original de PC](README.pc.md)

## Licença

**GNU GPL v2 ou posterior** para o projeto original ([LICENSE](LICENSE)). Os componentes de terceiros preservam suas próprias licenças, inclusive o compilador AOT GPL-3.0-or-later. Veja os [avisos de terceiros](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/packaging/release/THIRD_PARTY_NOTICES.txt) e as referências acima.

Nenhum arquivo do jogo é distribuído. Projeto independente, sem afiliação ou endosso da Sony Interactive Entertainment ou Evolution Studios.
