package org.driveclub.port;

import android.app.Application;
import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.graphics.Bitmap;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import java.io.File;
import java.io.FileOutputStream;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import junit.framework.Assert;

/** Bounded UI operations; this helper never loads or launches the ARM64 game runtime. */
final class PerformanceTestSupport {
    private final Instrumentation instrumentation;
    private final Handler ui = new Handler(Looper.getMainLooper());
    ControlsPreviewActivity activity;
    PerformanceTestSupport(Instrumentation instrumentation) { this.instrumentation = instrumentation; }

    void onUi(Runnable operation) throws Exception {
        FutureTask<Void> task = new FutureTask<>(operation, null);
        Assert.assertTrue(ui.post(task));
        try { task.get(10, TimeUnit.SECONDS); }
        catch (ExecutionException failed) {
            if (failed.getCause() instanceof Error) throw (Error) failed.getCause();
            throw failed;
        } finally { task.cancel(false); ui.removeCallbacks(task); }
    }

    ControlsPreviewActivity launch(boolean performance) throws Exception {
        Instrumentation.ActivityMonitor monitor = instrumentation.addMonitor(ControlsPreviewActivity.class.getName(), null, false);
        try {
            instrumentation.getTargetContext().startActivity(new Intent(instrumentation.getTargetContext(), ControlsPreviewActivity.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("performancePreview", performance));
            activity = (ControlsPreviewActivity) monitor.waitForActivityWithTimeout(10000);
            Assert.assertNotNull("The preview must start without a native ARM64 library", activity);
            awaitLayout(activity.getControls());
            if (performance) awaitLayout(activity.getPerformanceHud());
            return activity;
        } finally { instrumentation.removeMonitor(monitor); }
    }

    void awaitLayout(View view) throws Exception {
        CountDownLatch layout = new CountDownLatch(1);
        View.OnLayoutChangeListener listener = (v, l, t, r, b, ol, ot, or, ob) -> {
            if (r > l && b > t) layout.countDown();
        };
        try {
            onUi(() -> {
                view.addOnLayoutChangeListener(listener);
                if (view.isLaidOut() && !view.isLayoutRequested() && view.getWidth() > 0 && view.getHeight() > 0)
                    layout.countDown();
            });
            Assert.assertTrue("A visible preview view must finish layout", layout.await(10, TimeUnit.SECONDS));
        } finally { onUi(() -> view.removeOnLayoutChangeListener(listener)); }
    }

    void screenshot(String name) throws Exception {
        instrumentation.getUiAutomation().waitForIdle(100, 3000);
        Bitmap bitmap = instrumentation.getUiAutomation().takeScreenshot();
        Assert.assertNotNull("The preview screenshot must be available", bitmap);
        File directory = new File(instrumentation.getTargetContext().getFilesDir(), "performance-test-screenshots");
        Assert.assertTrue(directory.isDirectory() || directory.mkdirs());
        try (FileOutputStream output = new FileOutputStream(new File(directory, name))) {
            Assert.assertTrue(bitmap.compress(Bitmap.CompressFormat.PNG, 100, output));
        } finally { bitmap.recycle(); }
    }

    public void close() throws Exception {
        if (activity == null) return;
        ControlsPreviewActivity closing = activity;
        CountDownLatch destroyed = new CountDownLatch(1);
        Application.ActivityLifecycleCallbacks callbacks = new Application.ActivityLifecycleCallbacks() {
            @Override public void onActivityDestroyed(Activity value) { if (value == closing) destroyed.countDown(); }
            @Override public void onActivityCreated(Activity value, Bundle saved) {}
            @Override public void onActivityStarted(Activity value) {}
            @Override public void onActivityResumed(Activity value) {}
            @Override public void onActivityPaused(Activity value) {}
            @Override public void onActivityStopped(Activity value) {}
            @Override public void onActivitySaveInstanceState(Activity value, Bundle saved) {}
        };
        Application app = closing.getApplication();
        app.registerActivityLifecycleCallbacks(callbacks);
        try {
            onUi(() -> { if (closing.isDestroyed()) destroyed.countDown(); else closing.finish(); });
            Assert.assertTrue("The preview must close before another test starts", destroyed.await(10, TimeUnit.SECONDS));
        } finally { app.unregisterActivityLifecycleCallbacks(callbacks); activity = null; }
    }
}
