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
        return create(activity, current, apply, 0);
    }

    static AlertDialog create(Activity activity, PerformanceSettings current, Apply apply, boolean patches) {
        return create(activity, current, apply, patches ? 2 : 1);
    }

    private static AlertDialog create(Activity activity, PerformanceSettings current, Apply apply, int section) {
        float density = activity.getResources().getDisplayMetrics().density;
        LinearLayout sections = new LinearLayout(activity);
        sections.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(20 * density);
        sections.setPadding(padding, Math.round(8 * density), padding, Math.round(16 * density));
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(sections);
        LinearLayout form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        if (section != 2) sections.addView(form);
        label(form, activity.getString(R.string.frame_timing), true);
        RadioGroup modes = new RadioGroup(activity);
        String[] frames = {activity.getString(R.string.fps_30), activity.getString(R.string.fps_60), activity.getString(R.string.fps_unlocked),
                activity.getString(R.string.fps_variable)};
        int[] ids = new int[frames.length];
        for (int i = 0; i < frames.length; ++i) {
            RadioButton choice = new RadioButton(activity);
            ids[i] = View.generateViewId();
            choice.setId(ids[i]); choice.setText(frames[i]); choice.setTextSize(15);
            choice.setMinHeight(Math.round(48 * density));
            modes.addView(choice);
        }
        modes.check(ids[current.frameMode]);
        form.addView(modes);
        label(form, activity.getString(R.string.variable_limit), true);
        String[] limits = new String[PerformanceSettings.VARIABLE_FPS_LIMITS.length];
        int selectedLimit = 0;
        for (int i = 0; i < limits.length; ++i) {
            int fps = PerformanceSettings.VARIABLE_FPS_LIMITS[i];
            limits[i] = fps + " FPS" + (fps >= 90 ? " · experimental" : "");
            if (fps == current.variableFpsLimit) selectedLimit = i;
        }
        Spinner limit = spinner(form, limits, selectedLimit, activity.getString(R.string.select_variable_limit));
        limit.setEnabled(current.frameMode == PerformanceSettings.VARIABLE);
        TextView timing = label(form, timingNote(current.frameMode, current.variableFpsLimit), false);
        modes.setOnCheckedChangeListener((group, id) -> {
            for (int i = 0; i < ids.length; ++i) if (ids[i] == id) {
                limit.setEnabled(i == PerformanceSettings.VARIABLE);
                timing.setText(timingNote(i, PerformanceSettings.VARIABLE_FPS_LIMITS[limit.getSelectedItemPosition()]));
            }
        });
        limit.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                for (int i = 0; i < ids.length; ++i) if (modes.getCheckedRadioButtonId() == ids[i])
                    timing.setText(timingNote(i, PerformanceSettings.VARIABLE_FPS_LIMITS[position]));
            }
            @Override public void onNothingSelected(AdapterView<?> parent) {}
        });

        PerformanceSettings.RenderOptions render = PerformanceSettings.readRenderOptions(activity);
        label(form, activity.getString(R.string.temporal_reconstruction), true);
        Spinner fsr = spinner(form, PerformanceSettings.RenderOptions.fsrLabels(activity), render.fsrMode,
                activity.getString(R.string.select_fsr));
        label(form, activity.getString(R.string.fsr_hint), false);

        label(form, activity.getString(R.string.internal_resolution), true);
        Spinner internal = resolution(form, PerformanceSettings.INTERNAL_HEIGHTS, current.internalHeight,
                activity.getString(R.string.select_internal));
        label(form, activity.getString(R.string.internal_hint), false);
        label(form, activity.getString(R.string.game_output), true);
        Spinner output = resolution(form, PerformanceSettings.OUTPUT_HEIGHTS, current.outputHeight,
                activity.getString(R.string.select_output));
        label(form, activity.getString(R.string.output_hint), false);

        CheckBox vrs = checkbox(form, activity.getString(R.string.vrs_geometry),
                render.sceneVrs);
        label(form, activity.getString(R.string.vrs_hint), false);
        CheckBox adpf = checkbox(form, "ADPF · dicas de desempenho ao Android", render.adpf);
        adpf.setEnabled(android.os.Build.VERSION.SDK_INT >= 31);
        CheckBox affinity = checkbox(form, "Afinidade dos gravadores (Adreno)", render.recordingAffinity);
        adpf.setOnCheckedChangeListener((button, checked) -> affinity.setEnabled(!checked));
        affinity.setEnabled(!adpf.isChecked());
        label(form, "O ADPF assume o escalonamento dos gravadores quando o aparelho oferece suporte.", false);
        form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        if (section != 1) sections.addView(form);
        label(form, activity.getString(R.string.executable_effects), true);
        CheckBox blur = checkbox(form, activity.getString(R.string.disable_blur), current.disableMotionBlur);
        TextView blurNote = label(form, activity.getString(R.string.fsr_blur), false);
        internal.setEnabled(!render.fsrScalesScene());
        blur.setEnabled(render.fsrMode == 0);
        blurNote.setVisibility(render.fsrMode == 0 ? View.GONE : View.VISIBLE);
        fsr.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                internal.setEnabled(position <= 1);
                blur.setEnabled(position == 0);
                blurNote.setVisibility(position == 0 ? View.GONE : View.VISIBLE);
            }
            @Override public void onNothingSelected(AdapterView<?> parent) {}
        });
        CheckBox ssr = checkbox(form, activity.getString(R.string.disable_ssr), current.hasPatch(PerformanceSettings.PATCH_NO_SSR));
        CheckBox heat = checkbox(form, activity.getString(R.string.disable_haze), current.hasPatch(PerformanceSettings.PATCH_NO_HEAT_HAZE));
        CheckBox fxaa = checkbox(form, activity.getString(R.string.disable_fxaa), current.hasPatch(PerformanceSettings.PATCH_NO_FXAA));
        CheckBox lensDust = checkbox(form, activity.getString(R.string.disable_dust), current.hasPatch(PerformanceSettings.PATCH_NO_LENS_DUST));
        CheckBox aoVolumes = checkbox(form, activity.getString(R.string.disable_ao),
                current.hasPatch(PerformanceSettings.PATCH_NO_AO_VOLUMES));
        label(form, activity.getString(R.string.scene_rendering), true);
        CheckBox objectCulling = checkbox(form, activity.getString(R.string.original_object_culling),
                render.originalObjectCulling);
        label(form, activity.getString(R.string.culling_hint), false);
        CheckBox mirrors = checkbox(form, activity.getString(R.string.alternate_mirrors), render.alternateMirrorDraws);
        label(form, "Experimental. Alguns detalhes dos retrovisores e reflexos se atualizam com metade da frequência.", false);
        CheckBox shadows = checkbox(form, activity.getString(R.string.reduced_shadows), render.originalShadowCulling);
        label(form, "Usa o limiar original do jogo para selecionar quais objetos projetam sombras.", false);
        label(form, activity.getString(R.string.local_race_profile), true);
        CheckBox distantCasters = checkbox(form, activity.getString(R.string.reduced_distant_casters),
                (render.archivePatches & ArchiveQuality.DISTANT_CASTERS) != 0);
        CheckBox mirrorLod = checkbox(form, activity.getString(R.string.lighter_mirror),
                (render.archivePatches & ArchiveQuality.MIRROR_LOD) != 0);
        CheckBox distantFilter = checkbox(form, activity.getString(R.string.lighter_shadow_filter),
                (render.archivePatches & ArchiveQuality.DISTANT_FILTER) != 0);
        CheckBox localSpots = checkbox(form, activity.getString(R.string.limit_local_shadows),
                (render.archivePatches & ArchiveQuality.LOCAL_SPOTS) != 0);
        label(form, "O menu em jogo mostra quais patches da corrida foram carregados.", false);
        label(form, activity.getString(R.string.photo_mode), true);
        label(form, activity.getString(R.string.only_photo), false);
        CheckBox photoProcessing = checkbox(form, "Modo foto: desativar processamento adicional", current.disablePhotomodeProcessing);
        label(form, "Reduz o processamento do modo foto e pode mudar a aparência da captura.", false);
        CheckBox photoCamera = checkbox(form, activity.getString(R.string.free_photo_camera), current.freePhotomodeCamera);
        label(form, activity.getString(R.string.photo_camera_hint), false);
        label(form, activity.getString(R.string.next_launch), false);
        return new AlertDialog.Builder(activity).setTitle(section == 2 ? activity.getString(R.string.patches) : activity.getString(R.string.graphics)).setView(scroll)
                .setNegativeButton(activity.getString(R.string.cancel), null)
                .setPositiveButton(activity.getString(R.string.apply), (dialog, which) -> {
                    int fsrMode = fsr.getSelectedItemPosition();
                    int archivePatches = (distantCasters.isChecked() ? ArchiveQuality.DISTANT_CASTERS : 0)
                            | (mirrorLod.isChecked() ? ArchiveQuality.MIRROR_LOD : 0)
                            | (distantFilter.isChecked() ? ArchiveQuality.DISTANT_FILTER : 0)
                            | (localSpots.isChecked() ? ArchiveQuality.LOCAL_SPOTS : 0);
                    try {
                        PerformanceSettings.saveRenderOptions(activity,
                                new PerformanceSettings.RenderOptions(vrs.isChecked(), fsrMode,
                                        mirrors.isChecked(), shadows.isChecked(), adpf.isChecked(), affinity.isChecked(),
                                        objectCulling.isChecked(), archivePatches));
                    } catch (java.io.IOException failure) {
                        android.widget.Toast.makeText(activity, activity.getString(R.string.save_render_failure),
                                android.widget.Toast.LENGTH_LONG).show();
                        return;
                    }
                    int mode = current.frameMode;
                    for (int i = 0; i < ids.length; ++i) if (modes.getCheckedRadioButtonId() == ids[i]) mode = i;
                    int patches = (ssr.isChecked() ? PerformanceSettings.PATCH_NO_SSR : 0)
                            | (heat.isChecked() ? PerformanceSettings.PATCH_NO_HEAT_HAZE : 0)
                            | (fxaa.isChecked() ? PerformanceSettings.PATCH_NO_FXAA : 0)
                            | (lensDust.isChecked() ? PerformanceSettings.PATCH_NO_LENS_DUST : 0)
                            | (aoVolumes.isChecked() ? PerformanceSettings.PATCH_NO_AO_VOLUMES : 0);
                    apply.apply(new PerformanceSettings(mode,
                            PerformanceSettings.INTERNAL_HEIGHTS[internal.getSelectedItemPosition()],
                            PerformanceSettings.OUTPUT_HEIGHTS[output.getSelectedItemPosition()],
                            fsrMode == 0 && blur.isChecked(),
                            PerformanceSettings.VARIABLE_FPS_LIMITS[limit.getSelectedItemPosition()],
                            photoProcessing.isChecked(), photoCamera.isChecked(), patches));
                }).create();
    }

    private static String timingNote(int mode, int limit) {
        return mode == PerformanceSettings.FIXED_60
                ? "Cadência de simulação fixa em 60. Se o aparelho não acompanhar, o jogo pode ficar lento."
                : mode == PerformanceSettings.UNLOCKED
                ? "Experimental: pode afetar câmera, replays e temporização, sobretudo acima de 120 FPS."
                : mode == PerformanceSettings.VARIABLE
                ? (limit >= 90 ? "Experimental: 90 e 120 FPS podem afetar câmera, replays e temporização. " : "")
                        + "A simulação acompanha o tempo dos quadros até o limite escolhido. Quedas prolongadas abaixo de 30 FPS ainda podem deixar o jogo lento."
                : "Preserva a cadência original do jogo. O limite não garante que o aparelho atinja 30 FPS.";
    }

    private static CheckBox checkbox(LinearLayout parent, String text, boolean checked) {
        CheckBox checkbox = new CheckBox(parent.getContext());
        checkbox.setText(text);
        checkbox.setTextSize(15);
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
        parent.addView(spinner, new LinearLayout.LayoutParams(-1,
                Math.round(48 * parent.getResources().getDisplayMetrics().density)));
        return spinner;
    }
}
