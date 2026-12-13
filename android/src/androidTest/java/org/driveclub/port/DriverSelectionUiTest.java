package org.driveclub.port;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.net.Uri;
import android.os.SystemClock;
import android.test.ActivityInstrumentationTestCase2;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.Button;
import java.io.File;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;

/** Exercise the real launcher controls and cancellation of the Android file picker. */
public final class DriverSelectionUiTest extends ActivityInstrumentationTestCase2<PortActivity> {
    public DriverSelectionUiTest() { super(PortActivity.class); }

    @Override protected void setUp() throws Exception {
        super.setUp();
        assertTrue(getInstrumentation().getTargetContext()
                .getSharedPreferences("PortActivity", android.content.Context.MODE_PRIVATE)
                .edit().putBoolean("first-run-shown", true).commit());
    }

    @Override protected void tearDown() throws Exception {
        try { super.tearDown(); }
        finally {
            getInstrumentation().getTargetContext()
                    .getSharedPreferences("PortActivity", android.content.Context.MODE_PRIVATE)
                    .edit().remove("first-run-shown").commit();
        }
    }

    public void testDaedalusAboutLinksOpenActualDestinations() throws Exception {
        PortActivity activity = getActivity();
        PerformanceTestSupport ui = new PerformanceTestSupport(getInstrumentation());
        AtomicReference<Intent> opened = new AtomicReference<>();
        Instrumentation.ActivityMonitor monitor = new Instrumentation.ActivityMonitor() {
            @Override public Instrumentation.ActivityResult onStartActivity(Intent intent) {
                if (!Intent.ACTION_VIEW.equals(intent.getAction())) return null;
                opened.set(new Intent(intent));
                return new Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null);
            }
        };
        getInstrumentation().addMonitor(monitor);
        try {
            ui.onUi(() -> {
                View root = activity.getWindow().getDecorView();
                View about = described(root, activity.getString(R.string.about));
                assertNotNull(about); assertTrue(about.performClick());
                Button channel = button(root, activity.getString(R.string.open_channel) + " · @daedalusemulator");
                Button upstream = button(root, activity.getString(R.string.open_upstream));
                assertNotNull(channel);
                assertNotNull(upstream);
                View community = (View) channel.getParent(), credits = (View) upstream.getParent();
                android.view.ViewGroup cards = (android.view.ViewGroup) community.getParent();
                assertSame(cards, credits.getParent());
                assertTrue(cards.indexOfChild(community) < cards.indexOfChild(credits));
                assertTrue(channel.performClick());
                assertEquals(PortActivity.CHANNEL_URL, opened.get().getDataString());
                Button github = button(root, activity.getString(R.string.open_github));
                assertNotNull(github); assertTrue(github.performClick());
                assertEquals(PortActivity.PROJECT_URL, opened.get().getDataString());
                Button issue = button(root, activity.getString(R.string.open_issues));
                assertNotNull(issue); assertTrue(issue.performClick());
                assertEquals(PortActivity.PROJECT_URL + "/issues", opened.get().getDataString());
                assertEquals("0.1.0", BuildConfig.VERSION_NAME);
                assertTrue(BuildConfig.VERSION_CODE >= 94);
                assertTrue(described(root, activity.getString(R.string.library)).performClick());
            });
        } finally { getInstrumentation().removeMonitor(monitor); }
    }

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
            });
            awaitDriverButtonEnabled(activity, ui, "Adicionar driver (.zip)");
            ui.onUi(() -> {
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
            awaitDriverDialog(activity);
            getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK);
            getInstrumentation().waitForIdleSync();
            assertEquals("Browsing the installed list must not change the selected driver", previous, DriverManager.selected(activity));
        } finally {
            getInstrumentation().removeMonitor(picker);
        }
    }

    public void testFailedImportKeepsFullErrorVisibleAndCopyable() throws Exception {
        PortActivity activity = getActivity();
        PerformanceTestSupport ui = new PerformanceTestSupport(getInstrumentation());
        String previous = DriverManager.selected(activity);
        String filename = "driver-inexistente-" + new String(new char[160]).replace('\0', 'x') + ".zip";
        File missing = new File(activity.getCacheDir(), filename);
        assertFalse("The document must fail to open through the real import path", missing.exists());
        Instrumentation.ActivityMonitor picker = new Instrumentation.ActivityMonitor() {
            @Override public Instrumentation.ActivityResult onStartActivity(Intent intent) {
                if (!Intent.ACTION_OPEN_DOCUMENT.equals(intent.getAction())) return null;
                return new Instrumentation.ActivityResult(Activity.RESULT_OK,
                        new Intent().setData(Uri.fromFile(missing)));
            }
        };
        getInstrumentation().addMonitor(picker);
        try {
            ui.onUi(() -> {
                View system = described(activity.getWindow().getDecorView(), "Sistema");
                assertNotNull("System tab must be available", system);
                assertTrue(system.performClick());
            });
            awaitDriverButtonEnabled(activity, ui, "Adicionar driver (.zip)");
            ui.onUi(() -> {
                Button add = button(activity.getWindow().getDecorView(), "Adicionar driver (.zip)");
                assertNotNull(add);
                assertTrue(add.isEnabled());
                assertTrue(add.performClick());
            });
            assertTrue("A rejected import needs a persistent error dialog", waitForText("Não foi possível usar o driver"));
            assertTrue("The error must contain the entire long filename", waitForText(filename));
            AccessibilityNodeInfo root = getInstrumentation().getUiAutomation().getRootInActiveWindow();
            assertNotNull(root);
            List<AccessibilityNodeInfo> copy = root.findAccessibilityNodeInfosByText("Copiar erro");
            assertFalse(copy.isEmpty());
            assertTrue(copy.get(0).performAction(AccessibilityNodeInfo.ACTION_CLICK));
            for (AccessibilityNodeInfo node : copy) node.recycle();
            root.recycle();
            getInstrumentation().waitForIdleSync();
            ui.onUi(() -> {
                android.content.ClipboardManager clipboard = activity.getSystemService(android.content.ClipboardManager.class);
                assertNotNull(clipboard);
                assertNotNull("Copy must preserve the entire error", clipboard.getPrimaryClip());
                String copied = clipboard.getPrimaryClip().getItemAt(0).coerceToText(activity).toString();
                assertTrue(copied.contains(filename));
                assertTrue("Exercise a message exceeding the previous two-line toast", copied.length() > 200);
            });
            assertTrue("Copying must leave the details available", waitForText("Não foi possível usar o driver"));
            getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK);
            getInstrumentation().waitForIdleSync();
            assertEquals(previous, DriverManager.selected(activity));
            ui.onUi(() -> assertTrue(button(activity.getWindow().getDecorView(), "Adicionar driver (.zip)").isEnabled()));
        } finally {
            getInstrumentation().removeMonitor(picker);
        }
    }

    /** The startup Vulkan probe and PKG recovery run on the worker, not the UI thread.
     *  Wait for real action availability, then still assert and click the live control. */
    private static void awaitDriverButtonEnabled(PortActivity activity, PerformanceTestSupport ui,
                                                  String label) throws Exception {
        long deadline = SystemClock.uptimeMillis() + 15000;
        java.util.concurrent.atomic.AtomicBoolean ready = new java.util.concurrent.atomic.AtomicBoolean();
        do {
            ui.onUi(() -> {
                Button current = button(activity.getWindow().getDecorView(), label);
                ready.set(current != null && current.isEnabled());
            });
            if (ready.get()) return;
            SystemClock.sleep(50);
        } while (SystemClock.uptimeMillis() < deadline);
        fail("Driver action did not become enabled after launcher startup: " + label);
    }

    private static void collectVisibleText(AccessibilityNodeInfo node, List<String> labels) {
        if (node.isVisibleToUser() && node.getText() != null) labels.add(node.getText().toString());
        for (int i = 0; i < node.getChildCount(); i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            try { collectVisibleText(child, labels); }
            finally { child.recycle(); }
        }
    }

    private void awaitDriverDialog(PortActivity activity) {
        List<String> expected = java.util.Arrays.asList(activity.getString(R.string.driver_list),
                DriverManager.TURNIP_LABEL, activity.getString(R.string.system_driver));
        List<String> visible = new java.util.ArrayList<>();
        long deadline = SystemClock.uptimeMillis() + 10000;
        do {
            AccessibilityNodeInfo root = getInstrumentation().getUiAutomation().getRootInActiveWindow();
            if (root != null) {
                visible.clear();
                try { collectVisibleText(root, visible); }
                finally { root.recycle(); }
                if (visible.containsAll(expected)) return;
            }
            SystemClock.sleep(100);
        } while (SystemClock.uptimeMillis() < deadline);
        fail("Expected both driver entries in the same dialog: " + expected + ", visible: " + visible);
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
