#!/usr/bin/env bash
set -euo pipefail
mkdir -p out/launcher-preview
adb_binary=$(type -P adb)
# A hung instrumentation runner or accessibility dump must leave evidence and
# fail this gate instead of consuming the entire job timeout.
adb() { timeout --foreground 30s "$adb_binary" "$@"; }
phase() {
    printf '[launcher-smoke] %s\n' "$1"
    printf '%s\n' "$1" >out/launcher-preview/last-phase.txt
}
finish() {
    local result=$1
    if [ -n "${controls_log_pid:-}" ]; then kill "$controls_log_pid" 2>/dev/null || true; fi
    # Keep the test-labelled HUD capture even if a later assertion stops the gate.
    adb exec-out run-as org.driveclub.port cat files/performance-test-screenshots/hud-detailed-test.png \
        >/tmp/driveclub-hud-test.png 2>/dev/null || true
    if [ -s /tmp/driveclub-hud-test.png ]; then
        cp /tmp/driveclub-hud-test.png out/launcher-preview/hud-amostra-teste.png || true
    fi
    if [ "$result" -ne 0 ]; then
        adb exec-out screencap -p >out/launcher-preview/failure.png 2>/dev/null || true
        adb shell dumpsys activity activities >out/launcher-preview/activities.txt 2>&1 || true
        adb shell dumpsys window >out/launcher-preview/windows.txt 2>&1 || true
        adb shell dumpsys activity instrumentation >out/launcher-preview/runners.txt 2>&1 || true
    fi
    adb logcat -d -t 5000 >out/launcher-preview/logcat.txt 2>&1 || true
}
trap 'finish "$?"' EXIT
phase 'Installing the launcher and test APKs'
adb install -r android/build/outputs/apk/debug/*.apk
adb install -r android/build/outputs/apk/androidTest/debug/*.apk
adb shell wm size 1080x2160
adb shell wm density 420
# The OS first-use immersive tutorial is not part of the launcher UI and
# can obscure the focus-sensitive landscape instrumentation. Acknowledge
# it on the disposable CI emulator before starting any tests.
adb shell settings put secure immersive_mode_confirmations confirmed
"$adb_binary" logcat -v threadtime DriveclubControlsTest:I '*:S' >out/launcher-preview/control-test-phases.txt 2>&1 &
controls_log_pid=$!
phase 'Running Android integration tests (180-second deadline)'
timeout --foreground 180s "$adb_binary" shell am instrument -w -r org.driveclub.port.test/android.test.InstrumentationTestRunner \
    | tee out/launcher-preview/instrumentation.txt
grep -Eq '^OK \([1-9][0-9]* tests?\)[[:space:]]*$' out/launcher-preview/instrumentation.txt
phase 'Opening the game library'
adb shell am start -W -n org.driveclub.port/.PortActivity
# Read accessibility labels and tap their bounds independently of screen density.
query_node() {
    adb shell uiautomator dump /sdcard/launcher-window.xml >/dev/null || return
    adb pull /sdcard/launcher-window.xml /tmp/launcher-window.xml >/dev/null || return
    python3 - "$1" "${2:-find}" <<'PY'
import re, subprocess, sys, xml.etree.ElementTree as ET
nodes = list(ET.parse('/tmp/launcher-window.xml').iter('node'))
if any(n.get('resource-id') == 'android:id/immersive_cling_title' for n in nodes):
    acknowledge = next(n for n in nodes if n.get('resource-id') == 'android:id/ok')
    l,t,r,b = map(int, re.findall(r'\d+', acknowledge.get('bounds')))
    subprocess.run(['adb','shell','input','tap',str((l+r)//2),str((t+b)//2)],check=True,timeout=30)
    print('Dismissed the Android first-use full-screen tutorial.')
    sys.exit(1)
if any(n.get('text') == "Pixel Launcher isn't responding" for n in nodes):
    close = next(n for n in nodes if n.get('resource-id') == 'android:id/aerr_close')
    l,t,r,b = map(int, re.findall(r'\d+', close.get('bounds')))
    subprocess.run(['adb','shell','input','tap',str((l+r)//2),str((t+b)//2)],check=True,timeout=30)
    sys.exit(1)
for n in nodes:
    if sys.argv[1].casefold() in [n.get(k, '').casefold() for k in ('text', 'content-desc', 'resource-id')]:
        if sys.argv[2] == 'tap':
            l,t,r,b = map(int, re.findall(r'\d+', n.get('bounds')))
            subprocess.run(['adb','shell','input','tap',str((l+r)//2),str((t+b)//2)],check=True,timeout=30)
        break
else:
    sys.exit('Missing UI element: ' + sys.argv[1])
PY
}
node() {
    for attempt in 1 2 3 4 5; do
        if query_node "$@"; then return 0; fi
        sleep 1
    done
    cat /tmp/launcher-window.xml
    return 1
}
scroll_to() {
    for attempt in 1 2 3 4 5 6; do
        if query_node "$@"; then return 0; fi
        # Dialog buttons can begin above the bottom of the activity's scroll area.
        # Start the gesture inside the visible scroll container in either layout.
        read -r x start_y end_y < <(python3 - <<'PY'
import re
import xml.etree.ElementTree as ET

nodes = ET.parse('/tmp/launcher-window.xml').iter('node')
for node in nodes:
    if node.get('class') == 'android.widget.ScrollView' and node.get('scrollable') == 'true':
        left, top, right, bottom = map(int, re.findall(r'\d+', node.get('bounds')))
        height = bottom - top
        print((left + right) // 2, top + height * 4 // 5, top + height * 7 // 20)
        break
else:
    print(540, 1750, 850)
PY
        )
        adb shell input swipe "$x" "$start_y" "$x" "$end_y" 350
    done
    cat /tmp/launcher-window.xml
    return 1
}
scroll_top() {
    for attempt in 1 2 3; do adb shell input swipe 540 500 540 1800 250; done
}
phase 'Checking the first-run installation flow'
node 'Adicionar Driveclub'
adb exec-out screencap -p > out/launcher-preview/primeira-abertura.png
node 'Instalar jogo base por PKG' tap
for attempt in 1 2 3 4 5; do
    adb shell uiautomator dump /sdcard/launcher-window.xml >/dev/null
    adb pull /sdcard/launcher-window.xml /tmp/launcher-window.xml >/dev/null
    if grep -qi 'package="[^"]*documentsui"' /tmp/launcher-window.xml; then break; fi
    sleep 1
done
grep -qi 'package="[^"]*documentsui"' /tmp/launcher-window.xml
if grep -qi 'Use this folder' /tmp/launcher-window.xml; then
    echo 'Base installation must select the PKG before its destination folder.' >&2
    exit 1
fi
adb shell input keyevent BACK
node 'Jogo base'
adb exec-out screencap -p > out/launcher-preview/biblioteca.png
phase 'Checking the extracted-game folder picker'
node 'Escolher pasta do jogo' tap
for attempt in 1 2 3 4 5; do
    adb shell uiautomator dump /sdcard/launcher-window.xml >/dev/null
    adb pull /sdcard/launcher-window.xml /tmp/launcher-window.xml >/dev/null
    if grep -qi 'package="[^"]*documentsui"' /tmp/launcher-window.xml; then break; fi
    sleep 1
done
grep -qi 'package="[^"]*documentsui"' /tmp/launcher-window.xml
adb shell input keyevent BACK
scroll_top
phase 'Checking system information'
node 'Sistema' tap
node 'Processador gráfico'
adb exec-out screencap -p > out/launcher-preview/sistema.png
phase 'Checking custom Vulkan driver selection and the ZIP picker'
scroll_to 'Selecionar driver' tap
node 'Drivers Vulkan'
grep -Fq 'Turnip v27.0.0-R3' /tmp/launcher-window.xml
if grep -Fq 'Controlador do sistema' /tmp/launcher-window.xml; then
    test_controls='Testar controlos no ecrã'
    save_wheel='Guardar posição'
    framing='Ecrã e enquadramento'
    fill_screen='Preencher ecrã (esticar)'
else
    grep -Fq 'Driver do sistema' /tmp/launcher-window.xml
    test_controls='Testar controle na tela'
    save_wheel='Salvar posição'
    framing='Tela e enquadramento'
    fill_screen='Preencher tela (esticar)'
fi
adb exec-out screencap -p >out/launcher-preview/drivers-instalados.png
node 'Fechar' tap
scroll_to 'Adicionar driver (.zip)' tap
for attempt in 1 2 3 4 5; do
    adb shell uiautomator dump /sdcard/launcher-window.xml >/dev/null
    adb pull /sdcard/launcher-window.xml /tmp/launcher-window.xml >/dev/null
    if grep -qi 'package="[^"]*documentsui"' /tmp/launcher-window.xml; then break; fi
    sleep 1
done
grep -qi 'package="[^"]*documentsui"' /tmp/launcher-window.xml
adb exec-out screencap -p >out/launcher-preview/driver-importar.png
adb shell input keyevent BACK
phase 'Checking real patch options'
scroll_to 'Configurar gráficos e desempenho' tap
node 'Gráficos e desempenho'
node '30 FPS · original'
node '60 FPS · cadência fixa'
node 'Desbloqueado · experimental'
node 'FPS variável · limite ajustável'
adb exec-out screencap -p >out/launcher-preview/desempenho-opcoes.png
scroll_to 'Selecionar resolução interna' tap
node '960 × 540'
node '1280 × 720'
node '1600 × 900'
node '1920 × 1080' tap
scroll_to 'Selecionar resolução de saída do jogo' tap
node '1280 × 720'
node '1920 × 1080' tap
node 'Cancelar' tap
phase 'Checking the performance HUD preview without a game runtime'
scroll_to 'Testar indicador de desempenho' tap
node 'PRÉVIA DO INDICADOR'
node 'Indicador Compacto; toque para detalhado'
grep -Fq 'Aguardando frames do jogo' /tmp/launcher-window.xml
adb exec-out screencap -p >out/launcher-preview/hud-compacto.png
node 'Indicador Compacto; toque para detalhado' tap
node 'Indicador Detalhado; toque para oculto'
grep -Fq 'CPU do jogo' /tmp/launcher-window.xml
grep -Fq 'RAM do jogo' /tmp/launcher-window.xml
adb exec-out screencap -p >out/launcher-preview/hud-detalhado.png
node 'Indicador Detalhado; toque para oculto' tap
node 'Indicador Oculto; toque para compacto'
if grep -Fq 'Desempenho do jogo.' /tmp/launcher-window.xml; then
    echo 'The hidden HUD still appears in the accessibility tree.' >&2
    exit 1
fi
node 'Indicador Oculto; toque para compacto' tap
node 'Voltar à garagem' tap
phase 'Checking racing controls'
scroll_to "$test_controls" tap
node 'Mostrar botões de menu'
adb exec-out screencap -p > out/launcher-preview/controles-corrida.png
phase 'Checking menu controls'
node 'Mostrar botões de menu' tap
node 'Mostrar controles de corrida'
adb exec-out screencap -p > out/launcher-preview/controles-menu.png
node 'Voltar à garagem' tap
phase 'Checking the wheel layout editor'
scroll_to 'Editar posição do volante' tap
node 'Posição do volante'
node 'Restaurar posição' tap
node "$save_wheel" tap
node 'Voltar à garagem' tap
phase 'Checking screen framing choices'
scroll_top
scroll_to "$framing" tap
node "$fill_screen" tap
adb shell run-as org.driveclub.port cat files/fill-screen | grep -qx '1'
scroll_to "$framing" tap
node 'Manter proporção' tap
adb shell run-as org.driveclub.port cat files/fill-screen | grep -qx '0'
phase 'Checking launcher language changes'
scroll_to 'Idioma · Português (Brasil)' tap
node 'English (US)' tap
scroll_top
node 'System'
scroll_to 'Language · English (US)' tap
node 'Español (España)' tap
scroll_top
node 'Sistema'
scroll_to 'Idioma · Español (España)' tap
scroll_to 'Português (Brasil)' tap
scroll_top
node 'Biblioteca'
phase 'Checking persistent diagnostics'
scroll_top
scroll_to 'Ver logs' tap
node 'Logs recentes'
node 'Fechar' tap
phase 'Exporting the diagnostic log'
scroll_to 'Exportar logs' tap
node 'Save' tap
# DocumentsUI can create an empty file before delivering the URI to our activity.
for attempt in $(seq 1 20); do
    exported=$(adb shell find /sdcard/ -name driveclub-diagnostico.txt | tr -d '\r' | head -1)
    if [ -n "$exported" ] && adb shell cat "$exported" > /tmp/driveclub-export.txt &&
        grep -Fq '[Sessão]' /tmp/driveclub-export.txt && grep -Fq '[Vulkan]' /tmp/driveclub-export.txt; then
        phase 'All integration and launcher checks passed'
        echo 'Verified session and Vulkan records in the exported document.'
        exit 0
    fi
    sleep 1
done
adb shell run-as org.driveclub.port cat files/driveclub.log
adb shell ls -l /sdcard/Download/
exit 1
