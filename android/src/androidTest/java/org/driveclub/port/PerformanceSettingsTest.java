package org.driveclub.port;

import android.app.AlertDialog;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.graphics.Rect;
import android.test.InstrumentationTestCase;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import android.widget.CheckBox;
import android.widget.RadioButton;
import android.widget.Spinner;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.HashSet;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import java.util.stream.Stream;

/** All persistence uses a unique private namespace, never the user's selected game or settings. */
public final class PerformanceSettingsTest extends InstrumentationTestCase {
    private Path sandbox;
    private IsolatedContext context;
    private PerformanceTestSupport ui;
    private AlertDialog dialog;

    @Override protected void setUp() throws Exception {
        super.setUp();
        Context target = getInstrumentation().getTargetContext();
        sandbox = Files.createTempDirectory(target.getCacheDir().toPath(), "driveclub-performance-test-");
        context = new IsolatedContext(target, sandbox);
        ui = new PerformanceTestSupport(getInstrumentation());
    }

    @Override protected void tearDown() throws Exception {
        try {
            if (dialog != null) ui.onUi(() -> dialog.dismiss());
            if (ui != null) ui.close();
            if (context != null) for (String name : context.preferences) context.getBaseContext().deleteSharedPreferences(name);
            if (sandbox != null) try (Stream<Path> tree = Files.walk(sandbox)) {
                for (Path item : (Iterable<Path>) tree.sorted(Comparator.reverseOrder())::iterator) Files.delete(item);
            }
        } finally { super.tearDown(); }
    }

    public void testSavedPatchSnapshotAndGenerationIdentityExcludeHudMode() throws Exception {
        PerformanceSettings original = PerformanceSettings.read(context);
        assertTrue(original.samePatches(PerformanceSettings.defaults()));
        PerformanceSettings selected = new PerformanceSettings(PerformanceSettings.FIXED_60, 720, 720, true);
        selected.save(context);
        assertTrue(selected.samePatches(PerformanceSettings.read(context)));
        Files.write(context.getNoBackupFilesDir().toPath().resolve("performance-scene-vrs"),
                "0".getBytes(StandardCharsets.US_ASCII));
        assertFalse(PerformanceSettings.readRenderOptions(context).sceneVrs);
        assertEquals(0, PerformanceSettings.readRenderOptions(context).fsrMode);
        Files.write(context.getNoBackupFilesDir().toPath().resolve("performance-render-options"),
                "0:2".getBytes(StandardCharsets.US_ASCII));
        assertFalse(PerformanceSettings.readRenderOptions(context).sceneVrs);
        assertEquals(0, PerformanceSettings.readRenderOptions(context).fsrMode);
        Files.write(context.getNoBackupFilesDir().toPath().resolve("performance-render-options"),
                "fsr31:0:5".getBytes(StandardCharsets.US_ASCII));
        assertFalse(PerformanceSettings.readRenderOptions(context).sceneVrs);
        assertEquals(4, PerformanceSettings.readRenderOptions(context).fsrMode);
        assertFalse(PerformanceSettings.readRenderOptions(context).alternateMirrorDraws);
        assertFalse(PerformanceSettings.readRenderOptions(context).originalShadowCulling);
        Files.write(context.getNoBackupFilesDir().toPath().resolve("performance-render-options"),
                "fsr31:1:4:1".getBytes(StandardCharsets.US_ASCII));
        assertTrue(PerformanceSettings.readRenderOptions(context).alternateMirrorDraws);
        assertFalse(PerformanceSettings.readRenderOptions(context).originalShadowCulling);
        PerformanceSettings.saveRenderOptions(context, new PerformanceSettings.RenderOptions(true, 4, true, true));
        assertTrue(PerformanceSettings.readRenderOptions(context).sceneVrs);
        assertEquals(4, PerformanceSettings.readRenderOptions(context).fsrMode);
        assertTrue(PerformanceSettings.readRenderOptions(context).alternateMirrorDraws);
        assertTrue(PerformanceSettings.readRenderOptions(context).originalShadowCulling);
        assertTrue(PerformanceSettings.readRenderOptions(context).originalObjectCulling);
        assertTrue(PerformanceSettings.readRenderOptions(context).fsrScalesScene());
        Files.write(context.getNoBackupFilesDir().toPath().resolve("performance-render-options"),
                "fsr31:1:4:1:1:1:0".getBytes(StandardCharsets.US_ASCII));
        PerformanceSettings.RenderOptions upgraded = PerformanceSettings.readRenderOptions(context);
        assertTrue(upgraded.originalObjectCulling);
        assertTrue(upgraded.adpf);
        assertFalse(upgraded.recordingAffinity);
        assertEquals(0, upgraded.archivePatches);
        PerformanceSettings.saveRenderOptions(context,
                new PerformanceSettings.RenderOptions(true, 4, true, true, true, false, false,
                        ArchiveQuality.MIRROR_LOD | ArchiveQuality.LOCAL_SPOTS));
        PerformanceSettings.RenderOptions comparison = PerformanceSettings.readRenderOptions(context);
        assertFalse(comparison.originalObjectCulling);
        assertTrue(comparison.originalShadowCulling);
        assertTrue(comparison.alternateMirrorDraws);
        assertTrue(comparison.adpf);
        assertFalse(comparison.recordingAffinity);
        assertEquals(4, comparison.fsrMode);
        assertEquals(ArchiveQuality.MIRROR_LOD | ArchiveQuality.LOCAL_SPOTS, comparison.archivePatches);
        assertEquals("An earlier preparation snapshot stays immutable", 1080, original.internalHeight);
        Path generation = generation();
        Files.write(generation.resolve("work/prep/android-options.txt"), selected.preparationKey().getBytes(StandardCharsets.US_ASCII));
        assertTrue(LocalGame.complete(generation, selected));
        assertTrue(selected.samePatches(PerformanceSettings.readPrepared(generation)));
        assertFalse("A different frame patch must invalidate the cached generation",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.ORIGINAL_30, 720, 720, true)));
        assertFalse("A different internal resolution must invalidate the cached generation",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.FIXED_60, 900, 720, true)));
        assertFalse("A different output resolution must invalidate the cached generation",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.FIXED_60, 720, 1080, true)));
        assertFalse("A different blur patch must invalidate the cached generation",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.FIXED_60, 720, 720, false)));
        assertFalse("Changing the variable limit invalidates the complete option identity",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.FIXED_60, 720, 720, true, 45, false, false)));
        assertFalse("Photomode processing must invalidate the cached generation",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.FIXED_60, 720, 720, true, 60, true, false)));
        assertFalse("Photomode camera must invalidate the cached generation",
                LocalGame.complete(generation, new PerformanceSettings(PerformanceSettings.FIXED_60, 720, 720, true, 60, false, true)));
        PerformanceSettings.saveHudMode(context, PerformanceSettings.HUD_HIDDEN);
        IsolatedContext freshReader = new IsolatedContext(getInstrumentation().getTargetContext(), sandbox);
        assertEquals("The HUD file is re-read by another context/process", PerformanceSettings.HUD_HIDDEN,
                PerformanceSettings.readHudMode(freshReader));
        assertTrue("Changing only the HUD does not require recompiling game patches", LocalGame.complete(generation, selected));
    }

    public void testLegacyPreferencesAndV1MarkersMigrateWithoutChangingSelectedPatches() throws Exception {
        SharedPreferences prefs = context.getSharedPreferences("performance-settings", Context.MODE_PRIVATE);
        for (int mode : new int[]{PerformanceSettings.ORIGINAL_30, PerformanceSettings.FIXED_60, PerformanceSettings.UNLOCKED}) {
            assertTrue(prefs.edit().clear().putInt("frameMode", mode).putInt("internalHeight", 900)
                    .putInt("outputHeight", 720).putBoolean("disableMotionBlur", true).commit());
            PerformanceSettings selected = PerformanceSettings.read(context);
            assertEquals(mode, selected.frameMode);
            assertEquals(900, selected.internalHeight);
            assertEquals(720, selected.outputHeight);
            assertTrue(selected.disableMotionBlur);
            assertEquals(60, selected.variableFpsLimit);
            assertFalse(selected.disablePhotomodeProcessing);
            assertFalse(selected.freePhotomodeCamera);
            String legacy = "android-patches-v1\nframe_mode=" + mode
                    + "\ninternal_height=900\noutput_height=720\ndisable_motion_blur=1\n";
            PerformanceSettings migrated = PerformanceSettings.parse(legacy);
            assertTrue(selected.samePatches(migrated));
            assertTrue(migrated.preparationKey().startsWith("android-patches-v2\n"));
            assertTrue(migrated.samePatches(PerformanceSettings.parse(migrated.preparationKey())));
            Path generation = generation();
            Files.write(generation.resolve("work/prep/android-options.txt"), legacy.getBytes(StandardCharsets.US_ASCII));
            assertTrue("A legacy marker still describes its original applied profile", LocalGame.complete(generation, selected));
            assertFalse("A new camera option cannot reuse a legacy generation", LocalGame.complete(generation,
                    new PerformanceSettings(mode, 900, 720, true, 60, false, true)));
            migrated.save(context);
            assertTrue(selected.samePatches(PerformanceSettings.read(context)));
        }
        PerformanceSettings variable = new PerformanceSettings(PerformanceSettings.VARIABLE, 720, 720, true, 45, true, true);
        assertEquals("android-patches-v2\nframe_mode=3\ninternal_height=720\noutput_height=720\ndisable_motion_blur=1\n"
                + "variable_fps_limit=45\ndisable_photomode_processing=1\nfree_photomode_camera=1\n", variable.preparationKey());
        assertEquals(45, variable.fpsLimit());
        assertTrue(variable.samePatches(PerformanceSettings.parse(variable.preparationKey())));
        try {
            PerformanceSettings.parse("android-patches-v1\nframe_mode=3\ninternal_height=1080\noutput_height=1080\ndisable_motion_blur=0\n");
            fail("V1 cannot describe a variable FPS cap");
        } catch (IOException expected) { /* Only v2 contains a matching host cap. */ }
    }

    public void testMissingOrMalformedMarkersNeverReuseAnOldPreparation() throws Exception {
        Path generation = generation();
        assertFalse("An old generation without an options marker must be rebuilt",
                LocalGame.complete(generation, PerformanceSettings.defaults()));
        Path marker = generation.resolve("work/prep/android-options.txt");
        String canonical = PerformanceSettings.defaults().preparationKey();
        for (String corrupt : new String[]{canonical.replace("frame_mode=0", "frame_mode=8"),
                canonical.replace("internal_height=1080", "internal_height=333"),
                canonical.replace("disable_motion_blur=0", "disable_motion_blur=2"),
                canonical.replace("variable_fps_limit=60", "variable_fps_limit=0"),
                canonical.replace("variable_fps_limit=60", "variable_fps_limit=1000"),
                canonical.replace("disable_photomode_processing=0", "disable_photomode_processing=-1"),
                canonical.replace("free_photomode_camera=0", "free_photomode_camera=2"),
                canonical + "unrecognized=1\n", "android-patches-v0\n"}) {
            Files.write(marker, corrupt.getBytes(StandardCharsets.US_ASCII));
            assertFalse("Malformed/unknown options are not a valid generation", LocalGame.complete(generation, PerformanceSettings.defaults()));
            try { PerformanceSettings.readPrepared(generation); fail("The runtime must not silently substitute defaults"); }
            catch (IOException expected) { /* No applied configuration can be inferred from a bad marker. */ }
        }
        context.getSharedPreferences("performance-settings", Context.MODE_PRIVATE).edit().putInt("internalHeight", 1).commit();
        assertTrue("A corrupt preference falls back to validated defaults", PerformanceSettings.defaults().samePatches(PerformanceSettings.read(context)));
        Files.write(context.getNoBackupFilesDir().toPath().resolve("performance-hud-mode"), "999".getBytes(StandardCharsets.US_ASCII));
        assertEquals(PerformanceSettings.HUD_COMPACT, PerformanceSettings.readHudMode(context));

        // A Java progress failure must cross the real JNI bridge unchanged, before
        // any guest input is read; CheckJNI catches further calls with a pending exception.
        System.loadLibrary("driveclub_android");
        java.lang.reflect.Method prepare = LocalGame.class.getDeclaredMethod("prepareNative", String.class,
                int.class, int.class, int.class, boolean.class, int.class, boolean.class, boolean.class,
                int.class, LocalGame.Progress.class);
        prepare.setAccessible(true);
        IllegalStateException expected = new IllegalStateException("test progress failure");
        LocalGame.Progress rejected = (stage, message) -> { throw expected; };
        try {
            prepare.invoke(null, Files.createDirectory(sandbox.resolve("empty-prepare")).toString(),
                    0, 1080, 1080, false, 60, false, false, 0, rejected);
            fail("A progress callback exception must not be swallowed");
        } catch (java.lang.reflect.InvocationTargetException failure) {
            assertSame("JNI must preserve the original Java exception", expected, failure.getCause());
        }
        assertFalse("A callback failure must not publish a preparation",
                Files.exists(sandbox.resolve("empty-prepare/work/prep/android-options.txt")));
    }

    public void testRealSettingsEditorAppliesVariableAndPhotomodeChoicesAndCancelKeepsSelection() throws Exception {
        ControlsPreviewActivity activity = ui.launch(false);
        AtomicReference<PerformanceSettings> applied = new AtomicReference<>();
        CountDownLatch applyDelivered = new CountDownLatch(1);
        CountDownLatch applyDismissed = new CountDownLatch(1);
        AtomicReference<ScrollView> formScroll = new AtomicReference<>();
        AtomicReference<CheckBox> cameraControl = new AtomicReference<>();
        ui.onUi(() -> {
            dialog = PerformanceSettingsDialog.create(activity, PerformanceSettings.defaults(), selected -> {
                applied.set(selected);
                applyDelivered.countDown();
            });
            dialog.setOnDismissListener(ignored -> applyDismissed.countDown());
            dialog.show();
            View root = dialog.getWindow().getDecorView();
            RadioButton fixed = find(root, RadioButton.class, "60 FPS · cadência fixa");
            assertNotNull(fixed); fixed.performClick();
            Spinner limit = findDescription(root, "Selecionar limite do modo variável");
            assertNotNull(limit); assertEquals(5, limit.getCount()); assertFalse(limit.isEnabled());
            RadioButton variable = find(root, RadioButton.class, "FPS variável · limite ajustável");
            assertNotNull(variable); variable.performClick();
            assertTrue(limit.isEnabled());
            limit.setSelection(4);
            fixed.performClick(); assertFalse(limit.isEnabled());
            variable.performClick(); assertTrue(limit.isEnabled());
            assertEquals("Switching timing modes preserves the selected cap", 4, limit.getSelectedItemPosition());
            assertNotNull("High variable limits show the experimental camera/replay warning", find(root, TextView.class,
                    "Experimental: 90 e 120 FPS podem afetar câmera, replays e temporização. "
                    + "A simulação acompanha o tempo dos quadros até o limite escolhido. Quedas prolongadas abaixo de 30 FPS ainda podem deixar o jogo lento."));
            Spinner internal = findDescription(root, "Selecionar resolução interna");
            Spinner output = findDescription(root, "Selecionar resolução de saída do jogo");
            assertNotNull(internal); assertNotNull(output);
            assertEquals(4, internal.getCount()); assertEquals(2, output.getCount());
            internal.setSelection(1); output.setSelection(0);
            CheckBox blur = find(root, CheckBox.class, "Desativar desfoque de movimento e de profundidade");
            assertNotNull(blur); blur.setChecked(true);
            assertEquals(5, findDescription(root, "Selecionar modo FSR").getCount());
            CheckBox reflections = find(root, CheckBox.class, "Desativar reflexos em espaço de tela (SSR)");
            CheckBox extraFxaa = find(root, CheckBox.class, "Desativar o passe adicional de FXAA");
            assertFalse(reflections.isChecked()); assertFalse(extraFxaa.isChecked());
            reflections.setChecked(true); extraFxaa.setChecked(true);
            CheckBox lensDust = find(root, CheckBox.class, "Desativar poeira na lente");
            CheckBox aoVolumes = find(root, CheckBox.class, "Desativar volumes de oclusão ambiente");
            assertFalse(lensDust.isChecked()); assertFalse(aoVolumes.isChecked());
            lensDust.setChecked(true); aoVolumes.setChecked(true);
            CheckBox processing = find(root, CheckBox.class, "Modo foto: desativar processamento adicional");
            CheckBox camera = find(root, CheckBox.class, "Modo foto: liberar limites da câmera");
            assertNotNull(processing); assertNotNull(camera);
            assertFalse("The new processing patch is opt-in", processing.isChecked());
            assertFalse("The new camera patch is opt-in", camera.isChecked());
            processing.setChecked(true); camera.setChecked(true);
            cameraControl.set(camera);
            // AlertDialog also contains a hidden ScrollView for its standard
            // message. Follow the real option's parents to select our form.
            formScroll.set(scrollAncestor(camera));
            assertNotNull(formScroll.get());
            assertNull("Changing controls alone must not save patches", applied.get());
        });
        ui.awaitLayout(formScroll.get());
        ui.onUi(() -> {
            formScroll.get().setSmoothScrollingEnabled(false);
            assertTrue("The editor scrolls to its additional options", formScroll.get().fullScroll(View.FOCUS_DOWN));
            assertTrue("The photomode control is visible after scrolling", cameraControl.get().getGlobalVisibleRect(new Rect()));
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).performClick();
        });
        // AlertDialog posts its listener/dismiss messages. Returning from the UI
        // operation above does not mean either message has been delivered yet.
        assertTrue("Apply must deliver its selected settings within 10 seconds", applyDelivered.await(10, TimeUnit.SECONDS));
        assertTrue("The applied editor must close within 10 seconds", applyDismissed.await(10, TimeUnit.SECONDS));
        assertNotNull("The Apply callback must contain a settings snapshot", applied.get());
        PerformanceSettings expected = new PerformanceSettings(PerformanceSettings.VARIABLE, 720, 720, true, 120, true, true,
                PerformanceSettings.PATCH_NO_SSR | PerformanceSettings.PATCH_NO_FXAA
                        | PerformanceSettings.PATCH_NO_LENS_DUST | PerformanceSettings.PATCH_NO_AO_VOLUMES);
        assertTrue(expected.samePatches(applied.get()));
        applied.get().save(context);
        assertTrue(expected.samePatches(PerformanceSettings.read(context)));
        assertTrue(expected.samePatches(PerformanceSettings.parse(expected.preparationKey())));
        AtomicReference<PerformanceSettings> cancelledApply = new AtomicReference<>();
        CountDownLatch cancelDismissed = new CountDownLatch(1);
        ui.onUi(() -> {
            dialog = PerformanceSettingsDialog.create(activity, expected, cancelledApply::set);
            dialog.setOnDismissListener(ignored -> cancelDismissed.countDown());
            dialog.show();
            View root = dialog.getWindow().getDecorView();
            assertEquals(4, findDescription(root, "Selecionar limite do modo variável").getSelectedItemPosition());
            assertTrue(find(root, CheckBox.class, "Modo foto: desativar processamento adicional").isChecked());
            assertTrue(find(root, CheckBox.class, "Modo foto: liberar limites da câmera").isChecked());
            RadioButton unlocked = find(dialog.getWindow().getDecorView(), RadioButton.class, "Desbloqueado · experimental");
            assertNotNull(unlocked); unlocked.performClick();
            assertNotNull("Experimental timing consequences must remain visible in the editor", find(dialog.getWindow().getDecorView(),
                    TextView.class, "Experimental: pode afetar câmera, replays e temporização, sobretudo acima de 120 FPS."));
            dialog.getButton(AlertDialog.BUTTON_NEGATIVE).performClick();
        });
        assertTrue("Cancel must finish dismissing the editor within 10 seconds", cancelDismissed.await(10, TimeUnit.SECONDS));
        assertNull("Cancel must not deliver an Apply callback", cancelledApply.get());
        assertTrue(expected.samePatches(PerformanceSettings.read(context)));
    }

    private Path generation() throws IOException {
        Path generation = Files.createTempDirectory(sandbox, "generation-");
        Path prep = Files.createDirectories(generation.resolve("work/prep"));
        for (String name : new String[]{"boot-linked.bin", "content.bin", "patches.bin"}) Files.write(prep.resolve(name), new byte[0]);
        Files.write(Files.createDirectories(generation.resolve("update/sce_sys")).resolve("param.sfo"), new byte[0]);
        return generation;
    }

    private static <T extends TextView> T find(View view, Class<T> type, String text) {
        if (type.isInstance(view) && text.contentEquals(((TextView) view).getText())) return type.cast(view);
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            T found = find(((ViewGroup) view).getChildAt(i), type, text); if (found != null) return found;
        }
        return null;
    }
    private static Spinner findDescription(View view, String text) {
        if (view instanceof Spinner && text.contentEquals(view.getContentDescription())) return (Spinner) view;
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            Spinner found = findDescription(((ViewGroup) view).getChildAt(i), text); if (found != null) return found;
        }
        return null;
    }

    private static ScrollView scrollAncestor(View view) {
        for (ViewParent parent = view.getParent(); parent != null; parent = parent.getParent())
            if (parent instanceof ScrollView) return (ScrollView) parent;
        return null;
    }

    private static final class IsolatedContext extends ContextWrapper {
        final Path root;
        final String namespace = "performance-test-" + UUID.randomUUID() + "-";
        final Set<String> preferences = new HashSet<>();
        IsolatedContext(Context base, Path root) { super(base); this.root = root; }
        @Override public Context getApplicationContext() { return this; }
        @Override public File getNoBackupFilesDir() {
            try { return Files.createDirectories(root.resolve("private")).toFile(); }
            catch (IOException failure) { throw new IllegalStateException(failure); }
        }
        @Override public SharedPreferences getSharedPreferences(String name, int mode) {
            String scoped = namespace + name; preferences.add(scoped);
            return getBaseContext().getSharedPreferences(scoped, mode);
        }
    }
}
