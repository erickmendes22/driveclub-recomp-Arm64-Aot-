package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;
import java.io.IOException;

/** Five profiles over the existing runtime and executable patch settings. */
final class PatchSettingsDialog {
    private static final int POST_EFFECTS = PerformanceSettings.PATCH_NO_HEAT_HAZE
            | PerformanceSettings.PATCH_NO_FXAA | PerformanceSettings.PATCH_NO_LENS_DUST
            | PerformanceSettings.PATCH_NO_AO_VOLUMES;
    private static final int SHADOW_PATCHES = ArchiveQuality.DISTANT_CASTERS
            | ArchiveQuality.DISTANT_FILTER | ArchiveQuality.LOCAL_SPOTS;

    static AlertDialog create(Activity activity, PerformanceSettings current, PerformanceSettingsDialog.Apply apply) {
        PerformanceSettings.RenderOptions render = PerformanceSettings.readRenderOptions(activity);
        LinearLayout form = new LinearLayout(activity);
        form.setOrientation(LinearLayout.VERTICAL);
        form.setPadding(dp(activity, 20), dp(activity, 4), dp(activity, 20), dp(activity, 12));
        Group shadows = new Group(form, R.string.group_shadows, R.string.group_shadows_hint,
                render.originalShadowCulling || (render.archivePatches & SHADOW_PATCHES) != 0);
        Group reflections = new Group(form, R.string.group_reflections, R.string.group_reflections_hint,
                current.hasPatch(PerformanceSettings.PATCH_NO_SSR) || render.alternateMirrorDraws
                        || (render.archivePatches & ArchiveQuality.MIRROR_LOD) != 0);
        Group effects = new Group(form, R.string.group_effects, R.string.group_effects_hint,
                current.disableMotionBlur || (current.graphicsPatches & POST_EFFECTS) != 0);
        Group geometry = new Group(form, R.string.group_geometry, R.string.group_geometry_hint,
                render.originalObjectCulling);
        Group photo = new Group(form, R.string.photo_mode, R.string.group_photo_hint,
                current.disablePhotomodeProcessing || current.freePhotomodeCamera);
        TextView note = new TextView(activity);
        if (render.fsrMode >= PerformanceSettings.RenderOptions.LITE_GPU) {
            note.setText(activity.getString(R.string.group_fsr_hint).replace("FSR 3.1", "FSR 4.1.2 Lite"));
        } else {
            note.setText(render.fsrMode == 0 ? R.string.next_launch : R.string.group_fsr_hint);
        }
        note.setTextSize(13);
        note.setTextColor(0xffb8b9c6);
        form.addView(note);

        ScrollView scroll = new ScrollView(activity);
        scroll.addView(form);
        return new AlertDialog.Builder(activity).setTitle(R.string.patches).setView(scroll)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.apply, (dialog, which) -> {
                    int archive = shadows.bits(render.archivePatches, SHADOW_PATCHES);
                    archive = reflections.bits(archive, ArchiveQuality.MIRROR_LOD);
                    int executable = effects.bits(current.graphicsPatches, POST_EFFECTS);
                    executable = reflections.bits(executable, PerformanceSettings.PATCH_NO_SSR);
                    try {
                        PerformanceSettings.saveRenderOptions(activity, new PerformanceSettings.RenderOptions(
                                render.sceneVrs, render.fsrMode, reflections.value(render.alternateMirrorDraws),
                                shadows.value(render.originalShadowCulling), render.adpf, render.recordingAffinity,
                                geometry.value(render.originalObjectCulling), archive));
                    } catch (IOException failure) {
                        Toast.makeText(activity, R.string.save_render_failure, Toast.LENGTH_LONG).show();
                        return;
                    }
                    apply.apply(new PerformanceSettings(current.frameMode, current.internalHeight, current.outputHeight,
                            render.fsrMode == 0 && effects.value(current.disableMotionBlur), current.variableFpsLimit,
                            photo.value(current.disablePhotomodeProcessing), photo.value(current.freePhotomodeCamera),
                            executable));
                }).create();
    }

    private static int dp(android.content.Context context, int value) {
        return Math.round(context.getResources().getDisplayMetrics().density * value);
    }

    /** A group the user leaves alone preserves individual selections saved by earlier builds. */
    private static final class Group {
        private final Switch toggle;
        private boolean touched;

        Group(LinearLayout form, int title, int explanation, boolean checked) {
            android.content.Context context = form.getContext();
            LinearLayout tile = new LinearLayout(context);
            tile.setOrientation(LinearLayout.VERTICAL);
            int inset = dp(context, 12);
            tile.setPadding(inset, dp(context, 3), inset, dp(context, 10));
            GradientDrawable surface = new GradientDrawable();
            surface.setColor(0xff252733);
            surface.setCornerRadius(dp(context, 11));
            tile.setBackground(surface);

            toggle = new Switch(context);
            toggle.setMinHeight(dp(context, 45));
            toggle.setText(title);
            toggle.setTextColor(Color.WHITE);
            toggle.setTypeface(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD);
            toggle.setChecked(checked);
            toggle.setOnCheckedChangeListener((view, value) -> touched = true);
            tile.addView(toggle, -1, -2);
            TextView hint = new TextView(context);
            hint.setText(explanation);
            hint.setTextColor(0xffc4c5d1);
            hint.setTextSize(13);
            tile.addView(hint);
            LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, -2);
            layout.bottomMargin = dp(context, 8);
            form.addView(tile, layout);
        }

        boolean value(boolean original) { return touched ? toggle.isChecked() : original; }

        int bits(int original, int mask) {
            if (!touched) return original;
            return toggle.isChecked() ? original | mask : original & ~mask;
        }
    }
}
