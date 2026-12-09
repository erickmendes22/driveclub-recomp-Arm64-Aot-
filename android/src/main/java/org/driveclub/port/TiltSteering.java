package org.driveclub.port;

import android.app.Activity;
import android.content.Context;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.view.Display;

/** Screen-relative steering in both landscape orientations. Listens only while driving. */
final class TiltSteering implements SensorEventListener {
    private final Activity activity;
    private final SensorManager manager;
    private final Sensor sensor;
    private final Runnable changed;
    private boolean running, calibrated;
    private int rotation = -1, sensitivity = 1;
    private float x, y, z, neutralX, neutralY, neutralZ, axis;
    private float candidateX, candidateY, candidateZ;
    private long previousSample, stableSince;
    private int stableSamples;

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
        if (active) {
            previousSample = 0;
            stableSince = 0;
            stableSamples = 0;
            running = manager.registerListener(this, sensor, SensorManager.SENSOR_DELAY_GAME);
        } else {
            running = false;
            manager.unregisterListener(this);
            previousSample = 0;
            publish(0f);
        }
    }

    float value() { return axis; }
    void setSensitivity(int sensitivity) { this.sensitivity = sensitivity; }

    void center() {
        // Do not use a stale filtered angle after a pause or a rotation.
        // Collect a fresh, stable neutral position while publishing zero.
        calibrated = false;
        previousSample = stableSince = 0;
        stableSamples = 0;
        publish(0f);
    }

    @Override public void onSensorChanged(SensorEvent event) {
        if (!running || event.values.length < 3) return;
        Display display = activity.getDisplay();
        if (display == null) return;
        int orientation = display.getRotation();
        if (rotation != orientation) {
            rotation = orientation;
            center();
        }
        float sx = event.values[0], sy = event.values[1], sz = event.values[2];
        if (!TiltMath.valid(sx, sy, sz)) { publish(0f); return; }
        long elapsed = event.timestamp - previousSample;
        if (previousSample != 0 && elapsed <= 0) return;
        double filter = sensor.getType() == Sensor.TYPE_GRAVITY ? 45_000_000.0 : 100_000_000.0;
        float blend = previousSample == 0 || elapsed > 250_000_000L ? 1f
                : (float)-Math.expm1(-elapsed / filter);
        previousSample = event.timestamp;
        x += (sx - x) * blend;
        y += (sy - y) * blend;
        z += (sz - z) * blend;
        if (!calibrated) {
            if (!TiltMath.neutralUsable(x, y, z, rotation)) {
                stableSince = 0; stableSamples = 0; publish(0f); return;
            }
            float dx = x - candidateX, dy = y - candidateY, dz = z - candidateZ;
            if (stableSince == 0 || dx*dx + dy*dy + dz*dz > .36f) {
                candidateX = x; candidateY = y; candidateZ = z;
                stableSince = event.timestamp; stableSamples = 1;
            } else {
                ++stableSamples;
                candidateX += (x - candidateX) / stableSamples;
                candidateY += (y - candidateY) / stableSamples;
                candidateZ += (z - candidateZ) / stableSamples;
            }
            if (stableSamples >= 4 && event.timestamp - stableSince >= 150_000_000L) {
                neutralX = candidateX; neutralY = candidateY; neutralZ = candidateZ;
                calibrated = true;
            }
            publish(0f);
            return;
        }
        publish(TiltMath.steering(TiltMath.relativeAngle(neutralX, neutralY, neutralZ, x, y, z, rotation), sensitivity));
    }

    private void publish(float value) {
        if (value == axis || (Math.abs(value - axis) < .01f && value != 0 && Math.abs(value) != 1)) return;
        axis = value;
        changed.run();
    }

    @Override public void onAccuracyChanged(Sensor sensor, int accuracy) {}
}
