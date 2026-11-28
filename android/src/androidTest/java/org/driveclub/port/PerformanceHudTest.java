package org.driveclub.port;

import android.graphics.Rect;
import android.os.SystemClock;
import android.test.InstrumentationTestCase;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.Button;
import android.widget.FrameLayout;
import java.util.List;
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
            PerformanceHud hud = new PerformanceHud(getInstrumentation().getTargetContext(), input::get,
                    new PerformanceSettings(PerformanceSettings.FIXED_60, 540, 720, true), clock::get);
            hud.refresh();
            assertTrue(hud.summary().contains("— FPS"));
            assertTrue(hud.summary().contains("Aguardando frames"));
            input.set(sample(1, 0, -1, 1, 1)); hud.refresh();
            assertTrue("One frame cannot establish an interval", hud.summary().contains("— FPS"));
            input.set(sample(31, 29.8, 33.6, 4, 1)); hud.refresh();
            assertTrue(hud.summary().contains("29,8 FPS"));
            assertTrue(hud.summary().contains("33,6 ms entre frames"));
            assertTrue("The observed frame must not be replaced by the patch selection",
                    hud.summary().contains("Quadro 1920 × 1080"));
            assertTrue(hud.summary().contains("tela 2340 × 1080"));
            assertTrue(hud.summary().contains("Interna selecionada 960 × 540"));
            assertTrue(hud.summary().contains("Saída selecionada 1280 × 720"));
            assertTrue(hud.summary().contains("RAM (RSS) 512 MiB"));
            assertTrue(hud.summary().contains("Limite configurado 60 FPS"));
            clock.addAndGet(1200); hud.refresh();
            assertTrue("A frozen source must not keep displaying its previous FPS", hud.summary().contains("0,0 FPS"));
            assertTrue(hud.summary().contains("Sem frames há 1,2 s"));
            assertFalse(hud.summary().contains("29,8 FPS"));
            assertFalse(hud.summary().contains("33,6 ms entre frames"));
            input.set(sample(32, 12.5, 80, 2, 1)); hud.refresh();
            assertTrue(hud.summary().contains("12,5 FPS"));
            input.get()[7] = -1; input.get()[11] = 1000; hud.refresh();
            assertTrue(hud.summary().contains("RAM (RSS) indisponível"));
            assertTrue(hud.summary().contains("Limite configurado Livre"));
            input.get()[0] = 2; hud.refresh();
            assertTrue("Unknown schemas must clear the readout", hud.summary().contains("— FPS"));
            input.set(new double[]{1, 2, 60}); hud.refresh();
            assertTrue(hud.summary().contains("Aguardando frames"));
            input.set(sample(40, Double.NaN, 16, 2, 1)); hud.refresh();
            assertTrue("Non-finite rates are not measurements", hud.summary().contains("— FPS"));
        });
    }

    public void testPreviewModesCutoutLayoutAndTouchesReachThePad() throws Exception {
        ControlsPreviewActivity preview = ui.launch(true);
        PerformanceHud hud = preview.getPerformanceHud();
        RacingControls controls = preview.getControls();
        FrameLayout root = (FrameLayout) controls.getParent();
        ui.onUi(() -> {
            assertTrue("The shipped preview has no fabricated native samples", hud.summary().contains("— FPS"));
            preview.setPerformanceSource(() -> sample(600, 59.8, 16.7, 2, 1));
            hud.stop(); // Freeze only the test scheduler; explicit refresh still exercises native-shaped data.
            hud.refresh();
            assertEquals(PerformanceSettings.HUD_COMPACT, hud.getMode());
            Button toggle = button(root, "HUD");
            assertNotNull(toggle); toggle.performClick();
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
        return new double[]{1, count, fps, meanMs, age, 1920, 1080, 512d * 1024 * 1024, state, 2340, 1080, 60};
    }
    private static Button button(View view, String text) {
        if (view instanceof Button && text.contentEquals(((Button) view).getText())) return (Button) view;
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            Button found = button(((ViewGroup) view).getChildAt(i), text); if (found != null) return found;
        }
        return null;
    }
}
