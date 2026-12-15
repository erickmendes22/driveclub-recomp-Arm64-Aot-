package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Typeface;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;

/** Edits only options implemented by the local patch compiler. */
final class PerformanceSettingsDialog {
    interface Apply { void apply(PerformanceSettings settings); }

    static AlertDialog create(Activity activity, PerformanceSettings current, Apply apply) {
        float density = activity.getResources().getDisplayMetrics().density;
        LinearLayout sections = new LinearLayout(activity);
        sections.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(20 * density);
        sections.setPadding(padding, Math.round(8 * density), padding, Math.round(16 * density));
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(sections);
        LinearLayout form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        sections.addView(form);
        label(form, activity.getString(R.string.frame_timing), true);
        RadioGroup modes = new RadioGroup(activity);
        String[] frames = {activity.getString(R.string.fps_30), activity.getString(R.string.fps_60), activity.getString(R.string.fps_unlocked),
                activity.getString(R.string.fps_variable)};
        int[] ids = new int[frames.length];
        for (int i = 0; i < frames.length; ++i) {
            RadioButton choice = new RadioButton(activity);
            ids[i] = View.generateViewId();
            choice.setId(ids[i]); choice.setText(frames[i]); choice.setTextSize(15);
            choice.setMinHeight(Math.round(45 * density));
            choice.setBackground(GarageChoices.panel(activity, i == current.frameMode));
            RadioGroup.LayoutParams row = new RadioGroup.LayoutParams(-1, -2);
            row.bottomMargin = Math.round(6 * density);
            modes.addView(choice, row);
        }
        modes.check(ids[current.frameMode]);
        form.addView(modes);
        label(form, activity.getString(R.string.variable_limit), true);
        String[] limits = new String[PerformanceSettings.VARIABLE_FPS_LIMITS.length];
        int selectedLimit = 0;
        for (int i = 0; i < limits.length; ++i) {
            int fps = PerformanceSettings.VARIABLE_FPS_LIMITS[i];
            limits[i] = fps + " FPS" + (fps >= 90 ? " · " + activity.getString(R.string.experimental) : "");
            if (fps == current.variableFpsLimit) selectedLimit = i;
        }
        Spinner limit = spinner(form, limits, selectedLimit, activity.getString(R.string.select_variable_limit));
        limit.setEnabled(current.frameMode == PerformanceSettings.VARIABLE);
        TextView timing = label(form, timingNote(activity, current.frameMode, current.variableFpsLimit), false);
        modes.setOnCheckedChangeListener((group, id) -> {
            for (int i = 0; i < group.getChildCount(); ++i)
                group.getChildAt(i).setBackground(GarageChoices.panel(activity, ids[i] == id));
            for (int i = 0; i < ids.length; ++i) if (ids[i] == id) {
                limit.setEnabled(i == PerformanceSettings.VARIABLE);
                timing.setText(timingNote(activity, i, PerformanceSettings.VARIABLE_FPS_LIMITS[limit.getSelectedItemPosition()]));
            }
        });
        limit.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                for (int i = 0; i < ids.length; ++i) if (modes.getCheckedRadioButtonId() == ids[i])
                    timing.setText(timingNote(activity, i, PerformanceSettings.VARIABLE_FPS_LIMITS[position]));
            }
            @Override public void onNothingSelected(AdapterView<?> parent) {}
        });

        PerformanceSettings.RenderOptions render = PerformanceSettings.readRenderOptions(activity);
        label(form, activity.getString(R.string.temporal_reconstruction), true);
        Spinner fsr = spinner(form, PerformanceSettings.RenderOptions.fsrLabels(activity), PerformanceSettings.RenderOptions.fsrSelection(render.fsrMode),
                activity.getString(R.string.select_fsr));
        Spinner preset = spinner(form, new String[]{
                activity.getString(R.string.available_fsr_quality) + " · 856 × 480",
                activity.getString(R.string.available_fsr_balanced) + " · 752 × 424",
                activity.getString(R.string.available_fsr_performance) + " · 640 × 360"},
                PerformanceSettings.RenderOptions.litePreset(render.fsrMode), "FSR 4.1.2 Lite");
        ((View) preset.getParent()).setVisibility(render.fsrMode >= 9 ? View.VISIBLE : View.GONE);
        label(form, activity.getString(R.string.fsr_hint), false);

        TextView internalTitle = label(form, activity.getString(R.string.internal_resolution), true);
        Spinner internal = resolution(form, PerformanceSettings.INTERNAL_HEIGHTS, current.internalHeight,
                activity.getString(R.string.select_internal));
        TextView internalHint = label(form, activity.getString(R.string.internal_hint), false);
        label(form, activity.getString(R.string.game_output), true);
        Spinner output = resolution(form, PerformanceSettings.OUTPUT_HEIGHTS, current.outputHeight,
                activity.getString(R.string.select_output));
        label(form, activity.getString(R.string.output_hint), false);

        CheckBox vrs = checkbox(form, activity.getString(R.string.vrs_geometry),
                render.sceneVrs);
        label(form, activity.getString(R.string.vrs_hint), false);
        CheckBox adpf = checkbox(form, activity.getString(R.string.adpf_label), render.adpf);
        adpf.setEnabled(android.os.Build.VERSION.SDK_INT >= 31);
        CheckBox affinity = checkbox(form, activity.getString(R.string.recording_affinity), render.recordingAffinity);
        adpf.setOnCheckedChangeListener((button, checked) -> affinity.setEnabled(!checked));
        affinity.setEnabled(!adpf.isChecked());
        label(form, activity.getString(R.string.adpf_hint), false);
        android.widget.Button pack = new android.widget.Button(activity);
        pack.setAllCaps(false);
        pack.setText(LitePack.ready(activity) ? "NPU · QAIRT 2.48.40 ✓" : "NPU · Download QAIRT (43 MB)");
        pack.setOnClickListener(v -> LitePack.request(activity, pack));
        form.addView(pack);
        pack.setVisibility(PerformanceSettings.RenderOptions.fsrSelection(render.fsrMode) == 6 ? View.VISIBLE : View.GONE);
        PerformanceSettings.Presentation presentation = PerformanceSettings.Presentation.read(activity);
        label(form, "ZeroFG · experimental", true);
        Spinner zero = spinner(form, new String[]{activity.getString(R.string.available_fsr_off),
                "ZeroFG 2×", "ZeroFG 3×", "ZeroFG 4×"}, presentation.multiplier - 1, "ZeroFG");
        CheckBox alternate = checkbox(form, activity.getString(R.string.alternate_mirrors), presentation.alternate);
        label(form, activity.getString(R.string.next_launch), false);
        internal.setEnabled(!render.fsrScalesScene());
        fsr.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                int selected = PerformanceSettings.RenderOptions.fsrModeForSelection(position);
                boolean lite = selected >= PerformanceSettings.RenderOptions.LITE_GPU;
                pack.setVisibility(selected == PerformanceSettings.RenderOptions.LITE_NPU ? View.VISIBLE : View.GONE);
                ((View) preset.getParent()).setVisibility(lite ? View.VISIBLE : View.GONE);
                int visibility = lite ? View.GONE : View.VISIBLE;
                internalTitle.setVisibility(visibility);
                internalHint.setVisibility(visibility);
                ((View) internal.getParent()).setVisibility(visibility);
                if (lite) output.setSelection(0);
                output.setEnabled(!lite);
                internal.setEnabled(!PerformanceSettings.RenderOptions.fsrScalesScene(selected));
            }
            @Override public void onNothingSelected(AdapterView<?> parent) {}
        });
        return new AlertDialog.Builder(activity).setTitle(R.string.graphics).setView(scroll)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.apply, (dialog, which) -> {
                    int fsrMode = PerformanceSettings.RenderOptions.fsrModeForSelection(fsr.getSelectedItemPosition(), Math.max(0, preset.getSelectedItemPosition()));
                    try {
                        PerformanceSettings.saveRenderOptions(activity,
                                new PerformanceSettings.RenderOptions(vrs.isChecked(), fsrMode,
                                        render.alternateMirrorDraws, render.originalShadowCulling,
                                        adpf.isChecked(), affinity.isChecked(), render.originalObjectCulling,
                                        render.archivePatches));
                        new PerformanceSettings.Presentation(zero.getSelectedItemPosition()+1,
                                alternate.isChecked()).save(activity);
                    } catch (java.io.IOException failure) {
                        android.widget.Toast.makeText(activity, R.string.save_render_failure,
                                android.widget.Toast.LENGTH_LONG).show();
                        return;
                    }
                    int mode = current.frameMode;
                    for (int i = 0; i < ids.length; ++i) if (modes.getCheckedRadioButtonId() == ids[i]) mode = i;
                    apply.apply(new PerformanceSettings(mode,
                            PerformanceSettings.INTERNAL_HEIGHTS[internal.getSelectedItemPosition()],
                            fsrMode >= PerformanceSettings.RenderOptions.LITE_GPU ? 720 : PerformanceSettings.OUTPUT_HEIGHTS[output.getSelectedItemPosition()],
                            fsrMode == 0 && current.disableMotionBlur,
                            PerformanceSettings.VARIABLE_FPS_LIMITS[limit.getSelectedItemPosition()],
                            current.disablePhotomodeProcessing, current.freePhotomodeCamera, current.graphicsPatches));
                }).create();
    }

    private static String timingNote(Activity activity, int mode, int limit) {
        return mode == PerformanceSettings.FIXED_60
                ? activity.getString(R.string.timing_fixed)
                : mode == PerformanceSettings.UNLOCKED
                ? activity.getString(R.string.timing_unlocked)
                : mode == PerformanceSettings.VARIABLE
                ? (limit >= 90 ? activity.getString(R.string.timing_high_warning) + " " : "")
                        + activity.getString(R.string.timing_variable)
                : activity.getString(R.string.timing_original);
    }

    private static CheckBox checkbox(LinearLayout parent, String text, boolean checked) {
        CheckBox checkbox = new CheckBox(parent.getContext());
        checkbox.setText(text);
        checkbox.setTextSize(15);
        checkbox.setBackground(GarageChoices.panel(parent.getContext(), false));
        checkbox.setMinHeight(Math.round(64 * parent.getResources().getDisplayMetrics().density));
        checkbox.setChecked(checked);
        parent.addView(checkbox);
        return checkbox;
    }

    private static TextView label(LinearLayout parent, String value, boolean title) {
        TextView text = new TextView(parent.getContext());
        text.setText(value); text.setTextSize(title ? 16 : 13);
        text.setTextColor(title ? 0xfffafafa : 0xffc0c1ca);
        if (title) text.setTypeface(Typeface.create("sans-serif-medium", 0));
        float d = parent.getResources().getDisplayMetrics().density;
        text.setPadding(0, Math.round((title ? 14 : 4) * d), 0, Math.round(5 * d));
        parent.addView(text, new LinearLayout.LayoutParams(-1, -2));
        return text;
    }

    private static Spinner resolution(LinearLayout parent, int[] heights, int selected, String description) {
        String[] labels = new String[heights.length];
        int selection = 0;
        for (int i = 0; i < heights.length; ++i) {
            labels[i] = PerformanceSettings.resolutionLabel(heights[i]);
            if (heights[i] == selected) selection = i;
        }
        return spinner(parent, labels, selection, description);
    }

    private static Spinner spinner(LinearLayout parent, String[] labels, int selection, String description) {
        Spinner spinner = new Spinner(parent.getContext());
        ArrayAdapter<String> adapter = new ArrayAdapter<>(parent.getContext(), android.R.layout.simple_spinner_item, labels);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter);
        spinner.setSelection(selection);
        spinner.setContentDescription(description);
        LinearLayout field = new LinearLayout(parent.getContext());
        field.setBackground(GarageChoices.panel(parent.getContext(), false));
        field.addView(spinner, -1, Math.round(48 * parent.getResources().getDisplayMetrics().density));
        parent.addView(field, -1, -2);
        return spinner;
    }
}
