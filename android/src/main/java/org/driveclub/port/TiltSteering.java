package org.driveclub.port;

import android.app.Activity;
import android.content.Context;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.view.Display;
import android.view.Surface;

/** Screen-relative steering in both landscape orientations. Listens only while driving. */
final class TiltSteering implements SensorEventListener {
    private final Activity activity;
    private final SensorManager manager;
    private final Sensor sensor;
    private final Runnable changed;
    private boolean running, calibrated;
    private int rotation = -1, sensitivity = 1;
    private float x, y, z, angle, center, axis;
    private long previousSample;

    TiltSteering(Activity activity, Runnable changed) {
        this.activity = activity;
        this.changed = changed;
        manager = activity.getSystemService(SensorManager.class);
        sensor = inputSensor(manager);
    }

    static boolean available(Context context) {
        return inputSensor(context.getSystemService(SensorManager.class)) != null;
    }

    private static Sensor inputSensor(SensorManager manager) {
        if (manager == null) return null;
        Sensor gravity = manager.getDefaultSensor(Sensor.TYPE_GRAVITY);
        return gravity != null ? gravity : manager.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
    }

    void setActive(boolean active) {
        if (sensor == null || active == running) return;
        if (active) running = manager.registerListener(this, sensor, SensorManager.SENSOR_DELAY_GAME);
        else {
            running = false;
            manager.unregisterListener(this);
            previousSample = 0;
            publish(0f);
        }
    }

    float value() { return axis; }
    void setSensitivity(int sensitivity) { this.sensitivity = sensitivity; }

    void center() {
        if (calibrated) center = angle;
        publish(0f);
    }

    @Override public void onSensorChanged(SensorEvent event) {
        if (!running || event.values.length < 3) return;
        Display display = activity.getDisplay();
        if (display == null) return;
        int orientation = display.getRotation();
        if (rotation != orientation) {
            rotation = orientation;
            previousSample = 0;
            calibrated = false;
        }
        float blend = previousSample == 0 ? 1f
                : (float) -Math.expm1(-(event.timestamp - previousSample) / 65_000_000.0);
        if (blend <= 0) return;
        previousSample = event.timestamp;
        x += (event.values[0] - x) * blend;
        y += (event.values[1] - y) * blend;
        z += (event.values[2] - z) * blend;
        if (x*x + y*y + z*z < 9f) { publish(0f); return; }
        angle = screenTilt(x, y, z, orientation);
        if (!calibrated) {
            center = angle;
            calibrated = true;
        }
        publish(steering(angle - center, sensitivity));
    }

    static float screenTilt(float x, float y, float z, int rotation) {
        float horizontal, vertical;
        switch (rotation) {
            case Surface.ROTATION_90: horizontal = y; vertical = -x; break;
            case Surface.ROTATION_180: horizontal = -x; vertical = -y; break;
            case Surface.ROTATION_270: horizontal = -y; vertical = x; break;
            default: horizontal = x; vertical = y; break;
        }
        return (float) Math.toDegrees(Math.atan2(-horizontal, Math.hypot(vertical, z)));
    }

    static float steering(float angle, int sensitivity) {
        float fullTurn = sensitivity == 0 ? 38f : sensitivity == 2 ? 19f : 28f;
        float magnitude = Math.max(0f, Math.min(1f, (Math.abs(angle) - 2.5f) / (fullTurn - 2.5f)));
        return magnitude == 0 ? 0f : Math.copySign(magnitude, angle);
    }

    private void publish(float value) {
        if (value == axis || (Math.abs(value - axis) < .01f && value != 0 && Math.abs(value) != 1)) return;
        axis = value;
        changed.run();
    }

    @Override public void onAccuracyChanged(Sensor sensor, int accuracy) {}
}
