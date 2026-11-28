package org.driveclub.port;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.os.SystemClock;
import android.test.ActivityInstrumentationTestCase2;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.Button;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;

/** Exercise the real launcher controls and cancellation of the Android file picker. */
public final class DriverSelectionUiTest extends ActivityInstrumentationTestCase2<PortActivity> {
    public DriverSelectionUiTest() { super(PortActivity.class); }

    public void testDriverPickerCancelPreservesSelectionAndInstalledListOpens() throws Exception {
        PortActivity activity = getActivity();
        PerformanceTestSupport ui = new PerformanceTestSupport(getInstrumentation());
        String previous = DriverManager.selected(activity);
        AtomicReference<Intent> opened = new AtomicReference<>();
        Instrumentation.ActivityMonitor picker = new Instrumentation.ActivityMonitor() {
            @Override public Instrumentation.ActivityResult onStartActivity(Intent intent) {
                if (!Intent.ACTION_OPEN_DOCUMENT.equals(intent.getAction())) return null;
                opened.set(new Intent(intent));
                return new Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null);
            }
        };
        getInstrumentation().addMonitor(picker);
        try {
            ui.onUi(() -> {
                View system = described(activity.getWindow().getDecorView(), "Sistema");
                assertNotNull("System tab must be available", system);
                assertTrue(system.performClick());
                Button add = button(activity.getWindow().getDecorView(), "Adicionar driver (.zip)");
                assertNotNull("Custom driver import must be exposed in the graphics card", add);
                assertTrue(add.isEnabled());
                assertTrue(add.performClick());
            });
            getInstrumentation().waitForIdleSync();
            Intent intent = opened.get();
            assertNotNull("Add driver must open the Android document picker", intent);
            assertTrue(intent.hasCategory(Intent.CATEGORY_OPENABLE));
            assertEquals("ZIP providers may report application/octet-stream", "*/*", intent.getType());
            assertTrue((intent.getFlags() & Intent.FLAG_GRANT_READ_URI_PERMISSION) != 0);
            assertEquals("Cancelling the picker must retain the selected driver", previous, DriverManager.selected(activity));

            ui.onUi(() -> {
                Button select = button(activity.getWindow().getDecorView(), "Selecionar driver");
                assertNotNull(select);
                assertTrue("Cancellation must not leave a driver operation running", select.isEnabled());
                assertTrue(select.performClick());
            });
            assertTrue("Installed drivers must open through the asynchronous launcher path", waitForText("Drivers Vulkan"));
            assertTrue("The bundled driver must remain listed", waitForText(DriverManager.TURNIP_LABEL));
            assertTrue("The system driver must remain listed", waitForText("Driver do sistema"));
            getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK);
            getInstrumentation().waitForIdleSync();
            assertEquals("Browsing the installed list must not change the selected driver", previous, DriverManager.selected(activity));
        } finally {
            getInstrumentation().removeMonitor(picker);
        }
    }

    private boolean waitForText(String text) {
        long deadline = SystemClock.uptimeMillis() + 10000;
        do {
            AccessibilityNodeInfo root = getInstrumentation().getUiAutomation().getRootInActiveWindow();
            if (root != null) {
                List<AccessibilityNodeInfo> matches = root.findAccessibilityNodeInfosByText(text);
                boolean found = !matches.isEmpty();
                for (AccessibilityNodeInfo match : matches) match.recycle();
                root.recycle();
                if (found) return true;
            }
            SystemClock.sleep(50);
        } while (SystemClock.uptimeMillis() < deadline);
        return false;
    }

    private static Button button(View view, String text) {
        if (view instanceof Button && text.contentEquals(((Button) view).getText())) return (Button) view;
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            Button found = button(((ViewGroup) view).getChildAt(i), text);
            if (found != null) return found;
        }
        return null;
    }

    private static View described(View view, String description) {
        if (view.getContentDescription() != null && description.contentEquals(view.getContentDescription())) return view;
        if (view instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) view).getChildCount(); ++i) {
            View found = described(((ViewGroup) view).getChildAt(i), description);
            if (found != null) return found;
        }
        return null;
    }
}
