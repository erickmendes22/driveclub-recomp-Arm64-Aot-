package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.text.format.Formatter;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;
import android.widget.*;
import java.io.IOException;
import java.util.Locale;
import java.util.ArrayList;
import java.util.concurrent.Executors;
import java.util.concurrent.ExecutorService;

public final class PortActivity extends Activity {

    private static native String probeGraphics();
    static native String inspect(byte[] sfo);
    private static boolean nativeReady;
    static boolean nativeAvailable() { return nativeReady; }
    private long hostPageSize;

    private static final int SFO = 1, BASE = 2, UPDATE = 3, EXPORT_LOG = 4, INSTALL_PKG = 5,
            IMPORT_DRIVER = 6, EXPORT_GRAPHICS = 7, PKG_WRITE_ACCESS = 8, EXPORT_PGO = 9,
            PKG_BASE_FOLDER = 10, UPDATE_PKG = 11;
    private static final int BG = 0xff101116, PANEL = 0xff202128, RED = 0xffff394e,
            WHITE = 0xfffafafa, MUTED = 0xffc0c1ca;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private GameLibrary library;
    private String localStatus = "Escolha como adicionar o jogo base.";
    private String ebootBuild;
    private boolean hasBaseArchives;
    private java.nio.file.Path prepared;
    private PerformanceSettings preparedSettings;
    private boolean preparing;
    private boolean gameLaunched;
    private Button play, rebuild;
    private Button installButton, updateButton, cancelInstallButton;
    private ProgressBar installProgress;
    private TextView installText;
    private final ArrayList<Button> sourceActions = new ArrayList<>();
    private PkgInstallClient pkg;
    private final PkgInstallClient.Listener pkgEvents = this::onPackageEvent;
    private boolean packageBusy;
    private Uri pendingPackage, pendingPackageBase, baseInstallTarget;
    private boolean inspectingUpdate;
    private PkgInstaller.Plan pendingPackagePlan;
    private String packageStatus = "";
    private int packageProgress;
    private long graphicsQuery;
    private boolean driverBusy;
    private String driverStatus;
    private String selectedDriverName = "Consultando…";
    private TextView preparation;
    private PortLog log;
    private LinearLayout page, tabs, content;
    private TextView pad;
    private boolean system;
    private String gpu = "Consultando o driver…";
    private String controller = "Mova o analógico ou pressione um gatilho.";

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        log = new PortLog(this);
        log.session(this);
        log.write("JNI", "Carregando biblioteca nativa");
        try {
            System.loadLibrary("driveclub_android");
            nativeReady = true;
        } catch (LinkageError e) {
            log.write("JNI", e.toString());
            localStatus = "Falha ao carregar a biblioteca nativa. Consulte os logs.";
        }
        library = new GameLibrary(this);
        pkg = PkgInstallClient.get(this);
        if (state != null) {
            String target = state.getString("base-install-target");
            if (target != null) baseInstallTarget = Uri.parse(target);
            inspectingUpdate = state.getBoolean("inspecting-update");
        }
        if (state != null && state.getString("pkg-plan") != null) {
            try {
                pendingPackagePlan = PkgInstaller.response(state.getString("pkg-plan"));
                pendingPackage = Uri.parse(state.getString("pkg-source"));
                String base = state.getString("pkg-base");
                pendingPackageBase = base == null ? null : Uri.parse(base);
            } catch (IOException failure) { log.write("PKG", failure.getMessage()); }
        }
        packageBusy = pkg.active() || pendingPackagePlan != null;
        if (pkg.active()) packageStatus = pkg.installing() ? "Instalando PKG…" : "Lendo os metadados do PKG…";
        hostPageSize = android.system.Os.sysconf(android.system.OsConstants._SC_PAGESIZE);
        log.write("Memória", "Página do sistema: " + hostPageSize + " bytes");
        system = state != null && state.getBoolean("system");
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(BG);
        scroll.setFillViewport(true);
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(android.view.WindowInsets.Type.systemBars()
                    | android.view.WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return insets;
        });
        getWindow().setDecorFitsSystemWindows(false);
        page = column();
        scroll.addView(page);
        setContentView(scroll);
        render();
        queryGraphics();
        if (!packageBusy) recoverPackage(null, false);
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    private LinearLayout column() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        return box;
    }

    private TextView text(String value, int size, int color, boolean bold) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setTypeface(Typeface.create(bold ? "sans-serif-condensed" : "sans-serif",
                bold ? Typeface.BOLD : Typeface.NORMAL));
        return view;
    }

    private void inset(View view, int x, int y) { view.setPadding(dp(x), dp(y), dp(x), dp(y)); }

    private void render() {
        ImageView logo = new ImageView(this);
        logo.setImageResource(R.drawable.driveclub_wordmark);
        logo.setContentDescription("Driveclub");
        logo.setScaleType(ImageView.ScaleType.FIT_START);
        inset(logo, 20, 14);
        page.addView(logo, -1, dp(51));

        FrameLayout hero = new FrameLayout(this);
        ImageView photo = new ImageView(this);
        photo.setImageResource(R.drawable.garage_cover);
        photo.setScaleType(ImageView.ScaleType.CENTER_CROP);
        hero.addView(photo, -1, -1);
        View shade = new View(this);
        shade.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[]{0x00000000, 0x30000000, 0xe8101116}));
        hero.addView(shade, -1, -1);
        TextView title = text("Garagem", 44, WHITE, true);
        inset(title, 20, 8);
        hero.addView(title, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM));
        page.addView(hero, -1, dp(getResources().getConfiguration().screenHeightDp < 500 ? 118 : 178));
        TextView version = text(BuildConfig.VERSION_NAME, 12, MUTED, false);
        inset(version, 18, 10);
        FrameLayout.LayoutParams versionParams = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.END);
        hero.addView(version, versionParams);
        tabs = new LinearLayout(this);
        page.addView(tabs);
        content = column();
        inset(content, 18, 14);
        page.addView(content);
        body();
    }

    private void tab(String label, boolean target) {
        LinearLayout container = column();
        TextView button = text(label, 17, system == target ? WHITE : MUTED, true);
        button.setGravity(Gravity.CENTER);
        container.addView(button, -1, dp(48));
        View line = new View(this);
        line.setBackgroundColor(system == target ? RED : PANEL);
        container.addView(line, -1, dp(3));
        container.setSelected(system == target);
        container.setFocusable(true);
        container.setContentDescription(label);
        container.setOnClickListener(v -> { system = target; body(); });
        tabs.addView(container, new LinearLayout.LayoutParams(0, -2, 1));
    }

    private LinearLayout card(String title) {
        LinearLayout box = column();
        inset(box, 16, 12);
        GradientDrawable panel = new GradientDrawable();
        panel.setColor(PANEL);
        panel.setCornerRadius(dp(12));
        box.setBackground(panel);
        LinearLayout.LayoutParams spacing = new LinearLayout.LayoutParams(-1, -2);
        spacing.bottomMargin = dp(10);
        content.addView(box, spacing);
        box.addView(text(title, 21, WHITE, true));
        return box;
    }

    private Button action(LinearLayout box, String label, Runnable callback) {
        Button button = new Button(this, null, android.R.attr.borderlessButtonStyle);
        button.setAllCaps(false);
        button.setText(label);
        button.setTextColor(RED);
        button.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        button.setPadding(0, 0, 0, 0);
        button.setMinHeight(dp(48));
        button.setOnClickListener(v -> callback.run());
        box.addView(button);
        return button;
    }

    private void body() {
        tabs.removeAllViews();
        tab("Biblioteca", false);
        tab("Sistema", true);
        content.removeAllViews();
        pad = null;
        play = null;
        rebuild = null;
        installButton = updateButton = cancelInstallButton = null;
        installText = null;
        installProgress = null;
        sourceActions.clear();
        preparation = null;
        if (system) {
            LinearLayout device = card("Dispositivo");
            device.addView(text(Build.MANUFACTURER + " " + Build.MODEL + "  ·  Android " + Build.VERSION.RELEASE, 15, MUTED, false));
            device.addView(text("Página de memória: " + hostPageSize + " bytes", 14, MUTED, false));
            if (hostPageSize != 4096)
                device.addView(text("O renderizador desta versão exige páginas de 4 KB.", 14, RED, false));
            LinearLayout graphics = card("Processador gráfico");
            graphics.addView(text("Selecionado: " + selectedDriverName, 15, WHITE, true));
            graphics.addView(text(gpu, 16, WHITE, false));
            graphics.addView(text("A troca de driver vale para a próxima abertura do jogo.", 14, MUTED, false));
            sourceActions.add(action(graphics, "Selecionar driver", this::chooseDriver));
            sourceActions.add(action(graphics, "Baixar Turnip", this::browseTurnip));
            sourceActions.add(action(graphics, "Adicionar driver (.zip)", this::addDriver));
            if (driverBusy) {
                graphics.addView(text(driverStatus, 14, MUTED, false));
                ProgressBar progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
                progress.setIndeterminate(true);
                graphics.addView(progress, -1, dp(12));
            }
            PerformanceSettings options = PerformanceSettings.read(this);
            PerformanceSettings.RenderOptions render = PerformanceSettings.readRenderOptions(this);
            LinearLayout performance = card("Gráficos e desempenho");
            performance.addView(text(render.fsrScalesScene()
                    ? options.frameLabel() + "\nInterna pelo preset FSR · saída " + options.outputLabel()
                    : options.summary(), 16, WHITE, true));
            performance.addView(text(render.fsrLabel(), 14, MUTED, false));
            Button configure = action(performance, "FPS, resolução e FSR", () -> choosePerformance(false));
            configure.setContentDescription("Configurar gráficos e desempenho");
            sourceActions.add(configure);
            LinearLayout patches = card("Patches");
            patches.addView(text(options.effectsSummary(), 14, MUTED, false));
            sourceActions.add(action(patches, "Configurar patches", () -> choosePerformance(true)));

            LinearLayout controls = card("Controles e HUD");
            action(controls, "Ajustar controles e HUD", () -> PlayOverlaySettings.show(this, this::body));
            action(controls, "Testar controle na tela", () -> startActivity(new Intent(this, ControlsPreviewActivity.class)));
            action(controls, "Testar indicador de desempenho", () -> startActivity(
                    new Intent(this, ControlsPreviewActivity.class).putExtra("performancePreview", true)));
            pad = text(controller, 14, MUTED, false);
            controls.addView(pad);
            LinearLayout language = card("Idioma do jogo");
            language.addView(text(GameLanguage.label(GameLanguage.preference(this)), 14, MUTED, false));
            sourceActions.add(action(language, "Escolher idioma", this::chooseGameLanguage));
            LinearLayout logs = card("Diagnóstico");
            action(logs, "Ver logs", this::showLog);
            action(logs, "Exportar logs", () -> startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE).setType("text/plain")
                    .putExtra(Intent.EXTRA_TITLE, "driveclub-diagnostico.txt"), EXPORT_LOG));
            if (BuildConfig.PGO_CAPTURE) {
                action(logs, "Exportar perfil PGO", () -> startActivityForResult(
                        new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                                .setType("application/zip").putExtra(Intent.EXTRA_TITLE,
                                        "driveclub-pgo-arm64.zip"), EXPORT_PGO));
            }
            action(logs, "Exportar diagnóstico gráfico", () -> {
                if (!new java.io.File(getFilesDir(), PortLog.GRAPHICS_CAPTURE_FILE).isFile()) {
                    notice("Quadro", "Abra o menu em jogo e use Diagnóstico gráfico quando o defeito estiver visível.");
                    return;
                }
                startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT)
                        .addCategory(Intent.CATEGORY_OPENABLE).setType("application/zip")
                        .putExtra(Intent.EXTRA_TITLE, "driveclub-diagnostico-grafico.zip"), EXPORT_GRAPHICS);
            });
            updateActions();
        } else {
            Uri base = library.folder(GameLibrary.BASE);
            if (base != null) {
                LinearLayout launch = card("Jogar");
                String version = LocalGame.versionLabel(ebootBuild);
                if (!version.isEmpty())
                    launch.addView(text("Driveclub " + version + " · confirmado no eboot.bin", 14, MUTED, false));
                play = action(launch, "Iniciar Driveclub", this::startGame);
                preparation = text(localStatus, 14, MUTED, false);
                launch.addView(preparation);
            }
            LinearLayout game = card("Jogo base");
            if (base != null) game.addView(text(packageLocation(base), 14, MUTED, false));
            sourceActions.add(action(game, base == null ? "Escolher pasta do jogo" : "Trocar pasta do jogo",
                    () -> pickGameFolder(BASE)));
            installButton = action(game, "Instalar jogo base por PKG", this::chooseBaseInstallFolder);

            if (hasBaseArchives && (!LocalGame.isVersion128(ebootBuild) || library.folder(GameLibrary.UPDATE) != null)) {
                LinearLayout updates = card("Atualização");
                if (!LocalGame.isVersion128(ebootBuild)) {
                    updates.addView(text("O Driveclub exige a versão 1.28. O PKG será aplicado na pasta do jogo.",
                            14, MUTED, false));
                    updateButton = action(updates, "Atualizar jogo por PKG", () -> pickPackage(UPDATE_PKG));
                    sourceActions.add(action(updates, "Usar pasta de atualização existente", () -> pickGameFolder(UPDATE)));
                }
                if (library.folder(GameLibrary.UPDATE) != null)
                    sourceActions.add(action(updates, "Usar executável da pasta do jogo", () -> {
                        try { library.clearUpdate(); prepareLocal(true); }
                        catch (IOException e) { notice("Pasta", e.getMessage()); }
                    }));
            }
            LinearLayout packages = game;
            if (packageBusy || !packageStatus.isEmpty()) {
                packages = card("Instalação");
                installText = text(packageStatus, 14, MUTED, false);
                packages.addView(installText);
            }
            if (library.canRestorePrevious())
                sourceActions.add(action(packages, "Restaurar seleção anterior", () -> {
                    try { library.restorePrevious(); prepared = null; body(); prepareLocal(false); }
                    catch (IOException e) { notice("PKG", e.getMessage()); }
                }));
            if (pkg.active() || (packageBusy && pendingPackagePlan == null)) {
                installProgress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
                installProgress.setMax(1000);
                installProgress.setProgress(packageProgress);
                packages.addView(installProgress, -1, dp(16));
                if (pkg.active()) cancelInstallButton = action(packages, pkg.cancelling() ? "Cancelando…" : "Cancelar instalação", () -> {
                    pkg.cancel();
                    packageStatus = "Cancelando a instalação…";
                    updatePackageProgress();
                });
            }
            if (base != null) rebuild = action(game, "Preparar novamente", () -> prepareLocal(true));
            updateActions();
        }
    }

    private void prepareLocal(boolean refresh) {
        if (!nativeReady || library.folder(GameLibrary.BASE) == null || packageBusy || preparing) return;
        PerformanceSettings options = PerformanceSettings.read(this);
        prepared = null;
        preparedSettings = null;
        ebootBuild = null;
        hasBaseArchives = false;
        preparing = true;
        setPreparation("Verificando a versão no eboot.bin…");
        body();
        worker.execute(() -> {
            try {
                library.recoverMergedUpdate(log);
                Uri base = library.folder(GameLibrary.BASE), update = library.effectiveUpdate();
                try (RuntimeFiles files = new RuntimeFiles(this, base, base)) {
                    if (!files.hasFile("game000.dat"))
                        throw new IOException("A pasta selecionada não contém game000.dat.");
                }
                String build = "";
                try (RuntimeFiles files = new RuntimeFiles(this, update, update)) {
                    build = LocalGame.readEbootBuild(files);
                    log.write("Executável", build == null || build.isEmpty() ? "Build ausente no eboot.bin" : build);
                } catch (IOException | RuntimeException invalid) {
                    log.write("Executável", "Falha ao identificar eboot.bin: " + invalid.getMessage());
                }
                if (!LocalGame.isVersion128(build)) {
                    String detected = build;
                    runOnUiThread(() -> {
                        if (isDestroyed() || !library.matches(base, update)) return;
                        hasBaseArchives = true;
                        ebootBuild = detected;
                        preparing = false;
                        setPreparation(detected == null || detected.isEmpty()
                                ? "Não foi possível confirmar a versão no eboot.bin."
                                : "Atualize para a versão 1.28 para jogar.");
                        body();
                    });
                    return;
                }
                String detected = build;
                runOnUiThread(() -> {
                    if (isDestroyed() || !library.matches(base, update)) return;
                    ebootBuild = detected;
                    hasBaseArchives = true;
                    body();
                });
                java.nio.file.Path ready = LocalGame.prepare(getApplicationContext(), library, base, update, refresh, options, log,
                        (stage, message) -> {
                            String[] steps = {"Verificando as pastas…", "Lendo os módulos…", "Convertendo o executável…",
                                    "Vinculando os módulos…", "Preparando o conteúdo…", "Aplicando os patches…", "Preparação concluída."};
                            String status = stage >= 0 && stage < steps.length ? steps[stage] : message;
                            log.write("Preparação local", status);
                            runOnUiThread(() -> {
                                if (!isDestroyed() && library.matches(base, update)) setPreparation(status);
                            });
                        });
                runOnUiThread(() -> {
                    if (!isDestroyed() && library.matches(base, update)) {
                        preparing = false;
                        if (!options.samePatches(PerformanceSettings.read(this))) {
                            setPreparation("As opções mudaram. Atualizando a preparação local…");
                            prepareLocal(false);
                            return;
                        }
                        prepared = ready;
                        preparedSettings = ready == null ? null : options;
                        setPreparation(ready == null ? "Selecione novamente as pastas do jogo." :
                                BuildConfig.GAME_RUNTIME ? (hostPageSize == 4096 ?
                                        "Pronto para iniciar. Os arquivos foram preparados neste aparelho." :
                                        "Preparação concluída. O renderizador ainda não suporta o tamanho de página deste aparelho.") :
                                "Preparação concluída. Esta compilação de teste não contém o runtime ARM64.");
                        body();
                    }
                });
            } catch (IOException | RuntimeException e) {
                String message = e.getMessage();
                log.write("Preparação local", message == null ? e.getClass().getSimpleName() : message);
                runOnUiThread(() -> {
                    if (!isDestroyed()) {
                        preparing = false;
                        setPreparation("Não foi possível preparar: " + (message == null ? "consulte os logs." : message));
                        body();
                    }
                });
            }
        });
    }

    private void setPreparation(String text) {
        localStatus = text;
        if (preparation != null) preparation.setText(text);
        updateActions();
    }

    private void updateActions() {
        enabled(play, nativeReady && BuildConfig.GAME_RUNTIME && hostPageSize == 4096 && prepared != null && !preparing && !packageBusy && !driverBusy);
        enabled(rebuild, nativeReady && !preparing && !packageBusy && !driverBusy && library.folder(GameLibrary.BASE) != null);
        enabled(installButton, !packageBusy && !preparing && !driverBusy);
        enabled(updateButton, !packageBusy && !preparing && !driverBusy);
        for (Button button : sourceActions) enabled(button, !packageBusy && !preparing && !driverBusy);
        enabled(cancelInstallButton, packageBusy && pkg.active() && !pkg.cancelling());
    }

    private void enabled(Button button, boolean value) {
        if (button != null) { button.setEnabled(value); button.setAlpha(value ? 1f : .4f); }
    }

    private void startGame() {
        if (prepared == null || preparing || packageBusy || driverBusy || !BuildConfig.GAME_RUNTIME) return;
        if (preparedSettings == null || !preparedSettings.samePatches(PerformanceSettings.read(this))) {
            prepareLocal(false);
            return;
        }
        try {
            if (!preparedSettings.samePatches(PerformanceSettings.readPrepared(prepared)))
                throw new IOException("As opções da preparação mudaram. Prepare o jogo novamente.");
        } catch (IOException error) {
            prepared = null; preparedSettings = null;
            notice("Desempenho", error.getMessage());
            prepareLocal(false);
            return;
        }
        log.write("Execução", BuildConfig.CPU_AOT ? "Iniciando Driveclub com ARM64 AOT local"
                : "Iniciando Driveclub com Bionic e FEX no processo do jogo");
        gameLaunched = true;
        startActivity(new Intent(this, GameActivity.class).putExtra("prepared", prepared.toString())
                .putExtra("base", library.folder(GameLibrary.BASE).toString())
                .putExtra("update", library.effectiveUpdate().toString())
                .putExtra("performance", preparedSettings.preparationKey())
                .putExtra(GameLanguage.INTENT_KEY, GameLanguage.preference(this)));
    }

    private void showFirstRun() {
        if (isFinishing() || isDestroyed() || packageBusy || library.folder(GameLibrary.BASE) != null
                || getPreferences(MODE_PRIVATE).getBoolean("first-run-shown", false)) return;
        getPreferences(MODE_PRIVATE).edit().putBoolean("first-run-shown", true).apply();
        LinearLayout choices = column();
        inset(choices, 22, 8);
        choices.addView(text("Escolha uma pasta vazia para instalar o PKG ou selecione o jogo já extraído.",
                15, WHITE, false));
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle("Adicionar Driveclub")
                .setView(choices).setNegativeButton("Depois", null).create();
        action(choices, "Instalar jogo base por PKG", () -> {
            dialog.dismiss();
            chooseBaseInstallFolder();
        });
        action(choices, "Escolher pasta do jogo", () -> {
            dialog.dismiss();
            pickGameFolder(BASE);
        });
        dialog.show();
    }

    private void chooseBaseInstallFolder() { pickGameFolder(PKG_BASE_FOLDER); }

    private void pickGameFolder(int request) {
        if (preparing || packageBusy || driverBusy) return;
        int access = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION;
        if (request != UPDATE) access |= Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(access), request);
    }

    private void pickPackage(int request) {
        if (packageBusy || preparing || driverBusy) return;
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("*/*").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), request);
    }

    private void queryGraphics() {
        if (!nativeReady) {
            selectedDriverName = DriverManager.label(this, DriverManager.selected(this));
            gpu = "Biblioteca nativa indisponível. Consulte os logs.";
            if (system) body();
            return;
        }
        final long query = ++graphicsQuery;
        final String choice = DriverManager.selected(this);
        gpu = "Consultando o driver…";
        worker.execute(() -> {
            String result;
            String label = DriverManager.label(this, choice);
            try {
                DriverManager.configure(this, log, choice);
                log.write("Vulkan", "Consultando dispositivos com " + label);
                result = probeGraphics();
            } catch (IOException | RuntimeException | LinkageError e) {
                result = "Não foi possível iniciar o driver selecionado: " + e.getMessage();
            }
            log.write("Vulkan", label + ": " + result);
            String value = result;
            runOnUiThread(() -> {
                if (query != graphicsQuery || isDestroyed()) return;
                selectedDriverName = label;
                gpu = value;
                if (system) body();
            });
        });
    }

    private void chooseDriver() {
        driverTask("Consultando os drivers instalados…", () -> DriverManager.list(this), drivers -> {
            String selected = DriverManager.selected(this);
            String[] labels = new String[drivers.size()];
            for (int i = 0; i < drivers.size(); ++i) {
                DriverManager.Driver driver = drivers.get(i);
                labels[i] = driver.name
                        + (driver.imported && driver.version != null && !driver.version.isEmpty() ? "\n" + driver.version : "")
                        + (driver.id.equals(selected) ? " · selecionado" : "")
                        + (driver.available ? "" : " · indisponível");
            }
            new AlertDialog.Builder(this).setTitle("Drivers Vulkan")
                    .setItems(labels, (dialog, index) -> showDriver(drivers.get(index), false))
                    .setPositiveButton("Adicionar (.zip)", (dialog, which) -> addDriver())
                    .setNegativeButton("Fechar", null).show();
        });
    }

    private void browseTurnip() {
        driverTask("Consultando as releases do StevenMXZ…", TurnipCatalog::list, releases -> {
            CharSequence[] choices = new CharSequence[releases.size()];
            for (int i = 0; i < choices.length; ++i) choices[i] = releases.get(i).label();
            new AlertDialog.Builder(this).setTitle("Turnip · StevenMXZ")
                    .setItems(choices, (dialog, index) -> {
                        TurnipCatalog.Asset asset = releases.get(index);
                        driverTask("Baixando " + asset.name + "…",
                                () -> TurnipCatalog.install(this, asset, log), driver -> showDriver(driver, true));
                    }).setNegativeButton("Fechar", null).show();
        });
    }

    private void addDriver() {
        if (driverBusy || preparing || packageBusy) return;
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), IMPORT_DRIVER);
        } catch (RuntimeException error) {
            String message = "Não foi possível abrir o seletor de arquivos: " + error.getMessage();
            log.write("Driver", message);
            showDriverError(message);
        }
    }

    private void importDriver(Uri uri) {
        driverTask("Importando e verificando o pacote do driver…",
                () -> DriverManager.importDriver(this, uri, log), driver -> showDriver(driver, true));
    }

    private void showDriver(DriverManager.Driver driver, boolean importedNow) {
        StringBuilder description = new StringBuilder(driver.name);
        if (driver.version != null && !driver.version.isEmpty()) description.append("\nVersão: ").append(driver.version);
        if (driver.author != null && !driver.author.isEmpty()) description.append("\nAutor: ").append(driver.author);
        if (driver.description != null && !driver.description.isEmpty()) description.append("\n\n").append(driver.description);
        if (!driver.available) description.append("\n\n").append(driver.unavailableReason);
        else description.append(importedNow ? "\n\nDriver adicionado. Selecione Usar driver para ativá-lo."
                : "\n\nA seleção será usada na próxima abertura do jogo.");
        AlertDialog.Builder dialog = new AlertDialog.Builder(this)
                .setTitle(importedNow ? "Driver adicionado" : "Driver Vulkan")
                .setMessage(description.toString()).setNegativeButton("Fechar", null);
        if (driver.available) dialog.setPositiveButton("Usar driver", (value, which) ->
                driverTask("Validando o driver neste aparelho…", () -> {
                    DriverManager.activate(this, driver.id, log);
                    return driver;
                }, activated -> {
                    selectedDriverName = activated.name;
                    queryGraphics();
                    if (system) body();
                    Toast.makeText(this, "Driver selecionado: " + activated.name, Toast.LENGTH_LONG).show();
                }));
        if (driver.imported) dialog.setNeutralButton("Remover", (value, which) ->
                new AlertDialog.Builder(this).setTitle("Remover driver?")
                        .setMessage("Remover " + driver.name + " do aplicativo? Se estiver selecionado, o driver padrão será restaurado.")
                        .setNegativeButton("Cancelar", null).setPositiveButton("Remover", (confirm, button) ->
                                driverTask("Removendo o driver…", () -> {
                                    DriverManager.remove(this, driver.id, log);
                                    return driver.name;
                                }, name -> {
                                    queryGraphics();
                                    if (system) body();
                                    Toast.makeText(this, "Driver removido: " + name, Toast.LENGTH_LONG).show();
                                })).show());
        dialog.show();
    }

    private interface DriverWork<T> { T run() throws IOException; }

    /** All ZIP reads, hashes and native driver validation stay off the UI thread. */
    private <T> void driverTask(String status, DriverWork<T> task, java.util.function.Consumer<T> completed) {
        // A document picker can return after Android recreates this activity.
        // Queue its result behind local preparation instead of dropping the URI.
        if (driverBusy || packageBusy || isFinishing() || isDestroyed()) return;
        driverBusy = true;
        driverStatus = status;
        if (system) body(); else updateActions();
        worker.execute(() -> {
            T result = null;
            String failure = null;
            try { result = task.run(); }
            catch (IOException | RuntimeException | LinkageError error) {
                failure = error.getMessage() == null ? "Não foi possível concluir a operação do driver." : error.getMessage();
                log.write("Driver", failure);
            }
            T value = result;
            String message = failure;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                driverBusy = false;
                driverStatus = null;
                if (system) body(); else updateActions();
                if (message == null) completed.accept(value);
                else showDriverError(message);
            });
        });
    }

    /** Android truncates long toast messages; keep the complete import/probe failure readable. */
    private void showDriverError(String message) {
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle("Não foi possível usar o driver")
                .setMessage(message)
                .setPositiveButton("Fechar", null)
                .setNeutralButton("Copiar erro", null)
                .create();
        dialog.setOnShowListener(ignored -> {
            TextView details = dialog.findViewById(android.R.id.message);
            if (details != null) details.setTextIsSelectable(true);
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(view -> {
                android.content.ClipboardManager clipboard = getSystemService(android.content.ClipboardManager.class);
                if (clipboard != null) clipboard.setPrimaryClip(android.content.ClipData.newPlainText("Erro do driver", message));
            });
        });
        dialog.show();
    }

    private void chooseGameLanguage() {
        Uri base = library.folder(GameLibrary.BASE);
        if (base == null) {
            GameLanguage.show(this, null, this::body);
            return;
        }
        Uri update = library.effectiveUpdate();
        worker.execute(() -> {
            java.util.List<Integer> options = null;
            try (RuntimeFiles content = new RuntimeFiles(this, base, update)) {
                options = GameLanguage.installed(content);
            } catch (IOException | RuntimeException e) {
                log.write("Idioma", "Lista da instalação indisponível: " + e.getMessage());
            }
            java.util.List<Integer> installed = options;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed() || !system || !library.matches(base, update)) return;
                if (installed == null)
                    Toast.makeText(this, "Os idiomas serão conferidos na próxima abertura.", Toast.LENGTH_LONG).show();
                GameLanguage.show(this, installed, this::body);
            });
        });
    }

    private void choosePerformance(boolean patches) {
        if (preparing || packageBusy) return;
        PerformanceSettings current = PerformanceSettings.read(this);
        PerformanceSettingsDialog.create(this, current, selected -> {
            if (preparing || packageBusy) { notice("Desempenho", "Aguarde a operação atual terminar."); return; }
            if (current.samePatches(selected)) { body(); return; }
            try {
                selected.save(this);
                log.write("Desempenho", "Opções selecionadas: " + selected.summary());
                prepared = null; preparedSettings = null;
                setPreparation("Aplicando as opções de desempenho na preparação local…");
                body();
                prepareLocal(false);
            } catch (IOException error) { notice("Desempenho", error.getMessage()); }
        }, patches).show();
    }

    private void inspectPackage(Uri uri, boolean update) {
        if (packageBusy || preparing) return;
        inspectingUpdate = update;
        packageBusy = true;
        packageProgress = 0;
        packageStatus = "Lendo os metadados do PKG…";
        log.write("PKG", "Inspecionando PKG no processo de instalação.");
        pkg.inspect(uri);
        body();
    }

    private void confirmPackage(Uri source, PkgInstaller.Plan plan) throws IOException {
        boolean update = inspectingUpdate;
        Uri target = update ? library.folder(GameLibrary.BASE) : baseInstallTarget;
        if (plan.isUpdate != update)
            throw new IOException(update ? "Selecione um PKG de atualização do Driveclub."
                    : "Selecione o PKG do jogo base. Instale atualizações na seção Atualização.");
        if (target == null)
            throw new IOException(update ? "Selecione ou instale o jogo base antes de atualizar."
                    : "Escolha a pasta de instalação do PKG.");
        if (!plan.skippedMetadata.isEmpty()) log.write("PKG", "Metadados opcionais não extraídos: " + plan.skippedMetadata);
        packageBusy = false;
        packageStatus = "";
        body();
        String destination = update ? "Atualização em " : "Instalação em ";
        new AlertDialog.Builder(this).setTitle(update ? "Atualizar Driveclub" : "Instalar jogo base")
                .setMessage(plan.title + " · " + plan.titleId + "\n"
                        + destination + packageLocation(target) + "\n"
                        + "Espaço necessário: " + Formatter.formatFileSize(this, plan.extractedBytes))
                .setNegativeButton("Cancelar", (dialog, which) -> cancelBaseDestination())
                .setOnCancelListener(dialog -> cancelBaseDestination())
                .setPositiveButton(update ? "Atualizar" : "Instalar", (dialog, which) -> {
                    if (update) chooseUpdateTarget(source, plan, target);
                    else installPackage(source, plan, target);
                }).show();
    }

    private String packageLocation(Uri target) {
        if ("file".equals(target.getScheme())) return "pasta privada da instalação antiga";
        return android.provider.DocumentsContract.getTreeDocumentId(target);
    }

    private void chooseUpdateTarget(Uri source, PkgInstaller.Plan plan, Uri base) {
        if (packageBusy || preparing) return;
        if (!base.equals(library.folder(GameLibrary.BASE))) {
            finishPackageError("A pasta do jogo mudou. Selecione o PKG de atualização novamente.");
            return;
        }
        if (library.hasWriteGrant(base)) {
            installPackage(source, plan, base);
            return;
        }
        pendingPackage = source;
        pendingPackagePlan = plan;
        pendingPackageBase = base;
        packageBusy = true;
        packageStatus = "Autorize a gravação na pasta do jogo.";
        Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                        | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        pick.putExtra(android.provider.DocumentsContract.EXTRA_INITIAL_URI, base);
        body();
        try { startActivityForResult(pick, PKG_WRITE_ACCESS); }
        catch (RuntimeException failure) {
            pendingPackage = pendingPackageBase = null;
            pendingPackagePlan = null;
            finishPackageError(failure.getMessage());
        }
    }

    private void installPackage(Uri source, PkgInstaller.Plan plan, Uri target) {
        packageBusy = true;
        packageProgress = 0;
        packageStatus = "Instalando em " + packageLocation(target) + "…";
        log.write("PKG", "Instalando " + plan.titleId + " " + plan.version + (plan.isUpdate ? " (atualização)" : " (base)")
                + " em " + packageLocation(target) + ". Saída prevista: " + plan.extractedBytes + " bytes.");
        pkg.install(source, plan, target);
        body();
    }

    private void onPackageEvent(Uri source, boolean installing, int type, Bundle data) {
        String message = data.getString(PkgInstallService.TEXT);
        try {
            switch (type) {
                case PkgInstallService.PLAN:
                    confirmPackage(source, PkgInstaller.response(message));
                    break;
                case PkgInstallService.PROGRESS:
                    long done = data.getLong(PkgInstallService.DONE_BYTES), total = data.getLong(PkgInstallService.TOTAL);
                    packageProgress = total > 0 ? (int) Math.min(1000, (double) done * 1000 / total) : 0;
                    if (!pkg.cancelling()) packageStatus = Formatter.formatFileSize(this, done)
                            + (total > 0 ? " / " + Formatter.formatFileSize(this, total) : "") + "\n" + message;
                    updatePackageProgress();
                    break;
                case PkgInstallService.DONE:
                    PkgInstaller.Plan installed = PkgInstaller.response(message);
                    log.write("PKG", "Extração concluída: " + installed.titleId + " · " + installed.version
                            + " · " + installed.extractedBytes + " bytes.");
                    recoverPackage(null, true);
                    break;
                case PkgInstallService.FAILED:
                    log.write("PKG", message);
                    if (installing) recoverPackage(message, false);
                    else {
                        worker.execute(() -> log.recordExits(this));
                        finishPackageError(message);
                    }
                    break;
                default:
                    finishPackageError("Resposta inesperada do instalador.");
            }
        } catch (IOException | RuntimeException failure) {
            finishPackageError(failure.getMessage());
        }
    }

    private void recoverPackage(String error, boolean completed) {
        packageBusy = true;
        if (error != null || completed) {
            packageStatus = completed ? "Ativando os arquivos instalados…" : "Conferindo a instalação interrompida…";
            body();
        }
        worker.execute(() -> {
            try {
                if (error != null) log.recordExits(this);
                boolean activated = library.recoverMergedUpdate(log);
                runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    packageBusy = false;
                    if (activated) {
                        baseInstallTarget = null;
                        packageProgress = 1000;
                        packageStatus = "Instalação concluída em " + packageLocation(library.folder(GameLibrary.BASE)) + ".";
                        log.write("PKG", packageStatus);
                        prepared = null;
                    } else if (error != null || completed) {
                        finishPackageError(error != null ? error : "Não foi possível ativar o PKG instalado.");
                    }
                    body();
                    prepareLocal(activated);
                    showFirstRun();
                });
            } catch (IOException | RuntimeException failure) {
                runOnUiThread(() -> {
                    if (!isDestroyed()) finishPackageError((error == null ? "" : error + "\n") + failure.getMessage());
                });
            }
        });
    }

    private void finishPackageError(String error) {
        String message = error == null ? "Não foi possível concluir a instalação." : error;
        log.write("PKG", message);
        cancelBaseDestination();
        packageBusy = false;
        packageStatus = message;
        body();
        Toast.makeText(this, message, Toast.LENGTH_LONG).show();
    }

    private void updatePackageProgress() {
        if (installText != null) installText.setText(packageStatus);
        if (installProgress != null) installProgress.setProgress(packageProgress);
        if (cancelInstallButton != null && pkg.cancelling()) cancelInstallButton.setText("Cancelando…");
        updateActions();
    }

    private void notice(String tag, String message) {
        String text = message == null ? "Não foi possível concluir a operação." : message;
        log.write(tag, text);
        Toast.makeText(this, text, Toast.LENGTH_LONG).show();
    }

    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        if (pad == null || !event.isFromSource(InputDevice.SOURCE_JOYSTICK)
                || event.getAction() != MotionEvent.ACTION_MOVE) return super.onGenericMotionEvent(event);
        float steer = event.getAxisValue(MotionEvent.AXIS_X);
        float gas = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
        float brake = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
        controller = String.format(Locale.getDefault(), "Direção %+.0f%%   ·   R2 %.0f%%   ·   L2 %.0f%%",
                steer * 100, gas * 100, brake * 100);
        pad.setText(controller);
        return true;
    }

    private void cancelBaseDestination() {
        Uri cancelled = baseInstallTarget;
        baseInstallTarget = null;
        library.releaseUnusedGrant(cancelled);
    }

    private Uri persistInstallFolder(Intent data) throws IOException {
        Uri target = data.getData();
        if (target == null || !android.provider.DocumentsContract.isTreeUri(target))
            throw new IOException("Escolha uma pasta no seletor do Android.");
        int grants = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
        if ((data.getFlags() & grants) != grants)
            throw new IOException("O Android não autorizou leitura e gravação na pasta selecionada.");
        getContentResolver().takePersistableUriPermission(target, grants);
        return target;
    }

    @Override protected void onActivityResult(int request, int code, Intent data) {
        super.onActivityResult(request, code, data);
        if (request == PKG_WRITE_ACCESS) {
            Uri source = pendingPackage, base = pendingPackageBase;
            PkgInstaller.Plan plan = pendingPackagePlan;
            pendingPackage = pendingPackageBase = null;
            pendingPackagePlan = null;
            packageBusy = false;
            if (code != RESULT_OK || data == null || data.getData() == null || plan == null) {
                packageStatus = "Seleção da pasta cancelada.";
                body();
                return;
            }
            try {
                Uri target = data.getData();
                if (!target.equals(base) || !target.equals(library.folder(GameLibrary.BASE)))
                    throw new IOException("Selecione a pasta ativa do jogo para aplicar a atualização.");
                persistInstallFolder(data);
                installPackage(source, plan, target);
            } catch (IOException | RuntimeException error) { finishPackageError(error.getMessage()); }
            return;
        }
        if (code != RESULT_OK || data == null || data.getData() == null) {
            if (request == INSTALL_PKG) cancelBaseDestination();
            return;
        }
        Uri uri = data.getData();
        if (request == EXPORT_LOG) {
            worker.execute(() -> exportLog(uri));
        } else if (request == EXPORT_PGO && BuildConfig.PGO_CAPTURE) {
            worker.execute(() -> exportPgo(uri));
        } else if (request == EXPORT_GRAPHICS) {
            worker.execute(() -> exportGraphicsCapture(uri));
        } else if (request == BASE || request == UPDATE) {
            try {
                library.select(request == BASE ? GameLibrary.BASE : GameLibrary.UPDATE, uri, data.getFlags());
                prepareLocal(true);
            }
            catch (IOException | SecurityException e) { notice("Pasta", "Falha ao selecionar a pasta: " + e.getMessage()); }
            body();
        } else if (request == PKG_BASE_FOLDER) {
            try {
                baseInstallTarget = persistInstallFolder(data);
                pickPackage(INSTALL_PKG);
            } catch (IOException | RuntimeException error) {
                finishPackageError(error.getMessage());
            }
        } else if (request == INSTALL_PKG || request == UPDATE_PKG) {
            inspectPackage(uri, request == UPDATE_PKG);
        } else if (request == IMPORT_DRIVER) {
            importDriver(uri);
        } else if (request == SFO) worker.execute(() -> {
            String status;
            try { status = library.inspectFile(uri); }
            catch (IOException | RuntimeException e) { status = "Falha ao ler o SFO (limite de 64 KiB)."; }
            log.write("SFO", status);
            String result = status;
            runOnUiThread(() -> {
                if (!isFinishing() && !isDestroyed()) new AlertDialog.Builder(this).setTitle("param.sfo")
                        .setMessage(result).setPositiveButton("Fechar", null).show();
            });
        });
    }

    private void showLog() {
        worker.execute(() -> {
            String message;
            try {
                String history = new String(log.snapshot(), java.nio.charset.StandardCharsets.UTF_8);
                int cut = history.length() - 12000;
                message = cut > 0 ? history.substring(history.indexOf('\n', cut) + 1) : history;
            } catch (IOException e) { message = "Falha ao ler os logs."; }
            String visible = message;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                new AlertDialog.Builder(this).setTitle("Logs recentes").setMessage(visible)
                        .setPositiveButton("Fechar", null).show();
            });
        });
    }

    private void exportLog(Uri uri) {
        String result;
        try {
            byte[] data = log.snapshot();
            try (java.io.OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
                if (out == null) throw new IOException();
                out.write(data);
            }
            result = "Logs exportados.";
        } catch (IOException | RuntimeException e) {
            result = "Falha ao exportar os logs (" + e.getClass().getSimpleName() + ").";
        }
        log.write("Exportação", result);
        String notice = result;
        runOnUiThread(() -> Toast.makeText(this, notice, Toast.LENGTH_LONG).show());
    }

    private void exportPgo(Uri uri) {
        String message;
        java.io.File[] profiles = new java.io.File(getFilesDir(), "pgo")
                .listFiles(file -> file.isFile() && file.length() > 0 && file.getName().endsWith(".profraw"));
        try {
            if (profiles == null || profiles.length == 0) throw new IOException("Perfil vazio");
            try (java.io.OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
                if (out == null) throw new IOException("Destino indisponível");
                try (java.util.zip.ZipOutputStream zip = new java.util.zip.ZipOutputStream(out)) {
                    for (java.io.File profile : profiles) {
                        zip.putNextEntry(new java.util.zip.ZipEntry(profile.getName()));
                        java.nio.file.Files.copy(profile.toPath(), zip);
                        zip.closeEntry();
                    }
                }
            }
            message = "Perfil PGO exportado.";
        } catch (IOException | RuntimeException e) {
            message = "Perfil PGO indisponível. Jogue uma corrida e volte à garagem.";
        }
        log.write("PGO", message);
        final String result = message;
        runOnUiThread(() -> Toast.makeText(this, result, Toast.LENGTH_LONG).show());
    }

    private void exportGraphicsCapture(Uri uri) {
        String message;
        java.io.File source = new java.io.File(getFilesDir(), PortLog.GRAPHICS_CAPTURE_FILE);
        try (java.util.zip.ZipFile capture = new java.util.zip.ZipFile(source);
             java.io.OutputStream stream = getContentResolver().openOutputStream(uri, "wt")) {
            if (stream == null) throw new IOException("Destino indisponível");
            try (java.util.zip.ZipOutputStream archive = new java.util.zip.ZipOutputStream(stream)) {
                java.util.Enumeration<? extends java.util.zip.ZipEntry> entries = capture.entries();
                while (entries.hasMoreElements()) {
                    java.util.zip.ZipEntry entry = entries.nextElement();
                    archive.putNextEntry(new java.util.zip.ZipEntry(entry.getName()));
                    try (java.io.InputStream image = capture.getInputStream(entry)) {
                        image.transferTo(archive);
                    }
                    archive.closeEntry();
                }
                archive.putNextEntry(new java.util.zip.ZipEntry("driveclub-diagnostico.txt"));
                archive.write(log.snapshot());
                archive.closeEntry();
            }
            message = "Diagnóstico gráfico exportado.";
        } catch (IOException | RuntimeException e) {
            message = "Falha ao exportar o diagnóstico gráfico (" + e.getClass().getSimpleName() + ").";
        }
        log.write("Exportação", message);
        String notice = message;
        runOnUiThread(() -> Toast.makeText(this, notice, Toast.LENGTH_LONG).show());
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putBoolean("system", system);
        state.putBoolean("inspecting-update", inspectingUpdate);
        if (baseInstallTarget != null) state.putString("base-install-target", baseInstallTarget.toString());
        if (pendingPackagePlan != null) {
            state.putString("pkg-plan", pendingPackagePlan.encoded);
            state.putString("pkg-source", pendingPackage.toString());
            if (pendingPackageBase != null) state.putString("pkg-base", pendingPackageBase.toString());
        }
    }

    @Override protected void onResume() {
        super.onResume();
        if (gameLaunched) {
            gameLaunched = false;
            worker.execute(() -> log.recordExits(this));
            if (system) body(); // HUD preference is re-read from the runtime process's AtomicFile.
        }
    }

    @Override protected void onStart() {
        super.onStart();
        pkg.observe(pkgEvents);
    }

    @Override protected void onStop() {
        pkg.remove(pkgEvents);
        super.onStop();
    }

    @Override protected void onDestroy() {
        worker.shutdownNow();
        super.onDestroy();
    }
}
