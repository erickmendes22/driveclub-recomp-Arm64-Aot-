package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.PopupMenu;
import android.widget.Toast;
import java.io.File;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;

/** Owns the game's native process. Guest exit/crash never takes down the garage. */
public final class GameActivity extends Activity implements SurfaceHolder.Callback {
    private native int runNative(String preparedDir, String userDir, String logPath, String aotPath,
                                 RuntimeFiles files, Surface surface, boolean sceneVrs, int fsrMode,
                                 boolean alternateMirrorDraws, boolean originalShadowCulling, boolean originalObjectCulling,
                                 boolean adpf, boolean recordingAffinity, int hintFps, int gameLanguage, String profilePath);
    private static native void adpfForegroundNative(boolean active);
    private static native void savePgoNative();
    private static native void inputNative(int buttons, float lx, float ly, float rx, float ry, float l2, float r2);
    private static native double[] performanceNative(boolean detailed);
    private static native void fillScreenNative(boolean enabled);
    private static native int graphicsCaptureNative(String archive);
    private static native void graphicsTrialNative(int mode);
    private boolean started, loaded;
    private volatile boolean ending;
    private ScreenshotPolicy screenshotPolicy;
    private PortLog log;
    private RuntimeFiles files;
    private RacingControls controls;
    private TiltSteering tiltSteering;
    private boolean resumed, useTilt;
    private PerformanceHud performanceHud;
    private volatile int archiveRequested = -1, archiveApplied;
    private volatile boolean archiveOpened;
    private AlertDialog gameMenu;
    private boolean pendingOptions, pulseOptions;
    private RacingControls.State touch = RacingControls.State.neutral();
    private int keyButtons, hatButtons;
    private float lx, ly, rx, ry, leftTrigger, rightTrigger;
    private boolean analogLeftTrigger, analogRightTrigger;

    @Override protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(AppLanguage.wrap(base));
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        log = new PortLog(this);
        screenshotPolicy = new ScreenshotPolicy(this, () -> ending);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setDecorFitsSystemWindows(false);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        root.addView(surface, new FrameLayout.LayoutParams(-1, -1));

        controls = new RacingControls(this);
        tiltSteering = new TiltSteering(this, this::sendInput);
        controls.setTiltRecenter(tiltSteering::center);
        controls.setListener(input -> {
            touch = input;
            updateTilt();
            sendInput();
        });
        root.addView(controls, new FrameLayout.LayoutParams(-1, -1));
        applyControls();

        LinearLayout top = new LinearLayout(this);
        top.setGravity(Gravity.CENTER_VERTICAL);
        top.setBaselineAligned(false);
        Button menu = new OverlayButton(this, "☰", getString(R.string.port_menu));
        menu.setOnClickListener(v -> showGameMenu());
        top.addView(menu);
        FrameLayout.LayoutParams topParams = new FrameLayout.LayoutParams(-2, dp(48), Gravity.TOP | Gravity.START);
        topParams.topMargin = dp(8); topParams.leftMargin = dp(12);
        root.addView(top, topParams);

        performanceHud = new PerformanceHud(this, () -> loaded && !ending
                ? performanceNative(performanceHud.getMode() == PerformanceSettings.HUD_DETAILED) : null);
        performanceHud.setDiagnosticListener(message -> log.write("HUD", message));
        performanceHud.setMode(PerformanceSettings.readHudMode(this));
        root.addView(performanceHud, new FrameLayout.LayoutParams(dp(152), -2, Gravity.TOP | Gravity.START));
        root.addOnLayoutChangeListener((v, left, topEdge, right, bottom, oldLeft, oldTop, oldRight, oldBottom) ->
                performanceHud.positionBetween(root, top, controls));

        root.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets cutout = insets.getInsets(WindowInsets.Type.displayCutout());
            v.setPadding(cutout.left, cutout.top, cutout.right, cutout.bottom);
            return insets;
        });
        setContentView(root);
        WindowInsetsController bars = getWindow().getInsetsController();
        if (bars != null) {
            bars.hide(WindowInsets.Type.systemBars());
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        }
        try {
            if (!BuildConfig.GAME_RUNTIME) throw new UnsatisfiedLinkError("Runtime ARM64 ausente nesta compilação");
            System.loadLibrary("driveclub_game");
            loaded = true;
            fillScreenNative(PlayOverlaySettings.isScreenFilled(this));
            sendInput();
        } catch (LinkageError e) {
            log.write("Runtime", e.toString());
            Toast.makeText(this, getString(R.string.runtime_library_failure), Toast.LENGTH_LONG).show();
            endRuntime("Falha ao carregar o runtime");
        }
    }

    /** Called by the native capture-policy hook, including from guest worker threads. */
    @SuppressWarnings("unused")
    private boolean applyScreenshotPolicy(boolean enabled) {
        return screenshotPolicy != null && screenshotPolicy.apply(enabled);
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }
    private void showGraphicsTrials(Button capture) {
        PopupMenu menu = new PopupMenu(this, capture);
        menu.getMenu().add(0, 0, 0, getString(R.string.trial_auto));
        menu.getMenu().add(0, 3, 1, getString(R.string.trial_original));
        menu.getMenu().add(0, 4, 2, getString(R.string.trial_blocks));
        menu.getMenu().add(0, 2, 3, getString(R.string.trial_no_taa));
        menu.getMenu().add(0, 1, 4, getString(R.string.trial_no_lights));
        menu.getMenu().add(0, 5, 5, getString(R.string.trial_no_opts));
        menu.getMenu().add(0, 6, 6, getString(R.string.trial_029));
        menu.getMenu().add(0, 7, 7, getString(R.string.trial_96));
        menu.getMenu().add(0, 8, 8, getString(R.string.trial_full_mirror));
        menu.getMenu().add(0, 9, 9, getString(R.string.trial_fresh_textures));
        menu.getMenu().add(0, 10, 10, getString(R.string.trial_full_rate));
        String[] labels = {getString(R.string.frame_basic), getString(R.string.frame_lights), getString(R.string.frame_taa), getString(R.string.frame_original), getString(R.string.frame_corrected),
                getString(R.string.frame_reference), getString(R.string.frame_029), getString(R.string.frame_96),
                getString(R.string.trial_full_mirror), getString(R.string.trial_fresh_textures),
                getString(R.string.trial_full_rate)};
        menu.setOnMenuItemClickListener(item -> {
            int mode = item.getItemId();
            graphicsTrialNative(mode);
            capture.setText(labels[mode]);
            log.write("Quadro", item.getTitle().toString());
            Toast.makeText(this, item.getTitle(), Toast.LENGTH_SHORT).show();
            return true;
        });
        menu.show();
    }

    private void captureGraphics(Button button) {
        if (!loaded || !started || ending) return;
        if ((getWindow().getAttributes().flags & WindowManager.LayoutParams.FLAG_SECURE) != 0) {
            Toast.makeText(this, getString(R.string.blocked_capture), Toast.LENGTH_SHORT).show();
            return;
        }
        File destination = new File(getFilesDir(), PortLog.GRAPHICS_CAPTURE_FILE);
        if (graphicsCaptureNative(destination.getAbsolutePath()) != 1) {
            Toast.makeText(this, getString(R.string.capture_already_running), Toast.LENGTH_SHORT).show();
            return;
        }
        button.setEnabled(false);
        log.write("Quadro", "Captura gráfica solicitada durante a execução");
        Toast.makeText(this, getString(R.string.capture_before_exit), Toast.LENGTH_SHORT).show();
        waitForGraphicsCapture(button, 0);
    }

    private void waitForGraphicsCapture(Button button, int attempts) {
        button.postDelayed(() -> {
            if (ending) return;
            int result = graphicsCaptureNative(null);
            if (result == 1 && attempts < 100) {
                waitForGraphicsCapture(button, attempts + 1);
                return;
            }
            button.setEnabled(true);
            String message = result == 2
                    ? getString(R.string.capture_ready)
                    : result == 1 ? getString(R.string.capture_pending) : getString(R.string.capture_failure);
            log.write("Quadro", message);
            Toast.makeText(this, message, Toast.LENGTH_LONG).show();
        }, 250);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        if (!loaded || started || ending) return;
        started = true;
        new Thread(() -> {
            Path user = SaveBackup.userDirectory(this);
            try (java.nio.channels.FileChannel saves = SaveBackup.lock(user)) {
                Path prepared = new File(getIntent().getStringExtra("prepared")).toPath().toRealPath();
                Path root = getNoBackupFilesDir().toPath().resolve("driveclub").toRealPath();
                if (!prepared.startsWith(root) || !Files.isRegularFile(prepared.resolve("work/prep/boot-linked.bin")))
                    throw new java.io.IOException("Preparação local inválida");
                PerformanceSettings applied = PerformanceSettings.readPrepared(prepared);
                Path current = getFilesDir().toPath().resolve("driveclub-runtime.log");
                if (Files.exists(current)) Files.move(current, getFilesDir().toPath().resolve("driveclub-runtime.previous.log"),
                        StandardCopyOption.REPLACE_EXISTING);
                if (BuildConfig.CPU_AOT) {
                    Path misses = current.resolveSibling("driveclub-runtime.log.aot-misses");
                    if (Files.exists(misses)) Files.move(misses, misses.resolveSibling("driveclub-runtime.previous.log.aot-misses"),
                            StandardCopyOption.REPLACE_EXISTING);
                }
                String update = getIntent().getStringExtra("update");
                files = new RuntimeFiles(this, Uri.parse(getIntent().getStringExtra("base")),
                        update == null ? null : Uri.parse(update));
                DriverManager.configure(this, log);
                String aot = BuildConfig.CPU_AOT ? LocalAot.forLaunch(prepared).toString() : "";
                log.write("Runtime", BuildConfig.CPU_AOT ? "Bionic + ARM64 AOT local, TSO desativado"
                        : "Bionic + FEX; conteúdo aberto diretamente das pastas escolhidas");
                PerformanceSettings.RenderOptions render = PerformanceSettings.readRenderOptions(this);
                if (render.archivePatches != 0) {
                    try {
                        int appliedPatches = files.configureArchiveQuality(render.archivePatches,
                                message -> log.write(getString(R.string.patches), message));
                        archiveApplied = appliedPatches;
                        files.onGraphicsOverlayOpened(() -> {
                            archiveOpened = true;
                            log.write(getString(R.string.patches), "O jogo abriu /app0/global.rpk ajustado · máscara="
                                    + Integer.toHexString(appliedPatches));
                        });
                        log.write(getString(R.string.patches), String.format(java.util.Locale.ROOT,
                                "Corrida solicitados=%x aplicados=%x ausentes=%x overlay=%s",
                                render.archivePatches, appliedPatches, render.archivePatches & ~appliedPatches,
                                appliedPatches != 0));
                    } catch (java.io.IOException e) {
                        log.write(getString(R.string.patches), "Perfil da corrida original: " + e.toString() +
                                (e.getCause() == null ? "" : " · causa: " + e.getCause().toString()));
                    }
                }
                archiveRequested = render.archivePatches;
                String profilePath = "";
                if (BuildConfig.PGO_CAPTURE) {
                    Path directory = Files.createDirectories(getFilesDir().toPath().resolve("pgo"));
                    profilePath = directory.resolve("driveclub-" + System.currentTimeMillis() + "-%m.profraw").toString();
                }
                int gameLanguage = GameLanguage.resolve(
                        getIntent().getIntExtra(GameLanguage.INTENT_KEY, GameLanguage.AUTO), files, log);
                PerformanceSettings.Presentation presentation = PerformanceSettings.Presentation.read(this);
                android.system.Os.setenv("DC_ZEROFG", Integer.toString(presentation.multiplier), true);
                boolean smallReflections = applied.hasPatch(PerformanceSettings.PATCH_NO_SSR) ||
                        render.alternateMirrorDraws ||
                        (render.archivePatches & ArchiveQuality.MIRROR_LOD) != 0;
                android.system.Os.setenv("DC_STABLE_REFLECTIONS",
                        smallReflections && !presentation.alternate ? "1" : "0", true);
                int backend = LitePack.prepare(this, render.fsrMode, log);
                int result = runNative(prepared.toString(), user.toString(), current.toString(), aot,
                        files, holder.getSurface(), render.sceneVrs, backend,
                        presentation.alternate, render.originalShadowCulling, render.originalObjectCulling,
                        render.adpf, render.recordingAffinity, applied.fpsLimit(), gameLanguage, profilePath);
                runOnUiThread(() -> {
                    Toast.makeText(this, getString(R.string.runtime_exited, result), Toast.LENGTH_LONG).show();
                    endRuntime("Carregador retornou " + result);
                });
            } catch (Exception | LinkageError e) {
                log.write("Runtime", e.toString());
                runOnUiThread(() -> {
                    Toast.makeText(this, getString(R.string.runtime_failure), Toast.LENGTH_LONG).show();
                    endRuntime("Falha na inicialização");
                });
            }
        }, "driveclub-runtime").start();
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        if (started) endRuntime("Superfície do jogo encerrada");
    }

    private void showGameMenu() {
        if (ending || gameMenu != null) return;
        clearInput();
        String[] choices = {getString(R.string.continue_game), getString(R.string.pause_options), getString(R.string.controls_hud),
                getString(R.string.patches_in_use), getString(R.string.graphics_diagnostics),
                getString(R.string.screen_framing), getString(R.string.return_to_garage)};
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setPadding(dp(16), 0, dp(16), dp(12));
        for (int i = 0; i < choices.length; ++i) {
            int choice = i;
            Button row = new Button(this, null, android.R.attr.borderlessButtonStyle);
            row.setText(choices[i]);
            row.setTextColor(i == choices.length - 1 ? 0xffff8999 : 0xfffafafa);
            row.setAllCaps(false);
            row.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
            row.setPadding(dp(13), 0, dp(13), 0);
            row.setStateListAnimator(null);
            android.graphics.drawable.GradientDrawable background = new android.graphics.drawable.GradientDrawable();
            background.setCornerRadius(dp(9));
            background.setColor(i == 0 ? 0xffb82440 : 0xff292b36);
            row.setBackground(new android.graphics.drawable.RippleDrawable(
                    android.content.res.ColorStateList.valueOf(0x38ffffff), background, null));
            LinearLayout.LayoutParams divider = new LinearLayout.LayoutParams(-1, dp(44));
            divider.topMargin = dp(5);
            panel.addView(row, divider);
            row.setOnClickListener(view -> {
                gameMenu.dismiss();
                openMenuChoice(choice);
            });
        }
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(panel);
        gameMenu = new AlertDialog.Builder(this).setTitle("Daedalus Driveclub").setView(scroll).create();
        gameMenu.setOnDismissListener(dialog -> {
            gameMenu = null;
            getWindow().getDecorView().post(this::sendPendingOptions);
        });
        gameMenu.show();
        android.view.Window window = gameMenu.getWindow();
        if (window != null) {
            window.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
            int width = Math.min(dp(390), getWindow().getDecorView().getWidth() - dp(24));
            if (width > 0) window.setLayout(width, WindowManager.LayoutParams.WRAP_CONTENT);
        }
    }

    private void openMenuChoice(int choice) {
        switch (choice) {
            case 1:
                pendingOptions = true;
                getWindow().getDecorView().post(this::sendPendingOptions);
                break;
            case 2:
                PlayOverlaySettings.show(this, () -> {
                    applyControls();
                    performanceHud.setMode(PerformanceSettings.readHudMode(this));
                });
                break;
            case 3:
                showPatchStatus();
                break;
            case 4:
                showGraphicsTools();
                break;
            case 5:
                chooseScreenFraming();
                break;
            case 6:
                new AlertDialog.Builder(this).setTitle(R.string.return_to_garage_question)
                        .setMessage(R.string.end_session).setNegativeButton(R.string.keep_playing, null)
                        .setPositiveButton(R.string.exit, (confirm, which) -> endRuntime("Volta à garagem")).show();
                break;
            default:
                break;
        }
    }

    private void chooseScreenFraming() {
        GarageChoices.show(this, getString(R.string.screen_framing),
                new String[]{getString(R.string.keep_aspect), getString(R.string.fill_screen)},
                new String[]{getString(R.string.keep_aspect_hint), getString(R.string.fill_screen_hint)},
                PlayOverlaySettings.isScreenFilled(this) ? 1 : 0, 0, null, selected -> {
                    try {
                        PlayOverlaySettings.saveScreenFilled(this, selected == 1);
                        if (loaded && !ending) fillScreenNative(selected == 1);
                    } catch (java.io.IOException error) {
                        Toast.makeText(this, R.string.save_render_failure, Toast.LENGTH_LONG).show();
                    }
                });
    }

    private void sendPendingOptions() {
        if (!pendingOptions || !hasWindowFocus() || ending) return;
        pendingOptions = false;
        pulseOptions = true;
        sendInput();
        getWindow().getDecorView().postDelayed(() -> {
            pulseOptions = false;
            sendInput();
        }, 160);
    }

    private void showPatchStatus() {
        int requested = archiveRequested, applied = archiveApplied;
        StringBuilder summary = new StringBuilder();
        if (requested < 0) summary.append(getString(R.string.checking_race_patches));
        else if (requested == 0) summary.append(getString(R.string.original_race_profile));
        else {
            String[] names = {getString(R.string.distant_object_shadows), getString(R.string.mirror_detail),
                    getString(R.string.distant_shadow_filter), getString(R.string.local_light_shadows)};
            boolean opened = archiveOpened;
            for (int i = 0; i < names.length; ++i) {
                int bit = 1 << i;
                if ((requested & bit) == 0) continue;
                if (summary.length() > 0) summary.append('\n');
                summary.append(names[i]).append(" · ").append((applied & bit) == 0 ? getString(R.string.not_applied)
                        : opened ? getString(R.string.loaded) : getString(R.string.ready_to_load));
            }
        }
        summary.append("\n\n").append(getString(R.string.edit_patches));
        new AlertDialog.Builder(this).setTitle(getString(R.string.race_profile)).setMessage(summary)
                .setPositiveButton(getString(R.string.close), null).show();
    }

    private void showGraphicsTools() {
        Button capture = new Button(this);
        capture.setText(getString(R.string.capture_frame));
        capture.setAllCaps(false);
        android.widget.LinearLayout buttons = new android.widget.LinearLayout(this);
        buttons.setOrientation(android.widget.LinearLayout.VERTICAL);
        buttons.addView(capture);
        Button probe = new Button(this);
        probe.setText(R.string.glass_probe);
        probe.setAllCaps(false);
        buttons.addView(probe);
        AlertDialog tools = new AlertDialog.Builder(this).setTitle(getString(R.string.graphics_diagnostics))
                .setView(buttons).setPositiveButton(getString(R.string.close), null).create();
        probe.setOnClickListener(view -> {
            if (!loaded || !started || ending) return;
            graphicsTrialNative(11);
            tools.dismiss();
            Toast.makeText(this, R.string.glass_probe_started, Toast.LENGTH_LONG).show();
        });
        capture.setOnClickListener(view -> captureGraphics(capture));
        capture.setOnLongClickListener(view -> {
            if (loaded && started && !ending) showGraphicsTrials(capture);
            return true;
        });
        tools.show();
    }

    private void applyControls() {
        PlayOverlaySettings settings = PlayOverlaySettings.read(this);
        useTilt = settings.visible && settings.method == PlayOverlaySettings.TILT;
        tiltSteering.setSensitivity(settings.steering);
        settings.apply(this, controls);
        updateTilt();
    }

    private void updateTilt() {
        tiltSteering.setActive(resumed && useTilt && !ending && hasWindowFocus()
                && !controls.isMenuControlsVisible());
    }

    private void sendInput() {
        if (!loaded || ending) return;
        int buttons = keyButtons | hatButtons | touch.buttons | (pulseOptions ? 0x8 : 0);
        // Digital trigger keys are a fallback only for pads without trigger axes.
        // Touch trigger bits must never turn a fractional pedal value into full throttle.
        float padL2 = Math.max(leftTrigger, !analogLeftTrigger && (keyButtons & 0x100) != 0 ? 1 : 0);
        float padR2 = Math.max(rightTrigger, !analogRightTrigger && (keyButtons & 0x200) != 0 ? 1 : 0);
        float steer = touch.leftActive ? touch.lx : lx != 0 || ly != 0 ? lx : tiltSteering.value();
        inputNative(buttons, steer, touch.leftActive ? touch.ly : ly,
                touch.rightActive ? touch.rx : rx, touch.rightActive ? touch.ry : ry,
                Math.max(padL2, touch.l2), Math.max(padR2, touch.r2));
    }
    private void clearInput() {
        keyButtons = hatButtons = 0;
        pulseOptions = false;
        lx = ly = rx = ry = leftTrigger = rightTrigger = 0;
        touch = RacingControls.State.neutral();
        if (controls != null) controls.releaseAll();
        sendInput();
    }
    private static int keyMask(int key) {
        switch (key) {
            case KeyEvent.KEYCODE_BUTTON_A: return 0x4000;
            case KeyEvent.KEYCODE_BUTTON_B: return 0x2000;
            case KeyEvent.KEYCODE_BUTTON_X: return 0x8000;
            case KeyEvent.KEYCODE_BUTTON_Y: return 0x1000;
            case KeyEvent.KEYCODE_BUTTON_L1: return 0x400;
            case KeyEvent.KEYCODE_BUTTON_R1: return 0x800;
            case KeyEvent.KEYCODE_BUTTON_L2: return 0x100;
            case KeyEvent.KEYCODE_BUTTON_R2: return 0x200;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return 0x2;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return 0x4;
            case KeyEvent.KEYCODE_BUTTON_START: case KeyEvent.KEYCODE_MENU: return 0x8;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return 0x100000;
            case KeyEvent.KEYCODE_DPAD_UP: return 0x10;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x20;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x40;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x80;
            default: return 0;
        }
    }
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int mask = keyMask(event.getKeyCode());
        if (mask != 0 && (event.getAction() == KeyEvent.ACTION_DOWN || event.getAction() == KeyEvent.ACTION_UP)) {
            updateTriggerCapabilities(event.getDevice());
            if (event.getAction() == KeyEvent.ACTION_DOWN) keyButtons |= mask;
            else keyButtons &= ~mask;
            sendInput(); return true;
        }
        return super.dispatchKeyEvent(event);
    }
    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        if (event.isFromSource(InputDevice.SOURCE_JOYSTICK) && event.getAction() == MotionEvent.ACTION_MOVE) {
            updateTriggerCapabilities(event.getDevice());
            lx = stickAxis(event, MotionEvent.AXIS_X); ly = stickAxis(event, MotionEvent.AXIS_Y);
            rx = stickAxis(event, MotionEvent.AXIS_Z); ry = stickAxis(event, MotionEvent.AXIS_RZ);
            leftTrigger = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
            rightTrigger = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
            hatButtons = 0;
            if (event.getAxisValue(MotionEvent.AXIS_HAT_X) < -.5f) hatButtons |= 0x80;
            if (event.getAxisValue(MotionEvent.AXIS_HAT_X) > .5f) hatButtons |= 0x20;
            if (event.getAxisValue(MotionEvent.AXIS_HAT_Y) < -.5f) hatButtons |= 0x10;
            if (event.getAxisValue(MotionEvent.AXIS_HAT_Y) > .5f) hatButtons |= 0x40;
            sendInput(); return true;
        }
        return super.onGenericMotionEvent(event);
    }
    private void updateTriggerCapabilities(InputDevice device) {
        if (device == null) return;
        analogLeftTrigger = device.getMotionRange(MotionEvent.AXIS_LTRIGGER) != null
                || device.getMotionRange(MotionEvent.AXIS_BRAKE) != null;
        analogRightTrigger = device.getMotionRange(MotionEvent.AXIS_RTRIGGER) != null
                || device.getMotionRange(MotionEvent.AXIS_GAS) != null;
    }
    private float stickAxis(MotionEvent event, int axis) {
        InputDevice device = event.getDevice();
        InputDevice.MotionRange range = device == null ? null : device.getMotionRange(axis, event.getSource());
        float value = event.getAxisValue(axis), flat = range == null ? .08f : Math.max(.04f, range.getFlat());
        return Math.abs(value) <= flat ? 0 : Math.max(-1, Math.min(1, value));
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (tiltSteering != null) updateTilt();
        if (focused) sendPendingOptions();
        else clearInput();
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        updateTilt();
        if (loaded) adpfForegroundNative(true);
        if (performanceHud != null && !ending) performanceHud.start();
    }
    @Override protected void onPause() {
        resumed = false;
        updateTilt();
        clearInput();
        if (performanceHud != null) performanceHud.stop();
        if (loaded) adpfForegroundNative(false);
        super.onPause();
    }
    @Override protected void onDestroy() {
        if (performanceHud != null) performanceHud.stop();
        super.onDestroy();
    }
    @Override public void onBackPressed() { showGameMenu(); }
    private void endRuntime(String reason) {
        if (ending) return;
        resumed = false;
        updateTilt();
        clearInput(); ending = true;
        if (performanceHud != null) performanceHud.stop();
        log.write("Runtime", reason);
        if (loaded && BuildConfig.PGO_CAPTURE) savePgoNative();
        finish();
        // Native loader exit paths and global signal handlers are deliberately confined
        // to this process; a new game always receives fresh FEX, GPU and HLE state.
        android.os.Process.killProcess(android.os.Process.myPid());
    }
}
