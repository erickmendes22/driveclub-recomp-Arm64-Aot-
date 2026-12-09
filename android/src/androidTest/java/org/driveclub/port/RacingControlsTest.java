package org.driveclub.port;

import android.app.Activity;
import android.app.Application;
import android.app.Instrumentation.ActivityMonitor;
import android.content.Intent;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.test.InstrumentationTestCase;
import android.util.Log;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ViewTreeObserver;
import android.view.accessibility.AccessibilityNodeInfo;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

/** Exercises the same View and public input callback used by GameActivity. */
public final class RacingControlsTest extends InstrumentationTestCase {
    private static final long UI_TIMEOUT_MS = 10000;
    // An emulated Android 15 surface may take longer than activity creation
    // to receive its first focused landscape draw under parallel CI load.
    // Preserve the real focus/frame assertion; allow the transition to settle.
    private static final long LANDSCAPE_TIMEOUT_MS = 20000;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private ControlsPreviewActivity activity;
    private RacingControls controls;
    private ViewTreeObserver readinessObserver;
    private ViewTreeObserver.OnPreDrawListener readinessListener;
    private ViewTreeObserver.OnWindowFocusChangeListener focusListener;
    private final AtomicReference<RacingControls.State> output = new AtomicReference<>();
    private long downTime;

    @Override protected void setUp() throws Exception {
        phase("setUp: begin");
        super.setUp();
        Intent intent = new Intent(getInstrumentation().getTargetContext(), ControlsPreviewActivity.class);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        ActivityMonitor monitor = getInstrumentation().addMonitor(ControlsPreviewActivity.class.getName(), null, false);
        try {
            // startActivitySync also waits for queue idleness and can wait forever
            // after a failed setup. Creation and actual layout are separate events.
            phase("setUp: awaiting activity (10-second deadline)");
            getInstrumentation().getTargetContext().startActivity(intent);
            activity = (ControlsPreviewActivity) monitor.waitForActivityWithTimeout(UI_TIMEOUT_MS);
            assertNotNull("The controls activity must start within 10 seconds", activity);
            phase("setUp: activity created; awaiting focused landscape layout (20-second deadline)");
            awaitControlsLayout();
            neutral();
            phase("setUp: complete");
        } catch (Exception | Error failure) {
            // JUnit3 does not call tearDown when setUp fails. Do not leave this
            // activity and its surface alive for the next test's launch.
            if (activity == null && monitor.getLastActivity() instanceof ControlsPreviewActivity)
                activity = (ControlsPreviewActivity) monitor.getLastActivity();
            try { closePreview(); }
            catch (Exception | Error cleanup) { failure.addSuppressed(cleanup); }
            throw failure;
        } finally { getInstrumentation().removeMonitor(monitor); }
    }

    @Override protected void tearDown() throws Exception {
        phase("tearDown: begin");
        try { closePreview(); }
        finally { super.tearDown(); phase("tearDown: complete"); }
    }

    private void awaitControlsLayout() throws Exception {
        CountDownLatch laidOut = new CountDownLatch(1);
        onUi(() -> {
            controls = activity.getControls();
            assertNotNull("The activity must expose the real controls", controls);
            controls.setListener(output::set);
            RacingControls view = controls;
            readinessObserver = view.getViewTreeObserver();
            readinessListener = () -> {
                // The first non-empty layout may precede window focus and the
                // portrait-to-landscape transition. Use an actual ready frame.
                if (view.hasWindowFocus() && view.isLaidOut() && !view.isLayoutRequested()
                        && view.getWidth() > view.getHeight() && view.getHeight() > 0)
                    laidOut.countDown();
                return true;
            };
            focusListener = focused -> { if (focused) view.postInvalidateOnAnimation(); };
            readinessObserver.addOnPreDrawListener(readinessListener);
            readinessObserver.addOnWindowFocusChangeListener(focusListener);
            view.postInvalidateOnAnimation();
        });
        // A window can lose and regain focus during rotation without another
        // traversal being scheduled. Keep requesting real frames, and rebind if
        // the view's observer changes when the surface is reattached.
        long deadline = SystemClock.uptimeMillis() + LANDSCAPE_TIMEOUT_MS;
        boolean ready = false;
        while (SystemClock.uptimeMillis() < deadline) {
            if (laidOut.await(100, TimeUnit.MILLISECONDS)) { ready = true; break; }
            onUi(() -> {
                ViewTreeObserver live = controls.getViewTreeObserver();
                if (live != readinessObserver && live.isAlive()) {
                    if (readinessObserver != null && readinessObserver.isAlive()) {
                        readinessObserver.removeOnPreDrawListener(readinessListener);
                        readinessObserver.removeOnWindowFocusChangeListener(focusListener);
                    }
                    readinessObserver = live;
                    live.addOnPreDrawListener(readinessListener);
                    live.addOnWindowFocusChangeListener(focusListener);
                }
                controls.postInvalidateOnAnimation();
            });
        }
        if (!ready) {
            onUi(() -> phase("readiness timeout: focus=" + controls.hasWindowFocus()
                    + " attached=" + controls.isAttachedToWindow()
                    + " laidOut=" + controls.isLaidOut()
                    + " pendingLayout=" + controls.isLayoutRequested()
                    + " size=" + controls.getWidth() + "x" + controls.getHeight()
                    + " finishing=" + activity.isFinishing()));
        }
        assertTrue("The real controls must have a focused landscape frame within 20 seconds", ready);
        onUi(() -> {
            removeReadinessListeners(controls);
            assertTrue("The real controls must be laid out", controls.getWidth() > controls.getHeight() && controls.getHeight() > 0);
            assertTrue("The controls window must have focus", controls.hasWindowFocus());
        });
    }

    private void removeReadinessListeners(RacingControls view) {
        ViewTreeObserver observer = readinessObserver;
        if (observer != null && !observer.isAlive() && view != null)
            observer = view.getViewTreeObserver();
        if (observer != null && observer.isAlive()) {
            if (readinessListener != null) observer.removeOnPreDrawListener(readinessListener);
            if (focusListener != null) observer.removeOnWindowFocusChangeListener(focusListener);
        }
        readinessObserver = null;
        readinessListener = null;
        focusListener = null;
    }

    private void gestureOnUi(Runnable gesture) throws Exception {
        onUi(() -> {
            assertTrue("A gesture must start in the focused controls window", controls.hasWindowFocus());
            assertTrue("A gesture must start after layout", controls.isLaidOut() && !controls.isLayoutRequested());
            // Keep bounds, MotionEvents and their assertions in one UI transaction.
            // A real resize/focus loss intentionally releases input; those callbacks
            // must not interleave with a synthetic gesture. Cancellation is tested below.
            gesture.run();
        });
    }

    private void onUi(Runnable action) throws Exception {
        FutureTask<Void> task = new FutureTask<>(action, null);
        assertTrue("The UI thread must accept the test operation", ui.post(task));
        try { task.get(UI_TIMEOUT_MS, TimeUnit.MILLISECONDS); }
        catch (ExecutionException failure) {
            if (failure.getCause() instanceof Error) throw (Error) failure.getCause();
            throw failure;
        } finally {
            task.cancel(false);
            ui.removeCallbacks(task);
        }
    }

    private void closePreview() throws Exception {
        if (activity == null) return;
        ControlsPreviewActivity closing = activity;
        RacingControls closingControls = controls;
        CountDownLatch destroyed = new CountDownLatch(1);
        Application.ActivityLifecycleCallbacks lifecycle = new Application.ActivityLifecycleCallbacks() {
            @Override public void onActivityDestroyed(Activity value) { if (value == closing) destroyed.countDown(); }
            @Override public void onActivityCreated(Activity value, Bundle state) {}
            @Override public void onActivityStarted(Activity value) {}
            @Override public void onActivityResumed(Activity value) {}
            @Override public void onActivityPaused(Activity value) {}
            @Override public void onActivityStopped(Activity value) {}
            @Override public void onActivitySaveInstanceState(Activity value, Bundle state) {}
        };
        Application application = closing.getApplication();
        application.registerActivityLifecycleCallbacks(lifecycle);
        try {
            phase("cleanup: requesting finish; awaiting destruction (10-second deadline)");
            onUi(() -> {
                if (closingControls != null) {
                    removeReadinessListeners(closingControls);
                    closingControls.releaseAll();
                }
                if (closing.isDestroyed()) destroyed.countDown();
                else closing.finish();
            });
            assertTrue("The controls activity must be destroyed within 10 seconds",
                       destroyed.await(UI_TIMEOUT_MS, TimeUnit.MILLISECONDS));
            phase("cleanup: activity destroyed");
        } finally {
            application.unregisterActivityLifecycleCallbacks(lifecycle);
            activity = null;
            controls = null;
        }
    }

    public void testTiltRelativeNeutralAndDirection() {
        // Synthetic gravity samples represent the same rotation in each display
        // orientation, including an inclined or nearly flat neutral phone.
        for (int rotation = 0; rotation < 4; ++rotation) {
            for (float pitch : new float[]{0f, 30f, 75f, 90f}) {
                float v = 9.8f * (float)Math.cos(Math.toRadians(pitch));
                float z = 9.8f * (float)Math.sin(Math.toRadians(pitch));
                float[] neutral = deviceGravity(0, v, z, rotation);
                assertTrue(TiltMath.neutralUsable(neutral[0], neutral[1], neutral[2], rotation));
                assertEquals(0f, TiltMath.relativeAngle(neutral[0], neutral[1], neutral[2],
                        neutral[0], neutral[1], neutral[2], rotation), .001f);
                for (float turn : new float[]{-28f, -12f, 12f, 28f}) {
                    double angle = Math.toRadians(turn);
                    float[] sample = deviceGravity(9.8f*(float)Math.sin(angle),
                            v*(float)Math.cos(angle), z*(float)Math.cos(angle), rotation);
                    float measured = TiltMath.relativeAngle(neutral[0], neutral[1], neutral[2],
                            sample[0], sample[1], sample[2], rotation);
                    assertEquals(turn, measured, .002f);
                    assertEquals(Math.signum(turn), Math.signum(TiltMath.steering(measured,1)), 0f);
                }
            }
        }
        assertEquals(0f, TiltMath.steering(Float.NaN, 1), 0f);
        assertEquals(0f, TiltMath.steering(2f, 1), 0f);
        assertEquals(1f, TiltMath.steering(28f, 1), 0f);
        assertEquals(-1f, TiltMath.steering(-28f, 1), 0f);
    }

    private static float[] deviceGravity(float h, float v, float z, int rotation) {
        switch (rotation) {
            case 1: return new float[]{-v, h, z};
            case 2: return new float[]{-h, -v, z};
            case 3: return new float[]{v, -h, z};
            default: return new float[]{h, v, z};
        }
    }

    public void testWheelEditorMovesWithoutSendingSteeringInput() throws Exception {
        gestureOnUi(() -> {
            controls.setEditingWheel(true);
            android.graphics.PointF before = controls.wheelCenter();
            Finger wheel = finger(17, bounds("Direção analógica"));
            send(MotionEvent.ACTION_DOWN, wheel);
            wheel.x += controls.getWidth() * .055f;
            wheel.y -= controls.getHeight() * .085f;
            send(MotionEvent.ACTION_MOVE, wheel);
            send(MotionEvent.ACTION_UP, wheel);
            android.graphics.PointF after = controls.wheelCenter();
            assertTrue(after.x > before.x && after.y < before.y);
            assertEquals(0f, output.get().lx, 0f);
            controls.setEditingWheel(false);
            assertEquals(after, controls.wheelCenter());
        });
    }

    public void testSteeringGasBrakeAndIndependentPointerRelease() throws Exception {
        gestureOnUi(this::checkSteeringGasBrakeAndIndependentPointerRelease);
    }

    private void checkSteeringGasBrakeAndIndependentPointerRelease() {
        phase("test: begin");
        Rect steering = bounds("Direção analógica"), gas = bounds("Acelerar (R2)"), brake = bounds("Frear (L2)");
        Finger wheel = finger(7, steering), throttle = finger(19, gas), braking = finger(23, brake);
        send(MotionEvent.ACTION_DOWN, wheel);
        send(pointerDown(1), wheel, throttle);
        wheel.x += steering.width() * .16f;
        send(MotionEvent.ACTION_MOVE, wheel, throttle);
        RacingControls.State state = output.get();
        assertTrue("Steering must be fractional, not a digital D-pad", state.lx > .2f && state.lx < .85f);
        assertTrue(state.leftActive);
        assertEquals("The racing wheel must not send an unintended vertical axis", 0f, state.ly, 0f);
        assertEquals(1f, state.r2, .001f);

        float heldTurn = state.lx;
        wheel.y -= steering.height() * .3f;
        send(MotionEvent.ACTION_MOVE, wheel, throttle);
        assertEquals("Vertical thumb drift must not weaken a held turn", heldTurn, output.get().lx, .001f);
        assertEquals(0f, output.get().ly, 0f);

        send(pointerDown(2), wheel, throttle, braking);
        state = output.get();
        assertTrue(state.lx > .2f);
        assertEquals("Braking must not cancel the accelerator", 1f, state.r2, .001f);
        assertEquals(1f, state.l2, .001f);
        assertEquals(0x300, state.buttons & 0x300);

        throttle.y += gas.height() * .45f;
        send(MotionEvent.ACTION_MOVE, wheel, throttle, braking);
        state = output.get();
        assertTrue("The pedal must support modulation; r2=" + state.r2, state.r2 > .4f && state.r2 < .7f);
        assertEquals(1f, state.l2, .001f);
        assertTrue(state.lx > .2f);

        send(pointerUp(1), wheel, throttle, braking);
        state = output.get();
        assertEquals(0f, state.r2, .001f);
        assertEquals(1f, state.l2, .001f);
        assertTrue(state.lx > .2f);

        // Android can change pointer indices after a finger is lifted; IDs remain stable.
        wheel.x = steering.exactCenterX() - steering.width() * .16f;
        send(MotionEvent.ACTION_MOVE, braking, wheel);
        state = output.get();
        assertTrue("Pointer reordering must preserve steering ownership", state.lx < -.2f);
        assertEquals(1f, state.l2, .001f);
        assertEquals(0f, state.r2, .001f);
        send(pointerUp(0), braking, wheel);
        assertTrue(output.get().leftActive);
        assertEquals(0f, output.get().l2, .001f);
        send(MotionEvent.ACTION_UP, wheel);
        neutral();

        // A thumb need not land on one exact pixel to start driving straight.
        wheel = finger(31, steering);
        wheel.x += steering.width() * .22f;
        send(MotionEvent.ACTION_DOWN, wheel);
        assertTrue(output.get().leftActive);
        assertEquals("Landing away from the wheel centre must start neutral", 0f, output.get().lx, 0f);
        wheel.x += steering.width();
        send(MotionEvent.ACTION_MOVE, wheel);
        assertEquals("A held wheel may move outside its hit target", 1f, output.get().lx, .001f);
        send(MotionEvent.ACTION_UP, wheel);
        neutral();
        phase("test: complete");
    }

    public void testCancelAndFocusLossReleaseEveryControl() throws Exception {
        gestureOnUi(this::checkCancelAndFocusLossReleaseEveryControl);
    }

    private void checkCancelAndFocusLossReleaseEveryControl() {
        phase("test: begin");
        Finger wheel = finger(3, bounds("Direção analógica"));
        Finger gas = finger(11, bounds("Acelerar (R2)"));
        Finger brake = finger(25, bounds("Frear (L2)"));
        send(MotionEvent.ACTION_DOWN, wheel);
        send(pointerDown(1), wheel, gas);
        send(pointerDown(2), wheel, gas, brake);
        send(MotionEvent.ACTION_CANCEL, wheel, gas, brake);
        neutral();

        send(MotionEvent.ACTION_DOWN, gas);
        assertEquals(1f, output.get().r2, .001f);
        controls.onWindowFocusChanged(false);
        neutral();
        controls.onWindowFocusChanged(true);
        send(MotionEvent.ACTION_MOVE, gas);
        neutral();
        send(MotionEvent.ACTION_UP, gas);
        phase("test: complete");
    }

    public void testMenuSwitchReleasesHeldInputsAndRoutesMenuButtons() throws Exception {
        gestureOnUi(this::checkMenuSwitchReleasesHeldInputsAndRoutesMenuButtons);
    }

    private void checkMenuSwitchReleasesHeldInputsAndRoutesMenuButtons() {
        phase("test: begin");
        Finger gas = finger(5, bounds("Acelerar (R2)"));
        Finger wheel = finger(9, bounds("Direção analógica"));
        Finger mode = finger(16, bounds("Mostrar botões de menu"));
        send(MotionEvent.ACTION_DOWN, gas);
        send(pointerDown(1), gas, wheel);
        send(pointerDown(2), gas, wheel, mode);
        assertTrue(controls.isMenuControlsVisible());
        neutral();
        send(MotionEvent.ACTION_MOVE, gas, wheel, mode);
        neutral();
        send(pointerUp(2), gas, wheel, mode);
        send(pointerUp(1), gas, wheel);
        send(MotionEvent.ACTION_UP, gas);

        Finger cross = finger(8, bounds("Confirmar (Cruz)"));
        send(MotionEvent.ACTION_DOWN, cross);
        assertEquals(0x4000, output.get().buttons);
        assertFalse(output.get().leftActive);
        send(MotionEvent.ACTION_UP, cross);
        neutral();

        Rect menuStick = bounds("Direção analógica");
        Finger menuAxis = finger(29, menuStick);
        send(MotionEvent.ACTION_DOWN, menuAxis);
        menuAxis.y -= menuStick.height() * .2f;
        send(MotionEvent.ACTION_MOVE, menuAxis);
        assertTrue("The menu stick must retain vertical navigation", output.get().ly < -.2f);
        send(MotionEvent.ACTION_UP, menuAxis);
        neutral();

        Finger up = finger(10, bounds("Direcional para cima"));
        send(MotionEvent.ACTION_DOWN, up);
        assertEquals(0x10, output.get().buttons);
        Finger race = finger(17, bounds("Mostrar controles de corrida"));
        send(pointerDown(1), up, race);
        assertFalse(controls.isMenuControlsVisible());
        neutral();
        send(pointerUp(1), up, race);
        send(MotionEvent.ACTION_UP, up);
        neutral();

        clickButton("Freio de mão (Círculo)", 0x2000);
        clickButton("Voltar à pista", 0x100000);
        clickButton("Trocar câmera (R1)", 0x800);
        clickButton("Pausar (Options)", 0x8);

        // The compact eye target is a captured drag gesture, not a second
        // always-visible stick, and must remain independent of the accelerator.
        Rect lookBounds = bounds("Olhar ao redor");
        Finger look = finger(21, lookBounds);
        send(MotionEvent.ACTION_DOWN, gas);
        send(pointerDown(1), gas, look);
        assertTrue(output.get().rightActive);
        assertEquals(0f, output.get().rx, 0f);
        look.x += lookBounds.width() * .35f;
        look.y -= lookBounds.height() * .2f;
        send(MotionEvent.ACTION_MOVE, gas, look);
        assertTrue(output.get().rx > .2f);
        assertTrue(output.get().ry < -.1f);
        assertEquals(1f, output.get().r2, .001f);
        send(pointerUp(1), gas, look);
        assertFalse(output.get().rightActive);
        assertEquals(0f, output.get().rx, 0f);
        assertEquals(1f, output.get().r2, .001f);
        send(MotionEvent.ACTION_UP, gas);
        neutral();
        phase("test: complete");
    }

    private void phase(String phase) { Log.i("DriveclubControlsTest", getName() + " | " + phase); }

    private void clickButton(String description, int mask) {
        Finger finger = finger(12, bounds(description));
        send(MotionEvent.ACTION_DOWN, finger);
        assertEquals(description, mask, output.get().buttons);
        send(MotionEvent.ACTION_UP, finger);
        neutral();
    }

    private void neutral() {
        RacingControls.State state = output.get();
        assertNotNull(state);
        assertEquals(0, state.buttons);
        assertEquals(0f, state.lx, .001f); assertEquals(0f, state.ly, .001f);
        assertEquals(0f, state.rx, .001f); assertEquals(0f, state.ry, .001f);
        assertEquals(0f, state.l2, .001f); assertEquals(0f, state.r2, .001f);
        assertFalse(state.leftActive); assertFalse(state.rightActive);
    }

    private Rect bounds(String description) {
        assertSame("Read control bounds on the UI thread", Looper.getMainLooper(), Looper.myLooper());
        List<AccessibilityNodeInfo> nodes = controls.getAccessibilityNodeProvider()
                .findAccessibilityNodeInfosByText(description, -1);
        Rect result = new Rect();
        try {
            assertEquals("One visible control must match: " + description, 1, nodes.size());
            nodes.get(0).getBoundsInParent(result);
        } finally {
            for (AccessibilityNodeInfo node : nodes) node.recycle();
        }
        assertTrue("Control must have touch bounds", result.width() > 0 && result.height() > 0);
        return result;
    }

    private static final class Finger {
        final int id;
        float x, y;
        Finger(int id, float x, float y) { this.id = id; this.x = x; this.y = y; }
    }
    private static Finger finger(int id, Rect bounds) { return new Finger(id, bounds.exactCenterX(), bounds.exactCenterY()); }
    private static int pointerDown(int index) { return MotionEvent.ACTION_POINTER_DOWN | index << MotionEvent.ACTION_POINTER_INDEX_SHIFT; }
    private static int pointerUp(int index) { return MotionEvent.ACTION_POINTER_UP | index << MotionEvent.ACTION_POINTER_INDEX_SHIFT; }

    private void send(int action, Finger... fingers) {
        assertSame("Dispatch MotionEvents on the UI thread", Looper.getMainLooper(), Looper.myLooper());
        long now = SystemClock.uptimeMillis();
        if (action == MotionEvent.ACTION_DOWN) downTime = now;
        MotionEvent.PointerProperties[] properties = new MotionEvent.PointerProperties[fingers.length];
        MotionEvent.PointerCoords[] coordinates = new MotionEvent.PointerCoords[fingers.length];
        for (int i=0;i<fingers.length;++i) {
            properties[i] = new MotionEvent.PointerProperties();
            properties[i].id = fingers[i].id; properties[i].toolType = MotionEvent.TOOL_TYPE_FINGER;
            coordinates[i] = new MotionEvent.PointerCoords();
            coordinates[i].x = fingers[i].x; coordinates[i].y = fingers[i].y;
            coordinates[i].pressure = 1; coordinates[i].size = 1;
        }
        MotionEvent event = MotionEvent.obtain(downTime, now, action, fingers.length, properties, coordinates,
                0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
        boolean consumed;
        try {
            consumed = controls.dispatchTouchEvent(event);
        } finally { event.recycle(); }
        assertTrue("The view must consume the touch stream", consumed);
    }
}
