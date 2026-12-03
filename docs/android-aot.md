# Compilação ARM64 local no Android

O APK AOT usa `org.driveclub.port`, o pacote do launcher anterior. Com a mesma assinatura, o Android aproveita as pastas selecionadas, as instalações de PKG e os saves quando atualiza o aplicativo. A preparação lê a versão no `eboot.bin`, vincula os módulos, aplica as opções escolhidas à entrada do compilador e gera código ARM64 no aparelho. O jogo abre os arquivos grandes na pasta selecionada.

A compilação usa dois workers e retoma os shards compatíveis após interrupções. O cache depende da imagem vinculada, dos patches e do compilador. O launcher valida o ABI 2, o SHA-256 da biblioteca e o relatório de cobertura antes de liberar a execução. O diagnóstico inclui as fases de compilação, a instalação dos hooks gráficos e as entradas ARM64 que faltarem durante a execução.

As instruções `VMASKMOVPS` identificadas no executável e no `libfmod.prx` usam rotinas ARM64 que respeitam a máscara de cada faixa de dados. O vinculador valida as sequências x86 antes de inserir as chamadas, que fazem o compilador gravar o estado YMM completo. O diagnóstico registra os endereços de unidades sem tradução, caso o compilador encontre outras operações incompatíveis.

O perfil usa ARMv8.2, `-O1`, `--resume-entries` e `--no-callee-saved`, com TSO desativado. O runtime usa callbacks nativos para os pontos de culling, limpeza do gerenciador de recursos, alocação compartilhada e readbacks gráficos. Os hooks de câmera, horizonte, replay e repetição de menu que geram código x86 durante a execução ainda precisam de adaptação.

## Build do APK

Com o SDK e as dependências Android preparados pelo fluxo existente, execute na raiz do repositório:

```sh
android/tools/stage-aot-compiler.sh
gradle -p android -PdriveclubCpu=aot assembleDebug
python3 android/tools/verify-apk.py android/build/outputs/apk/debug/driveclub-android-debug.apk
```

O script de staging aceita como argumento um APK doador já baixado. Ele confere o SHA-256 do doador e extrai o compilador genérico, o bundle de link e os avisos de licença.

## Código-fonte dos componentes

- Perfil de compilação local do [God of War III](https://github.com/erickmendes22/gow3_android_daedalus_fork/commit/4f712ed679dd8c8dc34359d4e2520f1199547af9).
- Compilador [Bloodborne Android Rebuild Tool, por ducvd89](https://github.com/ducvd89/Bloodborne-android-rebuild-tool/tree/6ebb33b0c729a3942fddaa03965360c699d7d900), GPL-3.0-or-later, com os patches e o [script de build da variante `3-tlou-string`](https://github.com/erickmendes22/tlou-remastered-android/tree/95e133397cc8efbcbf55ac947dd517f4afe5bd11/android/aot).
- [Runtime ARM64 do Bloodborne Android](https://github.com/ducvd89/Bloodborne-Android/tree/b6d4cfb6972c84d4029f54765406ec143df3c30e/cpu), adaptado em `cpu/aot/`.
