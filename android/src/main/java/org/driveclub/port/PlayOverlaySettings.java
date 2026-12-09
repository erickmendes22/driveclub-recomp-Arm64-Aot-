package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.util.AtomicFile;
import android.view.View;
import android.widget.ArrayAdapter;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** Presentation preferences are shared with the separate game process. */
final class PlayOverlaySettings {
    static final int WHEEL = 0, ARROWS = 1, TILT = 2;
    private static final float[] SCALE = {.86f, 1f, 1.17f};
    private static final float[] ALPHA = {.44f, .78f, 1f};
    private static final float[] CURVE = {1.6f, 1.25f, 1f};
    final boolean visible;
    final int steering, method;
    private final int size, opacity, wheelPosition;

    private PlayOverlaySettings(boolean visible, int size, int opacity, int steering, int method, int wheelPosition) {
        this.visible = visible;
        this.size = size;
        this.opacity = opacity;
        this.steering = steering;
        this.method = method;
        this.wheelPosition = wheelPosition;
    }

    private static AtomicFile file(Context context) {
        return new AtomicFile(new File(context.getFilesDir(), "play-overlay"));
    }

    static PlayOverlaySettings read(Context context) {
        try {
            byte[] bytes = file(context).readFully();
            if ((bytes.length >= 4 && bytes.length <= 6) && bytes[0] >= '0' && bytes[0] <= '1'
                    && bytes[1] >= '0' && bytes[1] <= '2' && bytes[2] >= '0' && bytes[2] <= '2'
                    && bytes[3] >= '0' && bytes[3] <= '2')
                return new PlayOverlaySettings(bytes[0] == '1', bytes[1] - '0', bytes[2] - '0', bytes[3] - '0',
                        bytes.length >= 5 && bytes[4] >= '0' && bytes[4] <= '2' ? bytes[4] - '0' : WHEEL,
                        bytes.length == 6 && bytes[5] >= '0' && bytes[5] <= '2' ? bytes[5] - '0' : 0);
        } catch (IOException ignored) { /* Defaults for upgrades and new installations. */ }
        return new PlayOverlaySettings(true, 1, 1, 1, WHEEL, 0);
    }

    void apply(Context context, RacingControls controls) {
        int enabledMethod = method == TILT && !TiltSteering.available(context) ? WHEEL : method;
        controls.configure(SCALE[size], ALPHA[opacity], CURVE[steering], enabledMethod, wheelPosition);
        controls.setVisibility(visible ? View.VISIBLE : View.GONE);
    }

    private static void save(Context context, String value) throws IOException {
        AtomicFile file = file(context);
        FileOutputStream output = file.startWrite();
        try {
            output.write(value.getBytes(StandardCharsets.US_ASCII));
            file.finishWrite(output);
        } catch (IOException error) {
            file.failWrite(output);
            throw error;
        }
    }

    static void show(Activity activity, Runnable applied) {
        String[] sizes = {activity.getString(R.string.small), activity.getString(R.string.normal), activity.getString(R.string.large)};
        String[] opacities = {activity.getString(R.string.subtle), activity.getString(R.string.normal), activity.getString(R.string.high_opacity)};
        String[] steeringLevels = {activity.getString(R.string.precise), activity.getString(R.string.normal), activity.getString(R.string.direct)};
        String[] wheelPositions = {activity.getString(R.string.low), activity.getString(R.string.medium), activity.getString(R.string.high)};
        String[] methods = {activity.getString(R.string.wheel), activity.getString(R.string.arrows), activity.getString(R.string.tilt)};
        String[] hudModes = {activity.getString(R.string.compact), activity.getString(R.string.detailed), activity.getString(R.string.hidden)};
        PlayOverlaySettings current = read(activity);
        LinearLayout form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(22 * activity.getResources().getDisplayMetrics().density);
        form.setPadding(padding, padding / 2, padding, padding / 2);
        CheckBox visible = new CheckBox(activity);
        visible.setText(activity.getString(R.string.show_touch_controls));
        visible.setChecked(current.visible);
        form.addView(visible);
        Spinner size = choice(form, activity.getString(R.string.control_size), sizes, current.size);
        Spinner opacity = choice(form, activity.getString(R.string.button_visibility), opacities, current.opacity);
        boolean tilt = TiltSteering.available(activity);
        Spinner method = choice(form, activity.getString(R.string.steering_method), tilt ? methods : new String[]{activity.getString(R.string.wheel), activity.getString(R.string.arrows)},
                tilt || current.method != TILT ? current.method : WHEEL);
        Spinner steering = choice(form, activity.getString(R.string.steering_sensitivity), steeringLevels, current.steering);
        Spinner wheelPosition = choice(form, activity.getString(R.string.wheel_height), wheelPositions, current.wheelPosition);
        Spinner hud = choice(form, activity.getString(R.string.performance_hud), hudModes, PerformanceSettings.readHudMode(activity));
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(form);
        new AlertDialog.Builder(activity).setTitle(activity.getString(R.string.controls_hud)).setView(scroll)
                .setNegativeButton(activity.getString(R.string.cancel), null)
                .setPositiveButton(activity.getString(R.string.save), (dialog, which) -> {
                    try {
                        save(activity, (visible.isChecked() ? "1" : "0")
                                + size.getSelectedItemPosition() + opacity.getSelectedItemPosition()
                                + steering.getSelectedItemPosition() + method.getSelectedItemPosition()
                                + wheelPosition.getSelectedItemPosition());
                        PerformanceSettings.saveHudMode(activity, hud.getSelectedItemPosition());
                    } catch (IOException failure) {
                        Toast.makeText(activity, failure.getMessage(), Toast.LENGTH_LONG).show();
                    }
                    applied.run();
                }).show();
    }

    private static Spinner choice(LinearLayout form, String label, String[] items, int selected) {
        Context context = form.getContext();
        TextView title = new TextView(context);
        title.setText(label);
        form.addView(title);
        Spinner spinner = new Spinner(context);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(context, android.R.layout.simple_spinner_item, items);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        spinner.setSelection(selected);
        spinner.setContentDescription(label);
        spinner.setMinimumHeight(Math.round(48 * context.getResources().getDisplayMetrics().density));
        form.addView(spinner);
        return spinner;
    }
}
