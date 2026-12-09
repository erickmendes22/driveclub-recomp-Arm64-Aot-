package org.driveclub.port;

import android.graphics.Rect;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.test.InstrumentationTestCase;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.util.List;
import java.util.ArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;

/** Native-shaped samples are test-only; the real preview normally shows no frames. */
public final class PerformanceHudTest extends InstrumentationTestCase {
    private PerformanceTestSupport ui;
    @Override protected void setUp() throws Exception { super.setUp(); ui = new PerformanceTestSupport(getInstrumentation()); }
    @Override protected void tearDown() throws Exception { try { ui.close(); } finally { super.tearDown(); } }

    public void testMeasuredFramesWarmupStallRecoveryAndInvalidSnapshot() throws Exception {
        AtomicReference<double[]> input = new AtomicReference<>();
        AtomicLong clock = new AtomicLong(1000);
        ui.onUi(() -> {
            android.content.Context localized = AppLanguage.wrap(getInstrumentation().getTargetContext());
            PerformanceHud hud = new PerformanceHud(localized, input::get, clock::get);
            hud.refresh();
            assertTrue(hud.summary().contains("— FPS"));
            assertTrue(hud.summary().contains("Aguardando frames"));
            input.set(sample(1, 0, -1, 1, 1)); hud.refresh();
            assertTrue("One frame cannot establish an interval", hud.summary().contains("— FPS"));
            input.set(sample(31, 29.8, 33.6, 4, 1)); hud.refresh();
            assertTrue(hud.summary().contains("29,8 FPS"));
            assertTrue(hud.summary().contains("33,6 ms entre frames"));
            assertEquals("Compact HUD keeps FPS and interval on one line, as in the other ports",
                    "30 FPS   33,6 ms", visibleText(hud));
            assertFalse(hud.summary().contains("1920 × 1080"));
            assertFalse(hud.summary().contains("Limite configurado"));
            assertFalse(hud.summary().contains("RAM"));
            clock.addAndGet(1200); hud.refresh();
            assertTrue("A frozen source must not keep displaying its previous FPS", hud.summary().contains("0,0 FPS"));
            assertTrue(hud.summary().contains("Sem frames há 1,2 s"));
            assertFalse(hud.summary().contains("29,8 FPS"));
            assertFalse(hud.summary().contains("33,6 ms entre frames"));
            assertEquals("A stopped renderer must clear both visible measurements", "0 FPS   — ms", visibleText(hud));
            input.set(sample(32, 12.5, 80, 2, 1)); hud.refresh();
            assertTrue(hud.summary().contains("12,5 FPS"));
            hud.setMode(PerformanceSettings.HUD_DETAILED);
            hud.refresh();
            String estimated = visibleText(hud);
            assertTrue(estimated, estimated.contains("CPU 36%"));
            assertTrue(estimated, estimated.contains("GPU ~72%"));
            assertTrue(estimated, estimated.contains("RAM 512 MiB"));
            assertTrue(hud.summary().contains("GPU estimada pela fila Vulkan"));
            assertFalse(hud.summary().contains("1920 × 1080"));
            input.get()[8] = -1; input.get()[9] = Double.NaN; input.get()[11] = 0;
            hud.refresh();
            String measured = visibleText(hud);
            assertTrue(measured, measured.contains("CPU —"));
            assertTrue(measured, measured.contains("GPU 72%"));
            assertTrue(measured, measured.contains("RAM —"));
            assertFalse(hud.summary().contains("GPU estimada"));
            input.get()[0] = 3; hud.refresh();
            assertTrue("Unknown schemas must be distinguished from game startup", hud.summary().contains("FPS indisponível"));
            input.set(new double[]{1, 2, 60}); hud.refresh();
            assertTrue(hud.summary().contains("FPS indisponível"));
            input.set(sample(40, Double.NaN, 16, 2, 1)); hud.refresh();
            assertTrue("Non-finite rates are not measurements", hud.summary().contains("FPS indisponível"));

            AtomicBoolean unavailable = new AtomicBoolean(true);
            List<String> diagnostics = new ArrayList<>();
            PerformanceHud recovering = new PerformanceHud(localized, () -> {
                if (unavailable.get()) throw new UnsatisfiedLinkError("instrumentation only");
                return sample(80, 40, 25, 1, 1);
            }, clock::get);
            recovering.setDiagnosticListener(diagnostics::add);
            recovering.refresh(); recovering.refresh();
            assertEquals("Native lookup errors must be visible, not an endless startup state",
                    "FPS indisponível", visibleText(recovering));
            assertEquals("A persistent failure must not flood the log", 1, diagnostics.size());
            assertTrue(diagnostics.get(0).contains("UnsatisfiedLinkError"));
            unavailable.set(false); recovering.refresh();
            assertEquals("40 FPS   25,0 ms", visibleText(recovering));
            assertTrue(diagnostics.toString().contains("Consulta de FPS recuperada"));
        });
    }

    public void testScheduledSamplingHiddenDetachRestartAndStall() throws Exception {
        ControlsPreviewActivity preview = ui.launch(true);
        PerformanceHud hud = preview.getPerformanceHud();
        FrameLayout root = (FrameLayout) hud.getParent();
        AtomicReference<double[]> input = new AtomicReference<>(sample(100, 43.2, 23.1, 1, 1));
        AtomicInteger reads = new AtomicInteger();
        AtomicReference<CountDownLatch> heartbeat = new AtomicReference<>();
        CountDownLatch first = new CountDownLatch(2);
        ui.onUi(() -> {
            hud.stop();
            preview.setPerformanceSource(() -> {
                reads.incrementAndGet();
                CountDownLatch expected = heartbeat.get();
                if (expected != null) expected.countDown();
                return input.get();
            });
            reads.set(0); heartbeat.set(first);
            hud.start(); // Only the real scheduled poll may consume the following samples.
        });
        assertTrue("Attached preview must schedule JNI-shaped samples without manual refresh", first.await(5, TimeUnit.SECONDS));
        ui.onUi(() -> assertEquals("43 FPS   23,1 ms", visibleText(hud)));

        AtomicInteger hiddenReads = new AtomicInteger();
        ui.onUi(() -> { hud.setMode(PerformanceSettings.HUD_HIDDEN); hiddenReads.set(reads.get()); });
        waitUiDelay(600);
        assertEquals("Hidden overlay must stop polling", hiddenReads.get(), reads.get());
        CountDownLatch shown = new CountDownLatch(2);
        ui.onUi(() -> {
            input.set(sample(200, 50, 20, 1, 1)); heartbeat.set(shown);
            hud.setMode(PerformanceSettings.HUD_COMPACT);
        });
        assertTrue("Showing the HUD must restart sampling", shown.await(5, TimeUnit.SECONDS));
        ui.onUi(() -> assertEquals("50 FPS   20,0 ms", visibleText(hud)));

        AtomicInteger detachedReads = new AtomicInteger();
        ui.onUi(() -> { root.removeView(hud); detachedReads.set(reads.get()); });
        waitUiDelay(600);
        assertEquals("Detached overlay must not keep a polling callback", detachedReads.get(), reads.get());
        CountDownLatch attached = new CountDownLatch(2);
        ui.onUi(() -> {
            input.set(sample(300, 30, 33.3, 1, 1)); heartbeat.set(attached);
            root.addView(hud);
        });
        assertTrue("Reattaching a live HUD must resume sampling", attached.await(5, TimeUnit.SECONDS));
        ui.onUi(() -> assertEquals("30 FPS   33,3 ms", visibleText(hud)));
        // A source that keeps returning an old positive FPS must be detected by
        // the scheduled UI path too, even if native frame_age_ms never changes.
        waitUiDelay(1250);
        ui.onUi(() -> assertEquals("0 FPS   — ms", visibleText(hud)));

        CountDownLatch resumed = new CountDownLatch(2);
        ui.onUi(() -> {
            hud.stop();
            assertEquals("— FPS   — ms", visibleText(hud));
            input.set(sample(400, 60, 16.7, 1, 1)); heartbeat.set(resumed);
            hud.start();
        });
        assertTrue("The activity stop/start path must recover sampling", resumed.await(5, TimeUnit.SECONDS));
        ui.onUi(() -> assertEquals("60 FPS   16,7 ms", visibleText(hud)));
    }

    public void testPreviewModesCutoutLayoutAndTouchesReachThePad() throws Exception {
        ControlsPreviewActivity preview = ui.launch(true);
        PerformanceHud hud = preview.getPerformanceHud();
        RacingControls controls = preview.getControls();
        FrameLayout root = (FrameLayout) controls.getParent();
        ui.onUi(() -> {
            assertTrue("The shipped preview has no fabricated native samples", hud.summary().contains("— FPS"));
            assertEquals("— FPS   — ms", visibleText(hud));
            float density = hud.getResources().getDisplayMetrics().density;
            assertTrue("The compact readout must remain a thin strip", hud.getHeight() <= 42 * density);
            Button back = button(root, "‹"), toggle = button(root, "HUD");
            assertNotNull(back); assertNotNull(toggle);
            assertEquals("Toolbar actions must align by their targets, not their different text baselines",
                    back.getTop(), toggle.getTop());
            for (Button action : new Button[]{back, toggle}) {
                assertNotNull(action.getLayout());
                assertEquals("Toolbar labels must never wrap", 1, action.getLayout().getLineCount());
                assertEquals("Toolbar labels must remain complete", 0, action.getLayout().getEllipsisCount(0));
                assertTrue("Theme or drawable padding must not clip the button text horizontally",
                        action.getLayout().getLineWidth(0) <= action.getWidth()
                                - action.getCompoundPaddingLeft() - action.getCompoundPaddingRight() + 1);
                assertTrue("Theme or drawable padding must not clip the button text vertically",
                        action.getLayout().getHeight() <= action.getHeight()
                                - action.getCompoundPaddingTop() - action.getCompoundPaddingBottom());
            }
            preview.setPerformanceSource(() -> sample(600, 59.8, 16.7, 2, 1));
            hud.stop(); // Freeze only the test scheduler; explicit refresh still exercises native-shaped data.
            hud.refresh();
            assertEquals(PerformanceSettings.HUD_COMPACT, hud.getMode());
            toggle.performClick();
            assertEquals(PerformanceSettings.HUD_DETAILED, hud.getMode());
            root.setPadding(48, 12, 32, 0); // Simulated asymmetric cutout, using actual View layout.
        });
        ui.awaitLayout(hud);
        ui.onUi(() -> {
            Rect panel = new Rect(hud.getLeft(), hud.getTop(), hud.getRight(), hud.getBottom());
            Rect topButtons = controls.getTopControlsBounds(); topButtons.offset(controls.getLeft(), controls.getTop());
            assertFalse("The HUD must leave Options/Menu visible", Rect.intersects(panel, topButtons));
            assertTrue("The HUD must stay inside the cutout-safe content", panel.left >= root.getPaddingLeft()
                    && panel.right <= root.getWidth() - root.getPaddingRight() && panel.top >= root.getPaddingTop());
            assertTrue(hud.getWidth() > 100);
            assertTrue("Details must not expand back into a large dashboard",
                    hud.getHeight() <= 112 * hud.getResources().getDisplayMetrics().density);
        });
        ui.screenshot("hud-detailed-test.png");
        ui.onUi(() -> {
            Button toggle = button(root, "HUD"); toggle.performClick();
            assertEquals(View.GONE, hud.getVisibility());
            toggle.performClick();
            assertEquals(View.VISIBLE, hud.getVisibility());
            assertEquals(PerformanceSettings.HUD_COMPACT, hud.getMode());
            // Place the informational view over a real pedal to test touch pass-through,
            // rather than merely asserting a View flag.
            List<AccessibilityNodeInfo> nodes = controls.getAccessibilityNodeProvider()
                    .findAccessibilityNodeInfosByText("Acelerar (R2)", View.NO_ID);
            assertEquals(1, nodes.size());
            Rect pedal = new Rect(); nodes.get(0).getBoundsInParent(pedal); nodes.get(0).recycle();
            int x = controls.getLeft() + pedal.centerX(), y = controls.getTop() + pedal.centerY();
            hud.layout(x - 40, y - 40, x + 40, y + 40);
            long now = SystemClock.uptimeMillis();
            MotionEvent down = MotionEvent.obtain(now, now, MotionEvent.ACTION_DOWN, x, y, 0);
            try { assertTrue(root.dispatchTouchEvent(down)); }
            finally { down.recycle(); }
            assertTrue("The actual pad must receive a press through the HUD", controls.getState().r2 > .99f);
            MotionEvent up = MotionEvent.obtain(now, now + 10, MotionEvent.ACTION_UP, x, y, 0);
            try { root.dispatchTouchEvent(up); }
            finally { up.recycle(); }
            assertEquals(0f, controls.getState().r2, 0f);
        });
    }

    private static double[] sample(long count, double fps, double meanMs, double age, int state) {
        return new double[]{2, count, fps, meanMs, age, 1920, 1080, state, 512d * 1024 * 1024, 36, 72, 1};
    }
    private static void waitUiDelay(long delayMs) throws Exception {
        CountDownLatch done = new CountDownLatch(1);
        Handler main = new Handler(Looper.getMainLooper());
        Runnable complete = done::countDown;
        assertTrue(main.postDelayed(complete, delayMs));
        try { assertTrue("UI scheduler must remain responsive", done.await(5, TimeUnit.SECONDS)); }
        finally { main.removeCallbacks(complete); }
    }
    private static String visibleText(View view) {
        if (view.getVisibility() != View.VISIBLE) return "";
        if (view instanceof TextView) return ((TextView) view).getText().toString();
        StringBuilder text = new StringBuilder();
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            String child = visibleText(((ViewGroup) view).getChildAt(i));
            if (child.isEmpty()) continue;
            if (text.length() != 0) text.append('\n');
            text.append(child);
        }
        return text.toString();
    }
    private static Button button(View view, String text) {
        if (view instanceof Button && text.contentEquals(((Button) view).getText())) return (Button) view;
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            Button found = button(((ViewGroup) view).getChildAt(i), text); if (found != null) return found;
        }
        return null;
    }
}
