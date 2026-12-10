package org.driveclub.port;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.Locale;

/** The same live controls as the game, without starting native code or opening game files. */
public final class ControlsPreviewActivity extends Activity {
    private RacingControls controls;
    private PerformanceHud performanceHud;
    private PerformanceHud.Source performanceSource = () -> null;
    private Button hudToggle;
    private LinearLayout editorPanel;
    private boolean editingWheel;

    @Override protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(AppLanguage.wrap(base));
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        boolean performancePreview = getIntent().getBooleanExtra("performancePreview", false);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setDecorFitsSystemWindows(false);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xff10151d);
        ImageView backdrop = new ImageView(this);
        backdrop.setImageResource(R.drawable.garage_cover);
        backdrop.setScaleType(ImageView.ScaleType.CENTER_CROP);
        backdrop.setColorFilter(0x65101521);
        backdrop.setImportantForAccessibility(android.view.View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        root.addView(backdrop, new FrameLayout.LayoutParams(-1, -1));

        controls = new RacingControls(this);
        if (!performancePreview) {
            PlayOverlaySettings.read(this).apply(this, controls);
            controls.setVisibility(android.view.View.VISIBLE);
        }
        root.addView(controls, new FrameLayout.LayoutParams(-1, -1));

        if (performancePreview) {
            TextView heading = text(getString(R.string.preview_hud_header), 17, 0xfff4f6fa);
            heading.setTypeface(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD);
            FrameLayout.LayoutParams headingFrame = new FrameLayout.LayoutParams(-1, -2, Gravity.TOP);
            headingFrame.topMargin = dp(112);
            root.addView(heading, headingFrame);
        } else {
            editorPanel = new LinearLayout(this);
            editorPanel.setOrientation(LinearLayout.VERTICAL);
            editorPanel.setPadding(dp(15), dp(12), dp(15), dp(12));
            editorPanel.setBackground(tile(0xee191b26, true));
            FrameLayout.LayoutParams editorFrame =
                    new FrameLayout.LayoutParams(dp(320), -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
            editorFrame.topMargin = dp(15);
            root.addView(editorPanel, editorFrame);
            editingWheel = getIntent().getBooleanExtra("editWheel", false);
            refreshEditor();
        }

        Button back = new OverlayButton(this, "‹", getString(R.string.preview_back));
        back.setOnClickListener(v -> finish());
        LinearLayout toolbar = new LinearLayout(this);
        toolbar.setBaselineAligned(false);
        toolbar.setGravity(Gravity.CENTER_VERTICAL);
        toolbar.addView(back);
        FrameLayout.LayoutParams backParams = new FrameLayout.LayoutParams(-2, dp(48), Gravity.TOP | Gravity.START);
        backParams.setMargins(dp(12), dp(8), 0, 0);
        root.addView(toolbar, backParams);
        if (performancePreview) {
            hudToggle = new OverlayButton(this, "HUD", getString(R.string.change_hud));
            toolbar.addView(hudToggle);
            performanceHud = new PerformanceHud(this, () -> performanceSource.sample());
            // A preview always opens visibly; it never rewrites the preference used in a game.
            performanceHud.setMode(PerformanceSettings.HUD_COMPACT);
            root.addView(performanceHud, new FrameLayout.LayoutParams(dp(152), -2, Gravity.TOP | Gravity.START));
            updateHudButton();
            hudToggle.setOnClickListener(v -> {
                performanceHud.setMode((performanceHud.getMode() + 1) % 3);
                updateHudButton();
            });
            root.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) ->
                    performanceHud.positionBetween(root, toolbar, controls));
        }
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets cutout = insets.getInsets(WindowInsets.Type.displayCutout());
            v.setPadding(cutout.left, cutout.top, cutout.right, cutout.bottom);
            return insets;
        });
        setContentView(root);
        // PhoneWindow creates its DecorView during setContentView. Querying the
        // insets controller before that throws on Android 15.
        WindowInsetsController bars = getWindow().getInsetsController();
        if (bars != null) {
            bars.hide(WindowInsets.Type.systemBars());
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        }
    }

    /** Public view surface for the preview and Android MotionEvent integration tests. */
    public RacingControls getControls() { return controls; }

    PerformanceHud getPerformanceHud() { return performanceHud; }
    // Instrumentation supplies snapshots without loading the ARM64 runtime.
    // The normal preview source remains unavailable; it never fabricates a frame rate.
    void setPerformanceSource(PerformanceHud.Source source) {
        performanceSource = source;
        if (performanceHud != null) performanceHud.refresh();
    }

    private void updateHudButton() {
        int mode = performanceHud.getMode();
        hudToggle.setContentDescription(getString(R.string.hud_change_accessibility, getString(mode == 0 ? R.string.compact : mode == 1 ? R.string.detailed : R.string.hidden), getString(mode == 0 ? R.string.detailed : mode == 1 ? R.string.hidden : R.string.compact).toLowerCase(getResources().getConfiguration().getLocales().get(0))));
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }
    private TextView text(String value, int size, int color) {
        TextView view = new TextView(this);
        view.setText(value); view.setTextSize(size); view.setTextColor(color); view.setGravity(Gravity.CENTER);
        return view;
    }
    private android.graphics.drawable.Drawable tile(int color, boolean outlined) {
        android.graphics.drawable.GradientDrawable background = new android.graphics.drawable.GradientDrawable();
        background.setColor(color);
        background.setCornerRadius(dp(outlined ? 14 : 9));
        if (outlined) background.setStroke(dp(1), 0xff46495d);
        return background;
    }

    private void refreshEditor() {
        controls.setEditingWheel(editingWheel);
        editorPanel.removeAllViews();
        TextView heading = text(getString(editingWheel ? R.string.wheel_position : R.string.controls_hud), 19, 0xfff5f6fa);
        heading.setGravity(Gravity.START);
        heading.setTypeface(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD);
        editorPanel.addView(heading);
        if (editingWheel) {
            TextView hint = text(getString(R.string.drag_wheel_hint), 12, 0xffc4c7d4);
            hint.setGravity(Gravity.START);
            hint.setPadding(0, dp(5), 0, 0);
            editorPanel.addView(hint);
        }
        LinearLayout actions = new LinearLayout(this);
        actions.setPadding(0, dp(9), 0, 0);
        editorPanel.addView(actions);
        if (editingWheel) {
            editorAction(actions, R.string.reset_wheel, false, controls::resetWheelCenter);
            editorAction(actions, R.string.save_wheel, true, () -> {
                try {
                    PlayOverlaySettings.saveWheelCenter(this, controls.wheelCenter());
                    editingWheel = false;
                    refreshEditor();
                } catch (java.io.IOException error) {
                    android.widget.Toast.makeText(this, R.string.save_render_failure, android.widget.Toast.LENGTH_SHORT).show();
                }
            });
        } else {
            editorAction(actions, R.string.edit_wheel, true, () -> {
                editingWheel = true;
                refreshEditor();
            });
        }
    }

    private void editorAction(LinearLayout actions, int title, boolean primary, Runnable selected) {
        Button action = new Button(this, null, android.R.attr.borderlessButtonStyle);
        action.setText(title);
        action.setTextColor(0xfffafafa);
        action.setTextSize(13);
        action.setAllCaps(false);
        action.setPadding(dp(8), 0, dp(8), 0);
        action.setStateListAnimator(null);
        action.setBackground(new android.graphics.drawable.RippleDrawable(
                android.content.res.ColorStateList.valueOf(0x38ffffff),
                tile(primary ? 0xffb82440 : 0xff292b37, false), null));
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(0, dp(43), 1);
        if (actions.getChildCount() != 0) layout.leftMargin = dp(7);
        actions.addView(action, layout);
        action.setOnClickListener(v -> selected.run());
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused && controls != null) controls.releaseAll();
    }
    @Override protected void onPause() {
        if (controls != null) controls.releaseAll();
        if (performanceHud != null) performanceHud.stop();
        super.onPause();
    }
    @Override protected void onResume() {
        super.onResume();
        if (performanceHud != null) performanceHud.start();
    }
    @Override protected void onDestroy() {
        if (performanceHud != null) performanceHud.stop();
        super.onDestroy();
    }
}
