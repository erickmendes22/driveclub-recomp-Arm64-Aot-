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
            PKG_BASE_FOLDER = 10, UPDATE_PKG = 11, EXPORT_SAVES = 12, IMPORT_SAVES = 13;
    private static final int BG = 0xff101116, PANEL = 0xff202128, RED = 0xffff394e,
            WHITE = 0xfffafafa, MUTED = 0xffc0c1ca;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private GameLibrary library;
    private String localStatus;
    private String executableVersion;
    private boolean directLaunchPending;
    private static final String DIRECT_LAUNCH = "direct-launch";
    private java.nio.file.Path prepared;
    private PerformanceSettings preparedSettings;
    private boolean preparing;
    private boolean gameLaunched;
    private boolean saveBusy;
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
    private String selectedDriverName;
    private TextView preparation;
    private PortLog log;
    private LinearLayout page, tabs, content;
    private TextView pad;
    private boolean system, about;
    private String gpu;
    private String controller;

    @Override protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(AppLanguage.wrap(base));
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        controller = getString(R.string.test_controller_hint);
        gpu = getString(R.string.checking_driver);
        selectedDriverName = getString(R.string.loading);
        localStatus = getString(R.string.add_game_hint);
        log = new PortLog(this);
        log.session(this);
        log.write("JNI", "Carregando biblioteca nativa");
        try {
            System.loadLibrary("driveclub_android");
            nativeReady = true;
        } catch (LinkageError e) {
            log.write("JNI", e.toString());
            localStatus = getString(R.string.native_load_failure);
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
        if (pkg.active()) packageStatus = pkg.installing() ? getString(R.string.installing_pkg) : getString(R.string.reading_pkg);
        hostPageSize = android.system.Os.sysconf(android.system.OsConstants._SC_PAGESIZE);
        log.write("Memória", "Página do sistema: " + hostPageSize + " bytes");
        system = state != null && state.getBoolean("system");
        about = state != null && state.getBoolean("about");
        directLaunchPending = state == null ? directLaunchEnabled() : state.getBoolean(DIRECT_LAUNCH);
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
        logo.setContentDescription("Daedalus Driveclub");
        logo.setScaleType(ImageView.ScaleType.FIT_START);
        inset(logo, 20, 14);
        page.addView(logo, -1, dp(51));
        TextView brand = text("DAEDALUS  /  EMULATOR", 12, WHITE, true);
        brand.setLetterSpacing(.12f);
        brand.setPadding(dp(20), 0, dp(20), dp(9));
        page.addView(brand, -1, -2);

        FrameLayout hero = new FrameLayout(this);
        ImageView photo = new ImageView(this);
        photo.setImageResource(R.drawable.garage_cover);
        photo.setScaleType(ImageView.ScaleType.CENTER_CROP);
        hero.addView(photo, -1, -1);
        View shade = new View(this);
        shade.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[]{0x00000000, 0x30000000, 0xe8101116}));
        hero.addView(shade, -1, -1);
        TextView title = text(getString(R.string.garage), 44, WHITE, true);
        inset(title, 20, 8);
        hero.addView(title, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM));
        page.addView(hero, -1, dp(getResources().getConfiguration().screenHeightDp < 500 ? 118 : 178));
        TextView version = text(BuildConfig.VERSION_NAME + " (" + BuildConfig.VERSION_CODE + ")", 12, MUTED, false);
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

    private void tab(String label, int target) {
        LinearLayout container = column();
        boolean selected = target == (about ? 2 : system ? 1 : 0);
        TextView button = text(label, 16, selected ? WHITE : MUTED, true);
        button.setGravity(Gravity.CENTER);
        container.addView(button, -1, dp(48));
        View line = new View(this);
        line.setBackgroundColor(selected ? RED : PANEL);
        container.addView(line, -1, dp(3));
        container.setSelected(selected);
        container.setFocusable(true);
        container.setContentDescription(label);
        container.setOnClickListener(v -> {
            system = target == 1;
            about = target == 2;
            if (system || about) directLaunchPending = false;
            body();
        });
        tabs.addView(container, new LinearLayout.LayoutParams(0, -2, 1));
    }

    private LinearLayout card(String title) {
        LinearLayout box = column();
        inset(box, 16, 12);
        GradientDrawable panel = new GradientDrawable();
        panel.setColor(PANEL);
        panel.setCornerRadius(dp(16));
        panel.setStroke(dp(1), 0xff30313d);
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
        button.setTextColor(WHITE);
        button.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        button.setPadding(dp(14), dp(8), dp(14), dp(8));
        button.setMinHeight(dp(48));
        button.setStateListAnimator(null);
        button.setBackground(actionBackground(0xff292b37));
        button.setOnClickListener(v -> callback.run());
        LinearLayout.LayoutParams row = new LinearLayout.LayoutParams(-1, -2);
        row.topMargin = dp(7);
        box.addView(button, row);
        return button;
    }

    private android.graphics.drawable.Drawable actionBackground(int color) {
        GradientDrawable surface = new GradientDrawable();
        surface.setColor(color);
        surface.setCornerRadius(dp(10));
        return new android.graphics.drawable.RippleDrawable(
                android.content.res.ColorStateList.valueOf(0x38ffffff), surface, null);
    }

    private Button primaryAction(LinearLayout box, String label, Runnable callback) {
        Button button = action(box, label, callback);
        button.setTypeface(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD);
        button.setBackground(actionBackground(0xffb82440));
        return button;
    }

    private String translateDriverLabel(String name) {
        return getString(R.string.system_driver).equals(name) ? getString(R.string.system_driver) : name;
    }

    static final String PROJECT_URL = "https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-";
    static final String CHANNEL_URL = "https://www.youtube.com/@daedalusemulator";

    private void openProjectLink(String url) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
        } catch (android.content.ActivityNotFoundException e) {
            // On devices without a browser, the actual URL is still selectable.
            TextView address = text(url, 14, WHITE, false);
            address.setTextIsSelectable(true);
            inset(address, 18, 12);
            new AlertDialog.Builder(this).setTitle(R.string.open_link)
                    .setView(address).setPositiveButton(R.string.close, null).show();
        }
    }

    private void aboutPage() {
        LinearLayout project = card("Daedalus Driveclub");
        project.addView(text(getString(R.string.about_version, BuildConfig.VERSION_NAME, BuildConfig.VERSION_CODE), 14, RED, true));
        project.addView(text(getString(R.string.about_description), 14, MUTED, false));
        LinearLayout credits = card(getString(R.string.credits));
        credits.addView(text("erickmendes22 — Daedalus Emulator", 16, WHITE, true));
        credits.addView(text(getString(R.string.about_android_credit), 14, MUTED, false));
        credits.addView(text("OverkillLabs3 / driveclub-recomp", 15, WHITE, true));
        credits.addView(text(getString(R.string.about_base_credit), 14, MUTED, false));
        action(credits, getString(R.string.open_upstream), () -> openProjectLink("https://github.com/OverkillLabs3/driveclub-recomp"));
        credits.addView(text(getString(R.string.about_bionic_credit), 14, MUTED, false));
        action(credits, "Bloodborne-Android", () -> openProjectLink("https://github.com/ducvd89/Bloodborne-Android"));
        credits.addView(text("shadPS4 · Qualcomm Snapdragon Game Studios", 15, WHITE, true));
        credits.addView(text(getString(R.string.about_patch_credits), 14, MUTED, false));
        LinearLayout links = card(getString(R.string.about_community));
        action(links, getString(R.string.open_channel) + " · @daedalusemulator", () -> openProjectLink(CHANNEL_URL));
        action(links, getString(R.string.open_github), () -> openProjectLink(PROJECT_URL));
        action(links, getString(R.string.open_issues), () -> openProjectLink(PROJECT_URL + "/issues"));
        LinearLayout licenses = card(getString(R.string.about_licenses));
        licenses.addView(text(getString(R.string.about_license_details), 14, MUTED, false));
        action(licenses, getString(R.string.open_license), () -> openProjectLink(PROJECT_URL + "/blob/android-balanced-perf/LICENSE"));
        action(licenses, getString(R.string.open_third_party), () -> openProjectLink(PROJECT_URL + "/blob/android-balanced-perf/packaging/release/THIRD_PARTY_NOTICES.txt"));
        action(licenses, "Snapdragon GSR 2 · BSD-3-Clause", () -> {
            try (java.io.InputStream input = getAssets().open("licenses/Snapdragon-GSR2.txt")) {
                java.io.ByteArrayOutputStream buffer = new java.io.ByteArrayOutputStream();
                byte[] block = new byte[4096]; int n;
                while ((n = input.read(block)) != -1) buffer.write(block, 0, n);
                TextView license = text(new String(buffer.toByteArray(), java.nio.charset.StandardCharsets.UTF_8), 13, WHITE, false);
                license.setTextIsSelectable(true); inset(license, 16, 10);
                ScrollView scroll = new ScrollView(this); scroll.addView(license);
                new AlertDialog.Builder(this).setTitle("Snapdragon GSR 2").setView(scroll)
                        .setPositiveButton(R.string.close, null).show();
            } catch (IOException e) { notice(getString(R.string.about_licenses), e.getMessage()); }
        });
    }

    private void body() {
        tabs.removeAllViews();
        tab(getString(R.string.library), 0);
        tab(getString(R.string.system), 1);
        tab(getString(R.string.about), 2);
        content.removeAllViews();
        pad = null;
        play = null;
        rebuild = null;
        installButton = updateButton = cancelInstallButton = null;
        installText = null;
        installProgress = null;
        sourceActions.clear();
        preparation = null;
        if (about) {
            aboutPage();
        } else if (system) {
            LinearLayout device = card(getString(R.string.device));
            device.addView(text(Build.MANUFACTURER + " " + Build.MODEL + "  ·  Android " + Build.VERSION.RELEASE, 15, MUTED, false));
            device.addView(text(getString(R.string.page_size, hostPageSize), 14, MUTED, false));
            if (hostPageSize != 4096)
                device.addView(text(getString(R.string.needs_4k), 14, RED, false));
            LinearLayout graphics = card(getString(R.string.gpu));
            graphics.addView(text(getString(R.string.selected_driver, translateDriverLabel(selectedDriverName)), 15, WHITE, true));
            graphics.addView(text(gpu, 16, WHITE, false));
            graphics.addView(text(getString(R.string.driver_next), 14, MUTED, false));
            sourceActions.add(action(graphics, getString(R.string.choose_driver), this::chooseDriver));
            sourceActions.add(action(graphics, getString(R.string.download_turnip), this::browseTurnip));
            sourceActions.add(action(graphics, getString(R.string.import_driver), this::addDriver));
            if (driverBusy) {
                graphics.addView(text(driverStatus, 14, MUTED, false));
                ProgressBar progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
                progress.setIndeterminate(true);
                graphics.addView(progress, -1, dp(12));
            }
            PerformanceSettings options = PerformanceSettings.read(this);
            PerformanceSettings.RenderOptions render = PerformanceSettings.readRenderOptions(this);
            LinearLayout performance = card(getString(R.string.graphics));
            String resolution = render.fsrScalesScene()
                    ? getString(R.string.fsr_frame_sizes, options.outputLabel())
                    : getString(R.string.frame_sizes, options.internalLabel(), options.outputLabel());
            performance.addView(text(options.frameLabel(this) + "\n" + resolution, 16, WHITE, true));
            performance.addView(text(PerformanceSettings.RenderOptions.fsrLabels(this)[render.fsrMode], 14, MUTED, false));
            Button configure = action(performance, getString(R.string.performance_options), () -> choosePerformance(false));
            configure.setContentDescription(getString(R.string.configure_graphics));
            sourceActions.add(configure);
            action(performance, getString(R.string.screen_framing), this::chooseScreenFraming);
            LinearLayout patches = card(getString(R.string.patches));
            patches.addView(text(getString(R.string.graphics_patches_info), 14, MUTED, false));
            sourceActions.add(action(patches, getString(R.string.configure_patches), () -> choosePerformance(true)));

            LinearLayout controls = card(getString(R.string.controls_hud));
            action(controls, getString(R.string.adjust_controls), () -> PlayOverlaySettings.show(this, this::body));
            action(controls, getString(R.string.test_controls), () -> startActivity(new Intent(this, ControlsPreviewActivity.class)));
            action(controls, getString(R.string.edit_wheel), () -> startActivity(
                    new Intent(this, ControlsPreviewActivity.class).putExtra("editWheel", true)));
            action(controls, getString(R.string.test_hud), () -> startActivity(
                    new Intent(this, ControlsPreviewActivity.class).putExtra("performancePreview", true)));
            pad = text(controller, 14, MUTED, false);
            controls.addView(pad);
            LinearLayout language = card(getString(R.string.languages));
            sourceActions.add(action(language, getString(R.string.app_language_choice, AppLanguage.label(this)), () -> {
                directLaunchPending = false;
                AppLanguage.show(this);
            }));
            language.addView(text(GameLanguage.label(this, GameLanguage.preference(this)), 14, MUTED, false));
            sourceActions.add(action(language, getString(R.string.choose_language), this::chooseGameLanguage));
            LinearLayout saves = card(getString(R.string.saves));
            sourceActions.add(action(saves, getString(R.string.export_saves), () -> chooseSaveBackup(false)));
            sourceActions.add(action(saves, getString(R.string.import_saves), () -> chooseSaveBackup(true)));
            LinearLayout logs = card(getString(R.string.diagnostics));
            action(logs, getString(R.string.view_logs), this::showLog);
            action(logs, getString(R.string.export_logs), () -> startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE).setType("text/plain")
                    .putExtra(Intent.EXTRA_TITLE, "driveclub-diagnostico.txt"), EXPORT_LOG));
            if (BuildConfig.PGO_CAPTURE) {
                action(logs, getString(R.string.export_pgo), () -> startActivityForResult(
                        new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                                .setType("application/zip").putExtra(Intent.EXTRA_TITLE,
                                        "driveclub-pgo-arm64.zip"), EXPORT_PGO));
            }
            action(logs, getString(R.string.export_capture), () -> {
                if (!new java.io.File(getFilesDir(), PortLog.GRAPHICS_CAPTURE_FILE).isFile()) {
                    notice("Quadro", getString(R.string.capture_instruction));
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
                LinearLayout launch = card(getString(R.string.play));
                if (executableVersion != null && !executableVersion.isEmpty())
                    launch.addView(text(getString(R.string.verified_eboot, executableVersion), 14, MUTED, false));
                play = primaryAction(launch, getString(R.string.start_game), this::startGame);
                Switch direct = new Switch(this);
                direct.setText(R.string.direct_launch);
                direct.setMinHeight(dp(48));
                direct.setChecked(directLaunchEnabled());
                direct.setOnCheckedChangeListener((button, enabled) -> {
                    directLaunchPending = false;
                    getPreferences(MODE_PRIVATE).edit().putBoolean(DIRECT_LAUNCH, enabled).apply();
                });
                launch.addView(direct);
                preparation = text(localStatus, 14, MUTED, false);
                launch.addView(preparation);
            }
            LinearLayout game = card(getString(R.string.base_game));
            if (base != null) game.addView(text(packageLocation(base), 14, MUTED, false));
            sourceActions.add(action(game, base == null ? getString(R.string.choose_game_folder) : getString(R.string.change_game_folder),
                    () -> pickGameFolder(BASE)));
            installButton = primaryAction(game, getString(R.string.install_base_pkg), this::chooseBaseInstallFolder);

            boolean needsUpdate = base != null && !preparing && prepared == null;
            if (needsUpdate || library.folder(GameLibrary.UPDATE) != null) {
                LinearLayout updates = card(getString(R.string.update));
                if (needsUpdate) {
                    if (executableVersion != null && !executableVersion.isEmpty()
                            && !LocalGame.SUPPORTED_VERSION.equals(executableVersion))
                        updates.addView(text(getString(R.string.update_required), 14, MUTED, false));
                    updateButton = primaryAction(updates, getString(R.string.update_game_pkg), () -> pickPackage(UPDATE_PKG));
                    sourceActions.add(action(updates, getString(R.string.existing_update_folder), () -> pickGameFolder(UPDATE)));
                }
                if (library.folder(GameLibrary.UPDATE) != null)
                    sourceActions.add(action(updates, getString(R.string.use_base_eboot), () -> {
                        try { library.clearUpdate(); prepareLocal(true); }
                        catch (IOException e) { notice("Pasta", e.getMessage()); }
                    }));
            }
            LinearLayout packages = game;
            if (packageBusy || !packageStatus.isEmpty()) {
                packages = card(getString(R.string.installation));
                installText = text(packageStatus, 14, MUTED, false);
                packages.addView(installText);
            }
            if (library.canRestorePrevious())
                sourceActions.add(action(packages, getString(R.string.restore_previous), () -> {
                    try { library.restorePrevious(); prepared = null; body(); prepareLocal(false); }
                    catch (IOException e) { notice("PKG", e.getMessage()); }
                }));
            if (pkg.active() || (packageBusy && pendingPackagePlan == null)) {
                installProgress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
                installProgress.setMax(1000);
                installProgress.setProgress(packageProgress);
                packages.addView(installProgress, -1, dp(16));
                if (pkg.active()) cancelInstallButton = action(packages, pkg.cancelling() ? getString(R.string.cancelling) : getString(R.string.cancel_installation), () -> {
                    pkg.cancel();
                    packageStatus = getString(R.string.cancelling_installation);
                    updatePackageProgress();
                });
            }
            if (base != null) rebuild = action(game, getString(R.string.prepare_again), () -> prepareLocal(true));
            updateActions();
        }
    }

    private void prepareLocal(boolean refresh) {
        if (!nativeReady || library.folder(GameLibrary.BASE) == null || packageBusy || preparing) return;
        PerformanceSettings options = PerformanceSettings.read(this);
        prepared = null;
        preparedSettings = null;
        executableVersion = null;
        preparing = true;
        setPreparation(getString(R.string.checking_eboot));
        body();
        worker.execute(() -> {
            try {
                library.recoverMergedUpdate(log);
                Uri base = library.folder(GameLibrary.BASE), update = library.recoverBootSource(base, log);
                java.nio.file.Path ready = LocalGame.prepare(getApplicationContext(), library, base, update, refresh, options, log,
                        (stage, message) -> {
                            if (stage == LocalGame.EXECUTABLE_BUILD) {
                                String version = LocalGame.versionLabel(message);
                                runOnUiThread(() -> {
                                    if (!isDestroyed() && library.matches(base, update)) executableVersion = version;
                                });
                                return;
                            }
                            String[] steps = {getString(R.string.checking_folders), getString(R.string.reading_modules), getString(R.string.converting_eboot),
                                    getString(R.string.linking_modules), getString(R.string.preparing_content), getString(R.string.applying_patches), getString(R.string.prepared)};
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
                            setPreparation(getString(R.string.profile_changed));
                            prepareLocal(false);
                            return;
                        }
                        prepared = ready;
                        preparedSettings = ready == null ? null : options;
                        if (ready != null) executableVersion = LocalGame.SUPPORTED_VERSION;
                        setPreparation(ready == null ? getString(R.string.reselect_folders) :
                                BuildConfig.GAME_RUNTIME ? (hostPageSize == 4096 ?
                                        getString(R.string.ready_to_start) :
                                        getString(R.string.unsupported_pages)) :
                                getString(R.string.test_build));
                        body();
                        maybeDirectLaunch();
                    }
                });
            } catch (IOException | RuntimeException e) {
                String message = e.getMessage();
                log.write("Preparação local", message == null ? e.getClass().getSimpleName() : message);
                runOnUiThread(() -> {
                    if (!isDestroyed()) {
                        preparing = false;
                        setPreparation(getString(R.string.prepare_failure, message == null ? getString(R.string.check_logs) : message));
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
        enabled(play, canLaunch());
        enabled(rebuild, nativeReady && !preparing && !packageBusy && !driverBusy && library.folder(GameLibrary.BASE) != null);
        enabled(installButton, !packageBusy && !preparing && !driverBusy);
        enabled(updateButton, !packageBusy && !preparing && !driverBusy);
        for (Button button : sourceActions) enabled(button, !packageBusy && !preparing && !driverBusy && !saveBusy);
        enabled(cancelInstallButton, packageBusy && pkg.active() && !pkg.cancelling());
    }

    private void enabled(Button button, boolean value) {
        if (button != null) { button.setEnabled(value); button.setAlpha(value ? 1f : .4f); }
    }

    private boolean canLaunch() {
        return nativeReady && BuildConfig.GAME_RUNTIME && hostPageSize == 4096
                && prepared != null && !preparing && !packageBusy && !driverBusy && !gameLaunched && !saveBusy;
    }

    private boolean directLaunchEnabled() {
        return getPreferences(MODE_PRIVATE).getBoolean(DIRECT_LAUNCH, false);
    }

    private void maybeDirectLaunch() {
        if (directLaunchPending && !system && !about && canLaunch() && hasWindowFocus()
                && !isFinishing() && !isDestroyed()) startGame();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) maybeDirectLaunch();
    }

    private void startGame() {
        if (!canLaunch()) return;
        if (preparedSettings == null || !preparedSettings.samePatches(PerformanceSettings.read(this))) {
            prepareLocal(false);
            return;
        }
        try {
            if (!preparedSettings.samePatches(PerformanceSettings.readPrepared(prepared)))
                throw new IOException("As opções da preparação mudaram. Prepare o jogo novamente.");
        } catch (IOException error) {
            prepared = null; preparedSettings = null;
            notice(getString(R.string.available_fsr_performance), error.getMessage());
            prepareLocal(false);
            return;
        }
        log.write("Execução", BuildConfig.CPU_AOT ? "Iniciando Driveclub com ARM64 AOT local"
                : "Iniciando Driveclub com Bionic e FEX no processo do jogo");
        directLaunchPending = false;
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
        choices.addView(text(getString(R.string.first_run),
                15, WHITE, false));
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle(getString(R.string.add_driveclub))
                .setView(choices).setNegativeButton(getString(R.string.later), null).create();
        action(choices, getString(R.string.install_base_pkg), () -> {
            dialog.dismiss();
            chooseBaseInstallFolder();
        });
        action(choices, getString(R.string.choose_game_folder), () -> {
            dialog.dismiss();
            pickGameFolder(BASE);
        });
        dialog.show();
    }

    private void chooseBaseInstallFolder() { pickPackage(INSTALL_PKG); }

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
            gpu = getString(R.string.native_unavailable);
            if (system) body();
            return;
        }
        final long query = ++graphicsQuery;
        final String choice = DriverManager.selected(this);
        gpu = getString(R.string.checking_driver);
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
            String[] details = new String[labels.length];
            int active = -1;
            for (int i = 0; i < drivers.size(); ++i) {
                DriverManager.Driver driver = drivers.get(i);
                labels[i] = translateDriverLabel(driver.name);
                if (driver.id.equals(selected)) active = i;
                String version = driver.version;
                if (!driver.available) details[i] = getString(R.string.driver_unavailable);
                else if (version != null && !version.isEmpty() && !version.equals(driver.name))
                    details[i] = version;
            }
            GarageChoices.show(this, getString(R.string.driver_list), labels, details, active,
                    R.string.import_driver, this::addDriver, index -> showDriver(drivers.get(index), false));
        });
    }

    private void browseTurnip() {
        driverTask("Consultando as releases do StevenMXZ…", TurnipCatalog::list, releases -> {
            String[] labels = new String[releases.size()];
            String[] details = new String[labels.length];
            for (int i = 0; i < labels.length; ++i) {
                String release = releases.get(i).label();
                int split = release.lastIndexOf(" · ");
                labels[i] = split >= 0 ? release.substring(0, split) : release;
                if (split >= 0) details[i] = release.substring(split + 3);
            }
            GarageChoices.show(this, "Turnip · StevenMXZ", labels, details, -1, 0, null, index -> {
                TurnipCatalog.Asset asset = releases.get(index);
                driverTask(getString(R.string.download_status, asset.name),
                        () -> TurnipCatalog.install(this, asset, log), driver -> showDriver(driver, true));
            });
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
                .setTitle(importedNow ? getString(R.string.driver_added) : "Driver Vulkan")
                .setMessage(description.toString()).setNegativeButton(getString(R.string.close), null);
        if (driver.available) dialog.setPositiveButton(getString(R.string.use_driver), (value, which) ->
                driverTask("Validando o driver neste aparelho…", () -> {
                    DriverManager.activate(this, driver.id, log);
                    return driver;
                }, activated -> {
                    selectedDriverName = activated.name;
                    queryGraphics();
                    if (system) body();
                    Toast.makeText(this, "Driver selecionado: " + activated.name, Toast.LENGTH_LONG).show();
                }));
        if (driver.imported) dialog.setNeutralButton(getString(R.string.remove), (value, which) ->
                new AlertDialog.Builder(this).setTitle("Remover driver?")
                        .setMessage("Remover " + driver.name + " do aplicativo? Se estiver selecionado, o driver padrão será restaurado.")
                        .setNegativeButton(getString(R.string.cancel), null).setPositiveButton(getString(R.string.remove), (confirm, button) ->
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
                maybeDirectLaunch();
            });
        });
    }

    /** Android truncates long toast messages; keep the complete import/probe failure readable. */
    private void showDriverError(String message) {
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(getString(R.string.driver_error))
                .setMessage(message)
                .setPositiveButton(getString(R.string.close), null)
                .setNeutralButton(getString(R.string.copy_error), null)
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

    private void chooseScreenFraming() {
        GarageChoices.show(this, getString(R.string.screen_framing),
                new String[]{getString(R.string.keep_aspect), getString(R.string.fill_screen)},
                new String[]{getString(R.string.keep_aspect_hint), getString(R.string.fill_screen_hint)},
                PlayOverlaySettings.isScreenFilled(this) ? 1 : 0, 0, null, selected -> {
                    try { PlayOverlaySettings.saveScreenFilled(this, selected == 1); }
                    catch (IOException error) { notice(getString(R.string.screen_framing), error.getMessage()); }
                });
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
                    Toast.makeText(this, getString(R.string.languages_next), Toast.LENGTH_LONG).show();
                GameLanguage.show(this, installed, this::body);
            });
        });
    }

    private void choosePerformance(boolean patches) {
        if (preparing || packageBusy) return;
        PerformanceSettings current = PerformanceSettings.read(this);
        PerformanceSettingsDialog.Apply apply = selected -> {
            if (preparing || packageBusy) { notice(getString(R.string.available_fsr_performance), "Aguarde a operação atual terminar."); return; }
            if (current.samePatches(selected)) { body(); return; }
            try {
                selected.save(this);
                log.write(getString(R.string.available_fsr_performance), "Opções selecionadas: " + selected.summary());
                prepared = null; preparedSettings = null;
                setPreparation(getString(R.string.preparing_performance));
                body();
                prepareLocal(false);
            } catch (IOException error) { notice(getString(R.string.available_fsr_performance), error.getMessage()); }
        };
        (patches ? PatchSettingsDialog.create(this, current, apply)
                : PerformanceSettingsDialog.create(this, current, apply)).show();
    }

    private void inspectPackage(Uri uri, boolean update) {
        if (packageBusy || preparing) return;
        inspectingUpdate = update;
        packageBusy = true;
        packageProgress = 0;
        packageStatus = getString(R.string.reading_pkg);
        log.write("PKG", "Inspecionando PKG no processo de instalação.");
        pkg.inspect(uri);
        body();
    }

    private void confirmPackage(Uri source, PkgInstaller.Plan plan) throws IOException {
        boolean update = inspectingUpdate;
        Uri target = update ? library.folder(GameLibrary.BASE) : baseInstallTarget;
        if (plan.isUpdate != update)
            throw new IOException(update ? getString(R.string.choose_patch_pkg)
                    : getString(R.string.choose_base_pkg));
        if (!update && target == null) {
            pendingPackage = source;
            pendingPackagePlan = plan;
            packageBusy = false;
            pickGameFolder(PKG_BASE_FOLDER);
            packageBusy = true;
            body();
            return;
        }
        if (target == null)
            throw new IOException(update ? getString(R.string.need_base_first)
                    : getString(R.string.choose_pkg_folder));
        if (!plan.skippedMetadata.isEmpty()) log.write("PKG", "Metadados opcionais não extraídos: " + plan.skippedMetadata);
        packageBusy = false;
        packageStatus = "";
        body();
        String destination = getString(update ? R.string.update_destination : R.string.install_destination,
                update ? packageLocation(target) : packageLocation(target) + " / " + PkgMerge.INSTALL_DIRECTORY);
        new AlertDialog.Builder(this).setTitle(update ? getString(R.string.update_driveclub) : getString(R.string.install_base))
                .setMessage(plan.title + " · " + plan.titleId + "\n"
                        + destination + "\n"
                        + getString(R.string.required_space, Formatter.formatFileSize(this, plan.extractedBytes)))
                .setNegativeButton(getString(R.string.cancel), (dialog, which) -> cancelBaseDestination())
                .setOnCancelListener(dialog -> cancelBaseDestination())
                .setPositiveButton(update ? getString(R.string.update_now) : getString(R.string.install), (dialog, which) -> {
                    if (update) chooseUpdateTarget(source, plan, target);
                    else {
                        try { installPackage(source, plan, PkgMerge.baseInstallDirectory(this, target)); }
                        catch (IOException | RuntimeException error) { finishPackageError(error.getMessage()); }
                    }
                }).show();
    }

    private String packageLocation(Uri target) {
        if (target == null) return getString(R.string.selected_folder);
        String name = "file".equals(target.getScheme()) ? target.getLastPathSegment()
                : RuntimeFiles.rootDocumentId(target);
        if (name == null || name.isEmpty()) return getString(R.string.selected_folder);
        int separator = name.lastIndexOf('/');
        if (separator < 0) separator = name.indexOf(':');
        String leaf = name.substring(separator + 1);
        return leaf.isEmpty() ? getString(R.string.selected_folder) : leaf;
    }

    private void chooseUpdateTarget(Uri source, PkgInstaller.Plan plan, Uri base) {
        if (packageBusy || preparing) return;
        if (!base.equals(library.folder(GameLibrary.BASE))) {
            finishPackageError(getString(R.string.update_folder_changed));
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
        packageStatus = getString(R.string.write_grant);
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
        packageStatus = getString(R.string.installing_in, packageLocation(target));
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
            packageStatus = completed ? getString(R.string.activate_install) : getString(R.string.check_interrupted);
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
                        packageStatus = getString(R.string.install_complete, packageLocation(library.folder(GameLibrary.BASE)));
                        log.write("PKG", packageStatus);
                        prepared = null;
                    } else if (error != null || completed) {
                        finishPackageError(error != null ? error : getString(R.string.activate_pkg_failure));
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
        String message = error == null ? getString(R.string.install_failure) : error;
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
        if (cancelInstallButton != null && pkg.cancelling()) cancelInstallButton.setText(getString(R.string.cancelling));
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
            throw new IOException(getString(R.string.folder_access_failure));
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
                packageStatus = getString(R.string.folder_cancelled);
                body();
                return;
            }
            try {
                Uri target = data.getData();
                if (!target.equals(base) || !target.equals(library.folder(GameLibrary.BASE)))
                    throw new IOException(getString(R.string.choose_active_folder));
                persistInstallFolder(data);
                installPackage(source, plan, target);
            } catch (IOException | RuntimeException error) { finishPackageError(error.getMessage()); }
            return;
        }
        if (code != RESULT_OK || data == null || data.getData() == null) {
            if (request == INSTALL_PKG) cancelBaseDestination();
            if (request == PKG_BASE_FOLDER) {
                pendingPackage = null;
                pendingPackagePlan = null;
                packageBusy = false;
                cancelBaseDestination();
                packageStatus = "";
                body();
            }
            return;
        }
        Uri uri = data.getData();
        if (request == EXPORT_SAVES) {
            transferSaves(uri, false);
        } else if (request == IMPORT_SAVES) {
            new AlertDialog.Builder(this).setTitle(R.string.import_saves)
                    .setMessage(R.string.replace_saves)
                    .setNegativeButton(R.string.cancel, null)
                    .setPositiveButton(R.string.import_saves, (dialog, which) -> transferSaves(uri, true)).show();
        } else if (request == EXPORT_LOG) {
            worker.execute(() -> exportLog(uri));
        } else if (request == EXPORT_PGO && BuildConfig.PGO_CAPTURE) {
            worker.execute(() -> exportPgo(uri));
        } else if (request == EXPORT_GRAPHICS) {
            worker.execute(() -> exportGraphicsCapture(uri));
        } else if (request == BASE || request == UPDATE) {
            try {
                library.select(request == BASE ? GameLibrary.BASE : GameLibrary.UPDATE, uri, data.getFlags());
                prepareLocal(false);
            }
            catch (IOException | SecurityException e) { notice("Pasta", "Falha ao selecionar a pasta: " + e.getMessage()); }
            body();
        } else if (request == PKG_BASE_FOLDER) {
            try {
                Uri source = pendingPackage;
                PkgInstaller.Plan plan = pendingPackagePlan;
                pendingPackage = null;
                pendingPackagePlan = null;
                if (source == null || plan == null) throw new IOException(getString(R.string.choose_base_pkg));
                baseInstallTarget = persistInstallFolder(data);
                confirmPackage(source, plan);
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
                        .setMessage(result).setPositiveButton(getString(R.string.close), null).show();
            });
        });
    }

    private void chooseSaveBackup(boolean importing) {
        if (saveBusy || gameLaunched) return;
        directLaunchPending = false;
        Intent picker = new Intent(importing ? Intent.ACTION_OPEN_DOCUMENT : Intent.ACTION_CREATE_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType(importing ? "*/*" : "application/zip");
        if (!importing) picker.putExtra(Intent.EXTRA_TITLE, "driveclub-saves.zip");
        startActivityForResult(picker, importing ? IMPORT_SAVES : EXPORT_SAVES);
    }

    private void transferSaves(Uri uri, boolean importing) {
        if (saveBusy || gameLaunched) return;
        saveBusy = true;
        updateActions();
        worker.execute(() -> {
            String message;
            try {
                java.nio.file.Path user = SaveBackup.userDirectory(this);
                if (importing) {
                    try (java.io.InputStream input = getContentResolver().openInputStream(uri)) {
                        if (input == null) throw new IOException(getString(R.string.save_source_unavailable));
                        SaveBackup.importFrom(user, input);
                    }
                } else {
                    try (java.io.OutputStream output = getContentResolver().openOutputStream(uri, "wt")) {
                        if (output == null) throw new IOException(getString(R.string.save_source_unavailable));
                        SaveBackup.exportTo(user, output);
                    }
                }
                message = getString(importing ? R.string.saves_imported : R.string.saves_exported);
            } catch (IOException | RuntimeException failure) {
                message = getString(R.string.save_backup_failure, failure.getMessage());
            }
            String result = message;
            runOnUiThread(() -> {
                saveBusy = false;
                if (isDestroyed()) return;
                updateActions();
                notice(getString(R.string.saves), result);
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
                new AlertDialog.Builder(this).setTitle(getString(R.string.recent_logs)).setMessage(visible)
                        .setPositiveButton(getString(R.string.close), null).show();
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
        state.putBoolean("about", about);
        state.putBoolean(DIRECT_LAUNCH, directLaunchPending);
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
            else updateActions();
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
