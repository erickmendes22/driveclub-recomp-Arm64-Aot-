package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Typeface;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;

/** Edits locally prepared patches and runtime graphics options. */
final class PerformanceSettingsDialog {
    interface Apply { void apply(PerformanceSettings settings); }

    static AlertDialog create(Activity activity, PerformanceSettings current, Apply apply) {
        float density = activity.getResources().getDisplayMetrics().density;
        LinearLayout form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(20 * density);
        form.setPadding(padding, Math.round(8 * density), padding, Math.round(16 * density));
        ScrollView scroll = new ScrollView(activity);
        scroll.addView(form);
        Button target60 = new Button(activity);
        target60.setText("Preencher perfil Meta 60 FPS");
        form.addView(target60);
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

        label(form, "Resolução interna", true);
        Spinner internal = resolution(form, PerformanceSettings.INTERNAL_HEIGHTS, current.internalHeight,
                "Selecionar resolução interna");
        label(form, "Reduzir essa resolução diminui o trabalho de renderização.", false);
        label(form, "Saída do jogo", true);
        Spinner output = resolution(form, PerformanceSettings.OUTPUT_HEIGHTS, current.outputHeight,
                "Selecionar resolução de saída do jogo");
        label(form, "Imagem entregue pelo jogo. A superfície da tela pode ter outro tamanho.", false);

        CheckBox blur = checkbox(form, "Desativar desfoque de movimento e de profundidade", current.disableMotionBlur);
        CheckBox drawWork = checkbox(form, "Reduzir carga de desenho", current.reduceDrawWork);
        label(form, "Usa a distância de visibilidade original para cenário e sombras. No modo SDR, compõe a imagem no tamanho da saída do jogo.", false);
        target60.setOnClickListener(clicked -> {
            modes.check(ids[PerformanceSettings.VARIABLE]);
            limit.setSelection(java.util.Arrays.binarySearch(PerformanceSettings.VARIABLE_FPS_LIMITS, 60));
            internal.setSelection(java.util.Arrays.binarySearch(PerformanceSettings.INTERNAL_HEIGHTS, 540));
            output.setSelection(java.util.Arrays.binarySearch(PerformanceSettings.OUTPUT_HEIGHTS, 720));
            blur.setChecked(true);
            drawWork.setChecked(true);
            scroll.smoothScrollTo(0, modes.getTop());
        });
        label(form, "Modo foto", true);
        label(form, "As duas opções abaixo afetam somente o modo foto.", false);
        CheckBox photoProcessing = checkbox(form, "Modo foto: desativar processamento adicional", current.disablePhotomodeProcessing);
        label(form, "Reduz o processamento do modo foto e pode mudar a aparência da captura.", false);
        CheckBox photoCamera = checkbox(form, "Modo foto: liberar limites da câmera", current.freePhotomodeCamera);
        label(form, "Remove os limites de distância, altura e colisão da câmera do modo foto.", false);
        label(form, "As opções valem na próxima abertura do jogo. Mudanças de resolução, cadência e patches são preparadas neste aparelho.", false);
        return new AlertDialog.Builder(activity).setTitle("Gráficos e desempenho").setView(scroll)
                .setNegativeButton("Cancelar", null)
                .setPositiveButton("Aplicar", (dialog, which) -> {
                    int mode = current.frameMode;
                    for (int i = 0; i < ids.length; ++i) if (modes.getCheckedRadioButtonId() == ids[i]) mode = i;
                    apply.apply(new PerformanceSettings(mode,
                            PerformanceSettings.INTERNAL_HEIGHTS[internal.getSelectedItemPosition()],
                            PerformanceSettings.OUTPUT_HEIGHTS[output.getSelectedItemPosition()], blur.isChecked(),
                            PerformanceSettings.VARIABLE_FPS_LIMITS[limit.getSelectedItemPosition()],
                            photoProcessing.isChecked(), photoCamera.isChecked(), drawWork.isChecked()));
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
