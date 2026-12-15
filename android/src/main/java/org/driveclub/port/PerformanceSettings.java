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
    static final int PATCH_NO_SSR = 1, PATCH_NO_HEAT_HAZE = 2, PATCH_NO_FXAA = 4;
    static final int PATCH_NO_LENS_DUST = 8, PATCH_NO_AO_VOLUMES = 16;
    private static final String PREFS = "performance-settings";
    private static final String PATCH_SCHEMA = "android-patches-v2";
    private static final String GRAPHICS_PATCH_SCHEMA = "android-patches-v3";
    private static final String EXTENDED_GRAPHICS_PATCH_SCHEMA = "android-patches-v4";
    private static final String LEGACY_PATCH_SCHEMA = "android-patches-v1";
    static final int[] INTERNAL_HEIGHTS = {540, 720, 900, 1080};
    static final int[] OUTPUT_HEIGHTS = {720, 1080};
    static final int[] VARIABLE_FPS_LIMITS = {40, 45, 60, 90, 120};
    final int frameMode, internalHeight, outputHeight, variableFpsLimit;
    final int graphicsPatches;
    final boolean disableMotionBlur;
    /** Optional changes to photomode only; the driving camera is unchanged. */
    final boolean disablePhotomodeProcessing, freePhotomodeCamera;

    PerformanceSettings(int frameMode, int internalHeight, int outputHeight, boolean disableMotionBlur) {
        this(frameMode, internalHeight, outputHeight, disableMotionBlur, 60, false, false);
    }

    PerformanceSettings(int frameMode, int internalHeight, int outputHeight, boolean disableMotionBlur,
                        int variableFpsLimit, boolean disablePhotomodeProcessing, boolean freePhotomodeCamera) {
        this(frameMode, internalHeight, outputHeight, disableMotionBlur, variableFpsLimit,
                disablePhotomodeProcessing, freePhotomodeCamera, 0);
    }

    PerformanceSettings(int frameMode, int internalHeight, int outputHeight, boolean disableMotionBlur,
                        int variableFpsLimit, boolean disablePhotomodeProcessing, boolean freePhotomodeCamera,
                        int graphicsPatches) {
        if (frameMode < ORIGINAL_30 || frameMode > VARIABLE
                || !contains(INTERNAL_HEIGHTS, internalHeight) || !contains(OUTPUT_HEIGHTS, outputHeight)
                || !contains(VARIABLE_FPS_LIMITS, variableFpsLimit) || graphicsPatches < 0 || graphicsPatches > 31)
            throw new IllegalArgumentException("Configuração de desempenho inválida");
        this.frameMode = frameMode;
        this.internalHeight = internalHeight;
        this.outputHeight = outputHeight;
        this.disableMotionBlur = disableMotionBlur;
        this.variableFpsLimit = variableFpsLimit;
        this.disablePhotomodeProcessing = disablePhotomodeProcessing;
        this.freePhotomodeCamera = freePhotomodeCamera;
        this.graphicsPatches = graphicsPatches;
    }

    static PerformanceSettings defaults() { return new PerformanceSettings(ORIGINAL_30, 1080, 1080, false); }

    static PerformanceSettings read(Context context) {
        SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        try {
            PerformanceSettings settings = new PerformanceSettings(prefs.getInt("frameMode", ORIGINAL_30),
                    prefs.getInt("internalHeight", 1080), prefs.getInt("outputHeight", 1080),
                    prefs.getBoolean("disableMotionBlur", false), prefs.getInt("variableFpsLimit", 60),
                    prefs.getBoolean("disablePhotomodeProcessing", false), prefs.getBoolean("freePhotomodeCamera", false),
                    prefs.getInt("graphicsPatches", 0));
            if (!settings.disableMotionBlur || readRenderOptions(context).fsrMode == 0) return settings;
            return new PerformanceSettings(settings.frameMode, settings.internalHeight, settings.outputHeight, false,
                    settings.variableFpsLimit, settings.disablePhotomodeProcessing, settings.freePhotomodeCamera,
                    settings.graphicsPatches);
        } catch (ClassCastException | IllegalArgumentException invalid) { return defaults(); }
    }

    void save(Context context) throws IOException {
        if (!context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putInt("frameMode", frameMode).putInt("internalHeight", internalHeight)
                .putInt("outputHeight", outputHeight).putBoolean("disableMotionBlur", disableMotionBlur)
                .putInt("variableFpsLimit", variableFpsLimit).putBoolean("disablePhotomodeProcessing", disablePhotomodeProcessing)
                .putBoolean("freePhotomodeCamera", freePhotomodeCamera).putInt("graphicsPatches", graphicsPatches).commit())
            throw new IOException("Não foi possível salvar as opções de desempenho");
    }

    /** Options that affect the prepared executable. */
    String compilerKey() {
        if (BuildConfig.CPU_AOT) return "android-runtime-profile-v1";
        int timingPatch = frameMode == VARIABLE ? UNLOCKED : frameMode;
        return new PerformanceSettings(timingPatch, internalHeight, outputHeight, disableMotionBlur, 60,
                disablePhotomodeProcessing, freePhotomodeCamera, graphicsPatches).preparationKey();
    }

    /** Complete profile that the runtime reads when starting a game. */
    String preparationKey() {
        return (graphicsPatches == 0 ? PATCH_SCHEMA : graphicsPatches > 7 ? EXTENDED_GRAPHICS_PATCH_SCHEMA : GRAPHICS_PATCH_SCHEMA)
                + "\nframe_mode=" + frameMode + "\ninternal_height=" + internalHeight
                + "\noutput_height=" + outputHeight + "\ndisable_motion_blur=" + (disableMotionBlur ? 1 : 0)
                + "\nvariable_fps_limit=" + variableFpsLimit
                + "\ndisable_photomode_processing=" + (disablePhotomodeProcessing ? 1 : 0)
                + "\nfree_photomode_camera=" + (freePhotomodeCamera ? 1 : 0) + "\n"
                + (graphicsPatches == 0 ? "" : "graphics_patches=" + graphicsPatches + "\n");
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
            boolean hasGraphics = GRAPHICS_PATCH_SCHEMA.equals(lines[0]) || EXTENDED_GRAPHICS_PATCH_SCHEMA.equals(lines[0]);
            if (lines.length != (legacy ? 5 : hasGraphics ? 9 : 8)
                    || (!legacy && !hasGraphics && !PATCH_SCHEMA.equals(lines[0])))
                throw new IllegalArgumentException();
            PerformanceSettings settings = new PerformanceSettings(option(lines[1], "frame_mode"),
                    option(lines[2], "internal_height"), option(lines[3], "output_height"),
                    booleanOption(lines[4], "disable_motion_blur"),
                    legacy ? 60 : option(lines[5], "variable_fps_limit"),
                    !legacy && booleanOption(lines[6], "disable_photomode_processing"),
                    !legacy && booleanOption(lines[7], "free_photomode_camera"),
                    hasGraphics ? option(lines[8], "graphics_patches") : 0);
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
    String frameLabel(Context context) {
        if (frameMode == VARIABLE) return context.getString(R.string.fps_variable_summary, variableFpsLimit)
                + (variableFpsLimit >= 90 ? " · experimental" : "");
        return context.getString(frameMode == ORIGINAL_30 ? R.string.fps_30
                : frameMode == FIXED_60 ? R.string.fps_60 : R.string.fps_unlocked);
    }

    String limitLabel() { return fpsLimit() == 0 ? "Desbloqueado" : fpsLimit() + " FPS"; }
    String internalLabel() { return resolutionLabel(internalHeight); }
    String outputLabel() { return resolutionLabel(outputHeight); }
    static String resolutionLabel(int height) { return (height * 16 / 9) + " × " + height; }
    String summary() { return frameLabel() + "\nInterna " + internalLabel() + " · saída " + outputLabel(); }
    String effectsSummary() {
        java.util.StringJoiner disabled = new java.util.StringJoiner(", ");
        if (hasPatch(PATCH_NO_SSR)) disabled.add("SSR");
        if (hasPatch(PATCH_NO_HEAT_HAZE)) disabled.add("miragem de calor");
        if (hasPatch(PATCH_NO_FXAA)) disabled.add("FXAA adicional");
        if (hasPatch(PATCH_NO_LENS_DUST)) disabled.add("poeira na lente");
        if (hasPatch(PATCH_NO_AO_VOLUMES)) disabled.add("volumes de oclusão ambiente");
        return "Desfoque de movimento e profundidade: " + (disableMotionBlur ? "desativados" : "originais")
                + (disabled.length() == 0 ? "" : "\nDesativados: " + disabled)
                + "\nModo foto: processamento " + (disablePhotomodeProcessing ? "reduzido" : "original")
                + " · câmera " + (freePhotomodeCamera ? "sem limites" : "original");
    }

    boolean hasPatch(int patch) { return (graphicsPatches & patch) != 0; }

    private static boolean contains(int[] values, int value) {
        for (int item : values) if (item == value) return true;
        return false;
    }

    private static AtomicFile hudFile(Context context) {
        return new AtomicFile(new File(context.getNoBackupFilesDir(), "performance-hud-mode"));
    }

    // Read in both the launcher and the separate runtime process.
    static final class Presentation {
        final int multiplier;
        final boolean alternate;
        Presentation(int multiplier, boolean alternate) {
            this.multiplier = multiplier >= 2 && multiplier <= 4 ? multiplier : 1;
            this.alternate = alternate;
        }
        private static AtomicFile file(Context c) {
            return new AtomicFile(new File(c.getNoBackupFilesDir(), "presentation-v1"));
        }
        static Presentation read(Context c) {
            try {
                byte[] b = file(c).readFully();
                if ((b.length == 2 || (b.length == 3 && b[2] == 2)) &&
                        b[0] >= 1 && b[0] <= 4 && (b[1] == 0 || b[1] == 1)) {
                    // Migrate old installs on read. Preserve ZeroFG and only honor
                    // alternation explicitly saved with the new reflection policy.
                    return new Presentation(b[0], b.length == 3 && b[1] == 1);
                }
            } catch (IOException ignored) {}
            return new Presentation(1, false);
        }
        void save(Context c) throws IOException {
            AtomicFile target = file(c);
            java.io.FileOutputStream stream = target.startWrite();
            try {
                stream.write(multiplier);
                stream.write(alternate ? 1 : 0);
                stream.write(2);
                target.finishWrite(stream);
            } catch (IOException e) {
                target.failWrite(stream);
                throw e;
            }
        }
    }

    static final class RenderOptions {
        // Preserve the persisted FSR 3.1 and JNI mode IDs; 1..4 are retired GSR presets.
        static final int FSR_NATIVE_AA = 5, FSR_PERFORMANCE = 8, LITE_GPU = 9, LITE_NPU = 10;

        static int canonicalFsrMode(int mode) {
            if (mode < 0 || mode > 14) throw new IllegalArgumentException("Modo de reconstrução inválido");
            return mode > 0 && mode < FSR_NATIVE_AA ? mode + FSR_NATIVE_AA - 1 : mode;
        }

        static int fsrSelection(int mode) {
            int canonical = canonicalFsrMode(mode);
            if (canonical >= LITE_GPU) return 5 + (canonical - LITE_GPU) % 2;
            return canonical == 0 ? 0 : canonical - FSR_NATIVE_AA + 1;
        }

        static int litePreset(int mode) {
            return mode < LITE_GPU ? 0 : (mode - LITE_GPU) / 2;
        }

        static int fsrModeForSelection(int position, int preset) {
            if (preset < 0 || preset > 2) throw new IllegalArgumentException("Lite preset");
            return fsrModeForSelection(position) + (position >= 5 ? 2 * preset : 0);
        }

        static int fsrModeForSelection(int position) {
            if (position < 0 || position > 6) throw new IllegalArgumentException("Modo de reconstrução inválido");
            return position == 0 ? 0 : position + FSR_NATIVE_AA - 1;
        }
        final boolean sceneVrs;
        final int fsrMode;
        final boolean alternateMirrorDraws;
        final boolean originalShadowCulling;
        final boolean originalObjectCulling;
        final boolean adpf, recordingAffinity;
        final int archivePatches;

        RenderOptions(boolean sceneVrs, int fsrMode, boolean alternateMirrorDraws, boolean originalShadowCulling) {
            this(sceneVrs, fsrMode, alternateMirrorDraws, originalShadowCulling, false, true, true);
        }

        RenderOptions(boolean sceneVrs, int fsrMode, boolean alternateMirrorDraws,
                      boolean originalShadowCulling, boolean adpf, boolean recordingAffinity,
                      boolean originalObjectCulling) {
            this(sceneVrs, fsrMode, alternateMirrorDraws, originalShadowCulling, adpf,
                    recordingAffinity, originalObjectCulling, 0);
        }

        RenderOptions(boolean sceneVrs, int fsrMode, boolean alternateMirrorDraws,
                      boolean originalShadowCulling, boolean adpf, boolean recordingAffinity,
                      boolean originalObjectCulling, int archivePatches) {
            if (archivePatches < 0 || archivePatches > 15)
                throw new IllegalArgumentException("Patches de corrida inválidos");
            this.archivePatches = archivePatches;
            this.sceneVrs = sceneVrs;
            this.fsrMode = canonicalFsrMode(fsrMode);
            this.alternateMirrorDraws = alternateMirrorDraws;
            this.originalShadowCulling = originalShadowCulling;
            this.originalObjectCulling = originalObjectCulling;
            this.adpf = adpf;
            this.recordingAffinity = recordingAffinity;
        }

        static String[] fsrLabels(Context context) {
            String[] labels = new String[7];
            labels[0] = context.getString(R.string.available_fsr_off);
            int[] presets = {R.string.available_fsr_native, R.string.available_fsr_quality,
                    R.string.available_fsr_balanced, R.string.available_fsr_performance};
            for (int i = 0; i < presets.length; ++i) {
                String preset = context.getString(presets[i]);
                labels[i + 1] = context.getString(R.string.fsr_option, "FSR 3.1", preset);
            }
            labels[5] = "FSR 4.1.2 Lite · GPU · 720p";
            labels[6] = "FSR 4.1.2 Lite · NPU · 720p";
            return labels;
        }

        static boolean fsrScalesScene(int mode) { return canonicalFsrMode(mode) > FSR_NATIVE_AA; }
        boolean fsrScalesScene() { return fsrScalesScene(fsrMode); }
    }

    private static AtomicFile renderOptionsFile(Context context) {
        return new AtomicFile(new File(context.getNoBackupFilesDir(), "performance-render-options"));
    }

    static RenderOptions readRenderOptions(Context context) {
        try {
            String value = new String(renderOptionsFile(context).readFully(), StandardCharsets.US_ASCII);
            boolean legacyMode = value.startsWith("fsr31:");
            if (value.matches("(?:fsr31:[01]:[0-5]|temp2:[01]:[0-9a-e])(:[01](:[01](:[01]:[01](:[01](:[0-9a-f])?)?)?)?)?"))
                return new RenderOptions(value.charAt(6) == '1',
                        legacyMode ? Math.min(value.charAt(8) - '0', 4)
                                : Character.digit(value.charAt(8),16),
                        value.length() >= 11 && value.charAt(10) == '1',
                        value.length() >= 13 && value.charAt(12) == '1',
                        value.length() >= 17 && value.charAt(14) == '1',
                        value.length() < 17 || value.charAt(16) == '1',
                        value.length() < 19 || value.charAt(18) == '1',
                        value.length() == 21 ? Character.digit(value.charAt(20), 16) : 0);
            if (value.matches("[01]:[012]")) return new RenderOptions(value.charAt(0) == '1', 0, false, false);
        } catch (IOException | RuntimeException missing) { /* Use the legacy VRS choice on upgrade. */ }
        AtomicFile legacy = new AtomicFile(new File(context.getNoBackupFilesDir(), "performance-scene-vrs"));
        try {
            return new RenderOptions(!"0".equals(new String(legacy.readFully(), StandardCharsets.US_ASCII)),
                    0, false, false);
        } catch (IOException | RuntimeException missing) { return new RenderOptions(true, 0, false, false); }
    }

    static void saveRenderOptions(Context context, RenderOptions options) throws IOException {
        AtomicFile file = renderOptionsFile(context);
        FileOutputStream output = null;
        try {
            output = file.startWrite();
            String value = "temp2:" + (options.sceneVrs ? "1:" : "0:") + Integer.toHexString(options.fsrMode)
                    + (options.alternateMirrorDraws ? ":1" : ":0") + (options.originalShadowCulling ? ":1" : ":0")
                    + (options.adpf ? ":1" : ":0") + (options.recordingAffinity ? ":1" : ":0")
                    + (options.originalObjectCulling ? ":1" : ":0")
                    + ":" + Integer.toHexString(options.archivePatches);
            output.write(value.getBytes(StandardCharsets.US_ASCII));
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
