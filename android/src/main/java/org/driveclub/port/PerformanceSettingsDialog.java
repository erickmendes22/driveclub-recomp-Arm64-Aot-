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
        label(form, "Limite e cadência", true);
        RadioGroup modes = new RadioGroup(activity);
        String[] frames = {"30 FPS · original", "60 FPS · cadência fixa", "Desbloqueado · experimental",
                "FPS variável · limite ajustável"};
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
        label(form, "Limite do modo variável", true);
        String[] limits = new String[PerformanceSettings.VARIABLE_FPS_LIMITS.length];
        int selectedLimit = 0;
        for (int i = 0; i < limits.length; ++i) {
            int fps = PerformanceSettings.VARIABLE_FPS_LIMITS[i];
            limits[i] = fps + " FPS" + (fps >= 90 ? " · experimental" : "");
            if (fps == current.variableFpsLimit) selectedLimit = i;
        }
        Spinner limit = spinner(form, limits, selectedLimit, "Selecionar limite do modo variável");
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
        label(form, "Reconstrução temporal", true);
        Spinner fsr = spinner(form, PerformanceSettings.RenderOptions.FSR_LABELS, render.fsrMode,
                "Selecionar modo FSR");
        label(form, "AA nativo usa a resolução interna selecionada. Qualidade, Equilibrado e Desempenho calculam a resolução interna a partir da saída.", false);

        label(form, "Resolução interna", true);
        Spinner internal = resolution(form, PerformanceSettings.INTERNAL_HEIGHTS, current.internalHeight,
                "Selecionar resolução interna");
        label(form, "Reduzir essa resolução diminui o trabalho de renderização.", false);
        label(form, "Saída do jogo", true);
        Spinner output = resolution(form, PerformanceSettings.OUTPUT_HEIGHTS, current.outputHeight,
                "Selecionar resolução de saída do jogo");
        label(form, "Imagem entregue pelo jogo. A superfície da tela pode ter outro tamanho.", false);

        CheckBox vrs = checkbox(form, "VRS 2×2 na geometria da cena (Adreno)",
                render.sceneVrs);
        label(form, "Reduz o sombreamento em superfícies opacas da pista e dos reflexos. Requer suporte do driver.", false);
        CheckBox adpf = checkbox(form, "ADPF · dicas de desempenho ao Android", render.adpf);
        adpf.setEnabled(android.os.Build.VERSION.SDK_INT >= 31);
        CheckBox affinity = checkbox(form, "Afinidade dos gravadores (Adreno)", render.recordingAffinity);
        adpf.setOnCheckedChangeListener((button, checked) -> affinity.setEnabled(!checked));
        affinity.setEnabled(!adpf.isChecked());
        label(form, "O ADPF assume o escalonamento dos gravadores quando o aparelho oferece suporte.", false);
        form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        if (section != 1) sections.addView(form);
        label(form, "Efeitos do executável", true);
        CheckBox blur = checkbox(form, "Desativar desfoque de movimento e de profundidade", current.disableMotionBlur);
        TextView blurNote = label(form, "Ao aplicar FSR 3.1, o patch de desfoque é desativado para preservar os dados temporais da cena.", false);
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
        CheckBox ssr = checkbox(form, "Desativar reflexos em espaço de tela (SSR)", current.hasPatch(PerformanceSettings.PATCH_NO_SSR));
        CheckBox heat = checkbox(form, "Desativar a miragem de calor", current.hasPatch(PerformanceSettings.PATCH_NO_HEAT_HAZE));
        CheckBox fxaa = checkbox(form, "Desativar o passe adicional de FXAA", current.hasPatch(PerformanceSettings.PATCH_NO_FXAA));
        CheckBox lensDust = checkbox(form, "Desativar poeira na lente", current.hasPatch(PerformanceSettings.PATCH_NO_LENS_DUST));
        CheckBox aoVolumes = checkbox(form, "Desativar volumes de oclusão ambiente",
                current.hasPatch(PerformanceSettings.PATCH_NO_AO_VOLUMES));
        label(form, "Renderização da cena", true);
        CheckBox objectCulling = checkbox(form, "Seleção original de objetos distantes",
                render.originalObjectCulling);
        label(form, "Reduz o trabalho de desenho. Desative para manter mais detalhes à distância.", false);
        CheckBox mirrors = checkbox(form, "Alternar atualizações dos objetos menores nos reflexos", render.alternateMirrorDraws);
        label(form, "Experimental. Alguns detalhes dos retrovisores e reflexos se atualizam com metade da frequência.", false);
        CheckBox shadows = checkbox(form, "Reduzir sombras de objetos pequenos e distantes", render.originalShadowCulling);
        label(form, "Usa o limiar original do jogo para selecionar quais objetos projetam sombras.", false);
        label(form, "Perfil local da corrida", true);
        CheckBox distantCasters = checkbox(form, "Menos sombras de objetos pequenos distantes",
                (render.archivePatches & ArchiveQuality.DISTANT_CASTERS) != 0);
        CheckBox mirrorLod = checkbox(form, "Cenário mais leve no retrovisor",
                (render.archivePatches & ArchiveQuality.MIRROR_LOD) != 0);
        CheckBox distantFilter = checkbox(form, "Filtro mais leve nas sombras distantes",
                (render.archivePatches & ArchiveQuality.DISTANT_FILTER) != 0);
        CheckBox localSpots = checkbox(form, "Limitar sombras de luzes locais",
                (render.archivePatches & ArchiveQuality.LOCAL_SPOTS) != 0);
        label(form, "O menu em jogo mostra quais patches da corrida foram carregados.", false);
        label(form, "Modo foto", true);
        label(form, "As duas opções abaixo afetam somente o modo foto.", false);
        CheckBox photoProcessing = checkbox(form, "Modo foto: desativar processamento adicional", current.disablePhotomodeProcessing);
        label(form, "Reduz o processamento do modo foto e pode mudar a aparência da captura.", false);
        CheckBox photoCamera = checkbox(form, "Modo foto: liberar limites da câmera", current.freePhotomodeCamera);
        label(form, "Remove os limites de distância, altura e colisão da câmera do modo foto.", false);
        label(form, "As alterações valem na próxima abertura do jogo.", false);
        return new AlertDialog.Builder(activity).setTitle(section == 2 ? "Patches" : "Gráficos e desempenho").setView(scroll)
                .setNegativeButton("Cancelar", null)
                .setPositiveButton("Aplicar", (dialog, which) -> {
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
                        android.widget.Toast.makeText(activity, "Não foi possível salvar as opções de renderização",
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
