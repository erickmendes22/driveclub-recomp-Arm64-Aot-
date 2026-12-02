package org.driveclub.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.AtomicFile;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/** The patch choices passed to the local preparer, independent of the live HUD. */
final class PerformanceSettings {
    static final int ORIGINAL_30 = 0, FIXED_60 = 1, UNLOCKED = 2, VARIABLE = 3;
    static final int HUD_COMPACT = 0, HUD_DETAILED = 1, HUD_HIDDEN = 2;
    private static final String PREFS = "performance-settings";
    private static final String PATCH_SCHEMA = "android-patches-v2";
    private static final String LEGACY_PATCH_SCHEMA = "android-patches-v1";
    static final int[] INTERNAL_HEIGHTS = {540, 720, 900, 1080};
    static final int[] OUTPUT_HEIGHTS = {720, 1080};
    static final int[] VARIABLE_FPS_LIMITS = {40, 45, 60, 90, 120};
    final int frameMode, internalHeight, outputHeight, variableFpsLimit;
    final boolean disableMotionBlur;
    /** Optional changes to photomode only; the driving camera is unchanged. */
    final boolean disablePhotomodeProcessing, freePhotomodeCamera;

    PerformanceSettings(int frameMode, int internalHeight, int outputHeight, boolean disableMotionBlur) {
        this(frameMode, internalHeight, outputHeight, disableMotionBlur, 60, false, false);
    }

    PerformanceSettings(int frameMode, int internalHeight, int outputHeight, boolean disableMotionBlur,
                        int variableFpsLimit, boolean disablePhotomodeProcessing, boolean freePhotomodeCamera) {
        if (frameMode < ORIGINAL_30 || frameMode > VARIABLE
                || !contains(INTERNAL_HEIGHTS, internalHeight) || !contains(OUTPUT_HEIGHTS, outputHeight)
                || !contains(VARIABLE_FPS_LIMITS, variableFpsLimit))
            throw new IllegalArgumentException("Configuração de desempenho inválida");
        this.frameMode = frameMode;
        this.internalHeight = internalHeight;
        this.outputHeight = outputHeight;
        this.disableMotionBlur = disableMotionBlur;
        this.variableFpsLimit = variableFpsLimit;
        this.disablePhotomodeProcessing = disablePhotomodeProcessing;
        this.freePhotomodeCamera = freePhotomodeCamera;
    }

    static PerformanceSettings defaults() { return new PerformanceSettings(ORIGINAL_30, 1080, 1080, false); }

    static PerformanceSettings read(Context context) {
        SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        try {
            return new PerformanceSettings(prefs.getInt("frameMode", ORIGINAL_30),
                    prefs.getInt("internalHeight", 1080), prefs.getInt("outputHeight", 1080),
                    prefs.getBoolean("disableMotionBlur", false), prefs.getInt("variableFpsLimit", 60),
                    prefs.getBoolean("disablePhotomodeProcessing", false), prefs.getBoolean("freePhotomodeCamera", false));
        } catch (ClassCastException | IllegalArgumentException invalid) { return defaults(); }
    }

    void save(Context context) throws IOException {
        if (!context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putInt("frameMode", frameMode).putInt("internalHeight", internalHeight)
                .putInt("outputHeight", outputHeight).putBoolean("disableMotionBlur", disableMotionBlur)
                .putInt("variableFpsLimit", variableFpsLimit).putBoolean("disablePhotomodeProcessing", disablePhotomodeProcessing)
                .putBoolean("freePhotomodeCamera", freePhotomodeCamera).commit())
            throw new IOException("Não foi possível salvar as opções de desempenho");
    }

    /** Include every patch option; a HUD preference never invalidates a game generation. */
    String preparationKey() {
        return PATCH_SCHEMA + "\nframe_mode=" + frameMode + "\ninternal_height=" + internalHeight
                + "\noutput_height=" + outputHeight + "\ndisable_motion_blur=" + (disableMotionBlur ? 1 : 0)
                + "\nvariable_fps_limit=" + variableFpsLimit
                + "\ndisable_photomode_processing=" + (disablePhotomodeProcessing ? 1 : 0)
                + "\nfree_photomode_camera=" + (freePhotomodeCamera ? 1 : 0) + "\n";
    }

    static PerformanceSettings readPrepared(Path generation) throws IOException {
        Path marker = generation.resolve("work/prep/android-options.txt");
        if (!Files.isRegularFile(marker) || Files.size(marker) > 512)
            throw new IOException("Prepare o jogo novamente para aplicar as opções de desempenho");
        String value = new String(Files.readAllBytes(marker), StandardCharsets.US_ASCII);
        return parse(value);
    }

    static PerformanceSettings parse(String value) throws IOException {
        try {
            if (value == null || value.length() > 512) throw new IllegalArgumentException();
            String[] lines = value.split("\n");
            if (lines.length == 0) throw new IllegalArgumentException();
            boolean legacy = LEGACY_PATCH_SCHEMA.equals(lines[0]);
            if (lines.length != (legacy ? 5 : 8) || (!legacy && !PATCH_SCHEMA.equals(lines[0])))
                throw new IllegalArgumentException();
            PerformanceSettings settings = new PerformanceSettings(option(lines[1], "frame_mode"),
                    option(lines[2], "internal_height"), option(lines[3], "output_height"),
                    booleanOption(lines[4], "disable_motion_blur"),
                    legacy ? 60 : option(lines[5], "variable_fps_limit"),
                    !legacy && booleanOption(lines[6], "disable_photomode_processing"),
                    !legacy && booleanOption(lines[7], "free_photomode_camera"));
            String canonical = settings.preparationKey();
            if (legacy) {
                if (settings.frameMode > UNLOCKED) throw new IllegalArgumentException();
                canonical = canonical.substring(0, canonical.indexOf("variable_fps_limit="))
                        .replace(PATCH_SCHEMA, LEGACY_PATCH_SCHEMA);
            }
            if (!canonical.equals(value)) throw new IllegalArgumentException();
            return settings;
        } catch (IllegalArgumentException invalid) {
            throw new IOException("Opções da preparação inválidas; prepare o jogo novamente", invalid);
        }
    }

    private static int option(String line, String key) {
        if (!line.startsWith(key + "=")) throw new IllegalArgumentException();
        return Integer.parseInt(line.substring(key.length() + 1));
    }

    private static boolean booleanOption(String line, String key) {
        int value = option(line, key);
        if (value != 0 && value != 1) throw new IllegalArgumentException();
        return value == 1;
    }

    boolean samePatches(PerformanceSettings other) {
        return other != null && preparationKey().equals(other.preparationKey());
    }

    int fpsLimit() { return frameMode == VARIABLE ? variableFpsLimit : frameMode == ORIGINAL_30 ? 30 : frameMode == FIXED_60 ? 60 : 0; }
    String frameLabel() { return frameMode == ORIGINAL_30 ? "30 FPS · original"
            : frameMode == FIXED_60 ? "60 FPS · cadência fixa"
            : frameMode == VARIABLE ? variableFpsLimit + " FPS · cadência variável" + (variableFpsLimit >= 90 ? " · experimental" : "")
            : "Desbloqueado · experimental"; }
    String limitLabel() { return fpsLimit() == 0 ? "Desbloqueado" : fpsLimit() + " FPS"; }
    String internalLabel() { return resolutionLabel(internalHeight); }
    String outputLabel() { return resolutionLabel(outputHeight); }
    static String resolutionLabel(int height) { return (height * 16 / 9) + " × " + height; }
    String summary() { return frameLabel() + "\nInterna " + internalLabel() + " · saída " + outputLabel(); }
    String effectsSummary() {
        return "Desfoque de movimento e profundidade: " + (disableMotionBlur ? "desativados" : "originais")
                + "\nModo foto: processamento " + (disablePhotomodeProcessing ? "reduzido" : "original")
                + " · câmera " + (freePhotomodeCamera ? "sem limites" : "original");
    }

    private static boolean contains(int[] values, int value) {
        for (int item : values) if (item == value) return true;
        return false;
    }

    private static AtomicFile hudFile(Context context) {
        return new AtomicFile(new File(context.getNoBackupFilesDir(), "performance-hud-mode"));
    }

    private static AtomicFile sceneVrsFile(Context context) {
        return new AtomicFile(new File(context.getNoBackupFilesDir(), "performance-scene-vrs"));
    }

    static boolean readSceneVrs(Context context) {
        try {
            return !"0".equals(new String(sceneVrsFile(context).readFully(), StandardCharsets.US_ASCII));
        } catch (IOException | RuntimeException missing) { return true; }
    }

    static void saveSceneVrs(Context context, boolean enabled) throws IOException {
        AtomicFile file = sceneVrsFile(context);
        FileOutputStream output = null;
        try {
            output = file.startWrite();
            output.write(enabled ? '1' : '0');
            file.finishWrite(output);
        } catch (IOException failure) {
            if (output != null) file.failWrite(output);
            throw failure;
        }
    }

    // The game lives in :runtime. AtomicFile is read fresh by both processes;
    // SharedPreferences would retain a stale in-memory copy in the garage.
    static int readHudMode(Context context) {
        try {
            String value = new String(hudFile(context).readFully(), StandardCharsets.US_ASCII);
            int mode = Integer.parseInt(value);
            return mode >= HUD_COMPACT && mode <= HUD_HIDDEN ? mode : HUD_COMPACT;
        } catch (IOException | RuntimeException invalid) { return HUD_COMPACT; }
    }

    static void saveHudMode(Context context, int mode) throws IOException {
        if (mode < HUD_COMPACT || mode > HUD_HIDDEN) throw new IllegalArgumentException("Modo do HUD inválido");
        AtomicFile file = hudFile(context);
        FileOutputStream output = null;
        try {
            output = file.startWrite();
            output.write(Integer.toString(mode).getBytes(StandardCharsets.US_ASCII));
            file.finishWrite(output);
        } catch (IOException failure) {
            if (output != null) file.failWrite(output);
            throw failure;
        }
    }

    static String hudLabel(int mode) {
        return mode == HUD_DETAILED ? "Detalhado" : mode == HUD_HIDDEN ? "Oculto" : "Compacto";
    }
}
