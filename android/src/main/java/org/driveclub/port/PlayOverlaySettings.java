package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.PointF;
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
        controls.configure(SCALE[size], ALPHA[opacity], CURVE[steering], enabledMethod, wheelPosition,
                readWheelCenter(context));
        controls.setVisibility(visible ? View.VISIBLE : View.GONE);
    }

    static PointF readWheelCenter(Context context) {
        try {
            String[] fields = read(context, "wheel-center").split(",", -1);
            if (fields.length == 2) {
                float x = Float.parseFloat(fields[0]), y = Float.parseFloat(fields[1]);
                if (Float.isFinite(x) && Float.isFinite(y) && x >= 0 && x <= .5f && y >= 0 && y <= 1)
                    return new PointF(x, y);
            }
        } catch (IOException | NumberFormatException ignored) {}
        return null;
    }

    static void saveWheelCenter(Context context, PointF point) throws IOException {
        write(new AtomicFile(new File(context.getFilesDir(), "wheel-center")), point.x + "," + point.y);
    }

    static boolean isScreenFilled(Context context) {
        try { return "1".equals(read(context, "fill-screen")); }
        catch (IOException ignored) { return false; }
    }

    static void saveScreenFilled(Context context, boolean filled) throws IOException {
        write(new AtomicFile(new File(context.getFilesDir(), "fill-screen")), filled ? "1" : "0");
    }

    private static String read(Context context, String name) throws IOException {
        return new String(new AtomicFile(new File(context.getFilesDir(), name)).readFully(), StandardCharsets.US_ASCII);
    }

    private static void save(Context context, String value) throws IOException {
        write(file(context), value);
    }

    private static void write(AtomicFile file, String value) throws IOException {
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
        visible.setPadding(Math.round(padding * .5f), 0, Math.round(padding * .5f), 0);
        visible.setMinHeight(Math.round(padding * 2.25f));
        visible.setBackground(GarageChoices.panel(activity, false));
        form.addView(visible);
        Spinner size = choice(form, activity.getString(R.string.control_size), sizes, current.size);
        Spinner opacity = choice(form, activity.getString(R.string.button_visibility), opacities, current.opacity);
        boolean tilt = TiltSteering.available(activity);
        Spinner method = choice(form, activity.getString(R.string.steering_method), tilt ? methods : new String[]{activity.getString(R.string.wheel), activity.getString(R.string.arrows)},
                tilt || current.method != TILT ? current.method : WHEEL);
        Spinner steering = choice(form, activity.getString(R.string.steering_sensitivity), steeringLevels, current.steering);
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
                                + current.wheelPosition);
                        PerformanceSettings.saveHudMode(activity, hud.getSelectedItemPosition());
                    } catch (IOException failure) {
                        Toast.makeText(activity, failure.getMessage(), Toast.LENGTH_LONG).show();
                    }
                    applied.run();
                }).show();
    }

    private static Spinner choice(LinearLayout form, String label, String[] items, int selected) {
        Context context = form.getContext();
        LinearLayout row = new LinearLayout(context);
        row.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(12 * context.getResources().getDisplayMetrics().density);
        row.setPadding(pad, pad / 2, pad, 0);
        row.setBackground(GarageChoices.panel(context, false));
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, -2);
        layout.topMargin = pad / 2;
        form.addView(row, layout);
        TextView title = new TextView(context);
        title.setText(label);
        title.setTextColor(0xffc3c5d2);
        row.addView(title);
        Spinner spinner = new Spinner(context);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(context, android.R.layout.simple_spinner_item, items);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        spinner.setSelection(selected);
        spinner.setContentDescription(label);
        spinner.setMinimumHeight(Math.round(48 * context.getResources().getDisplayMetrics().density));
        row.addView(spinner);
        return spinner;
    }
}
