package org.driveclub.port;

import android.content.Context;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.util.Locale;
import java.util.function.Consumer;
import java.util.function.LongSupplier;

/** Displays successful game presentations from native code, never Android UI refreshes. */
final class PerformanceHud extends LinearLayout {
    interface Source { double[] sample(); }
    private static final Locale PT = Locale.forLanguageTag("pt-BR");
    private static final long POLL_MS = 500, STALL_MS = 1000;
    private static final int WHITE = 0xfffafafa, MUTED = 0xffc9cdd5, RED = 0xffff6272;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Source source;
    private final LongSupplier clock;
    private final TextView readout, details;
    private int mode = PerformanceSettings.HUD_COMPACT;
    private boolean sampling;
    private Consumer<String> diagnostic = message -> {};
    private String sourceFailure;
    private boolean reportedFrames;
    private long lastFrameCount = -1, lastAdvanceMs;
    private String spoken = "Indicador de desempenho: aguardando frames do jogo";
    private final Runnable poll = new Runnable() {
        @Override public void run() {
            if (!sampling || !isAttachedToWindow() || mode == PerformanceSettings.HUD_HIDDEN) return;
            refresh();
            handler.postDelayed(this, POLL_MS);
        }
    };

    PerformanceHud(Context context, Source source) {
        this(context, source, SystemClock::uptimeMillis);
    }

    /** The clock/source are injected only by instrumentation; production uses the JNI snapshot. */
    PerformanceHud(Context context, Source source, LongSupplier clock) {
        super(context);
        this.source = source;
        this.clock = clock;
        setOrientation(VERTICAL);
        setPadding(dp(8), dp(5), dp(8), dp(5));
        GradientDrawable background = new GradientDrawable();
        // Same unobtrusive, single-row style as the GoW3/TLOU/Uncharted overlays.
        background.setColor(0xc013151b);
        background.setCornerRadius(dp(8));
        setBackground(background);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_NONE);
        setFocusable(true);
        setClickable(false);
        readout = line(14, WHITE, true);
        readout.setFontFeatureSettings("tnum");
        readout.setSingleLine(true);
        readout.setAutoSizeTextTypeUniformWithConfiguration(10, 14, 1, android.util.TypedValue.COMPLEX_UNIT_SP);
        details = line(11, MUTED, false);
        details.setPadding(0, dp(4), 0, 0);
        setMode(PerformanceSettings.HUD_COMPACT);
        show(Snapshot.unavailable(), clock.getAsLong());
    }

    private TextView line(int size, int color, boolean bold) {
        TextView text = new TextView(getContext());
        text.setTextColor(color);
        text.setTextSize(size);
        text.setIncludeFontPadding(false);
        text.setTypeface(Typeface.create(bold ? "sans-serif-medium" : "sans-serif", Typeface.NORMAL));
        text.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        addView(text, new LinearLayout.LayoutParams(-1, -2));
        return text;
    }

    void setDiagnosticListener(Consumer<String> listener) {
        diagnostic = listener == null ? message -> {} : listener;
    }

    void setMode(int value) {
        if (value < PerformanceSettings.HUD_COMPACT || value > PerformanceSettings.HUD_HIDDEN)
            throw new IllegalArgumentException("Modo do HUD inválido");
        mode = value;
        setVisibility(value == PerformanceSettings.HUD_HIDDEN ? GONE : VISIBLE);
        details.setVisibility(value == PerformanceSettings.HUD_DETAILED ? VISIBLE : GONE);
        handler.removeCallbacks(poll);
        if (value != PerformanceSettings.HUD_HIDDEN && isAttachedToWindow()) {
            if (sampling) handler.post(poll);
            else refresh();
        }
        requestLayout();
    }

    int getMode() { return mode; }
    String summary() { return spoken; }

    /** Layout against the real pad geometry; the parent already applies cutout insets. */
    void positionBetween(FrameLayout root, View toolbar, RacingControls controls) {
        android.graphics.Rect buttons = controls.getVisibility() == VISIBLE
                ? controls.getTopControlsBounds() : new android.graphics.Rect();
        int left = toolbar.getRight() + dp(8);
        int right = buttons.isEmpty() ? root.getWidth() - root.getPaddingRight() - dp(12)
                : controls.getLeft() + buttons.left - dp(8);
        int wanted = dp(mode == PerformanceSettings.HUD_DETAILED ? 214 : 152);
        int width = Math.max(1, Math.min(wanted, right - left));
        FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) getLayoutParams();
        // Anchor at the right edge of the available top strip, before Pause/Menu.
        int margin = Math.max(left, right - width) - root.getPaddingLeft();
        if (params.width == width && params.leftMargin == margin && params.topMargin == dp(8)) return;
        params.width = width; params.leftMargin = margin; params.topMargin = dp(8);
        setLayoutParams(params);
    }

    void start() {
        if (sampling) return;
        sampling = true;
        lastFrameCount = -1;
        lastAdvanceMs = clock.getAsLong();
        handler.removeCallbacks(poll);
        if (isAttachedToWindow() && mode != PerformanceSettings.HUD_HIDDEN) handler.post(poll);
    }

    void stop() {
        sampling = false;
        handler.removeCallbacks(poll);
        lastFrameCount = -1;
        sourceFailure = null;
        show(Snapshot.unavailable(), clock.getAsLong());
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        handler.removeCallbacks(poll);
        if (sampling && mode != PerformanceSettings.HUD_HIDDEN) handler.post(poll);
    }

    @Override protected void onDetachedFromWindow() {
        handler.removeCallbacks(poll);
        super.onDetachedFromWindow();
    }

    /** Public view behaviour for deterministic native-snapshot integration tests. */
    void refresh() {
        Snapshot snapshot;
        String failure = null;
        try {
            double[] values = source.sample();
            snapshot = Snapshot.read(values);
            if (values != null && !snapshot.valid) failure = "Resposta JNI inválida";
        } catch (RuntimeException | LinkageError unavailable) {
            snapshot = Snapshot.unavailable();
            failure = unavailable.getClass().getSimpleName();
        }
        if (failure != null && !failure.equals(sourceFailure))
            diagnostic.accept("Falha ao consultar FPS: " + failure);
        else if (failure == null && sourceFailure != null)
            diagnostic.accept("Consulta de FPS recuperada");
        sourceFailure = failure;
        show(snapshot, clock.getAsLong());
    }

    private void show(Snapshot snapshot, long now) {
        boolean advanced = snapshot.valid && snapshot.frames != lastFrameCount;
        if (advanced) {
            lastFrameCount = snapshot.frames;
            lastAdvanceMs = now;
        }
        double age = snapshot.ageMs;
        if (snapshot.valid && snapshot.frames > 0 && !advanced)
            age = Math.max(age, Math.max(0, now - lastAdvanceMs));
        boolean waiting = !snapshot.valid || snapshot.frames == 0 || snapshot.ageMs < 0 || snapshot.state == 0;
        boolean stalled = !waiting && (snapshot.state == 2 || age >= STALL_MS);
        boolean measured = !waiting && !stalled && snapshot.meanMs > 0 && snapshot.fps > 0;
        Context context = getContext();
        String main = sourceFailure != null ? context.getString(R.string.no_fps)
                : stalled ? "0,0 FPS" : measured ? String.format(PT, "%.1f FPS", snapshot.fps) : "— FPS";
        String timing = sourceFailure != null ? context.getString(R.string.measurement_failure)
                : stalled ? context.getString(R.string.no_frames_duration, age / 1000)
                : measured ? context.getString(R.string.frame_duration, snapshot.meanMs)
                : waiting ? context.getString(R.string.waiting_frames) : context.getString(R.string.measuring_frames);
        String visible = sourceFailure != null ? context.getString(R.string.no_fps)
                : measured ? String.format(PT, "%.0f FPS   %.1f ms", snapshot.fps, snapshot.meanMs)
                : stalled ? "0 FPS   — ms" : "— FPS   — ms";
        readout.setText(visible);
        readout.setTextColor(stalled || sourceFailure != null ? RED : WHITE);
        spoken = context.getString(R.string.hud_game_performance) + ". " + main + ". " + timing;
        if (mode == PerformanceSettings.HUD_DETAILED) {
            String cpu = percent(snapshot.cpuPercent);
            boolean estimatedGpu = snapshot.gpuEstimated && measured && snapshot.gpuPercent >= 0;
            String gpu = snapshot.gpuEstimated && !estimatedGpu ? "—"
                    : (estimatedGpu ? "~" : "") + percent(snapshot.gpuPercent);
            String memory = snapshot.residentBytes >= 0 ? memory(snapshot.residentBytes) : "—";
            details.setText(context.getString(R.string.hud_processor_load, cpu, gpu) + "\n"
                    + context.getString(R.string.hud_memory_usage, memory));
            spoken += ". " + context.getString(R.string.hud_resources_accessibility, cpu, gpu, memory);
            if (estimatedGpu) spoken += " " + context.getString(R.string.hud_gpu_estimate);
        }
        setContentDescription(spoken);
        if (measured && !reportedFrames) {
            reportedFrames = true;
            diagnostic.accept(String.format(PT, "Recebendo frames reais: contador %d, %.1f FPS, %.1f ms, quadro %s",
                    snapshot.frames, snapshot.fps, snapshot.meanMs, size(snapshot.frameWidth, snapshot.frameHeight)));
        }
    }

    private static String size(int width, int height) {
        return width > 0 && height > 0 ? width + " × " + height : "—";
    }

    private static String percent(double value) {
        return value >= 0 ? String.format(PT, "%.0f%%", value) : "—";
    }

    private static String memory(double bytes) {
        return bytes >= 1024d * 1024 * 1024 ? String.format(PT, "%.2f GiB", bytes / (1024d * 1024 * 1024))
                : String.format(PT, "%.0f MiB", bytes / (1024d * 1024));
    }

    // The readout is informational. All touches in its rectangle reach the pad below it.
    @Override public boolean dispatchTouchEvent(MotionEvent event) { return false; }
    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    private static final class Snapshot {
        boolean valid;
        long frames;
        double fps, meanMs = -1, ageMs = -1, residentBytes = -1;
        double cpuPercent = -1, gpuPercent = -1;
        boolean gpuEstimated;
        int frameWidth, frameHeight, state;
        static Snapshot unavailable() { return new Snapshot(); }
        static Snapshot read(double[] values) {
            Snapshot s = new Snapshot();
            if (values == null || values.length < 12 || values[0] != 2
                    || !Double.isFinite(values[1]) || values[1] < 0
                    || !Double.isFinite(values[2]) || values[2] < 0
                    || !Double.isFinite(values[3]) || values[3] < -1
                    || !Double.isFinite(values[4]) || values[4] < -1
                    || values[7] < 0 || values[7] > 2 || !Double.isFinite(values[7])) return s;
            s.valid = true;
            s.frames = (long) values[1]; s.fps = values[2]; s.meanMs = values[3]; s.ageMs = values[4];
            s.frameWidth = dimension(values[5]); s.frameHeight = dimension(values[6]);
            s.state = (int) values[7];
            s.residentBytes = Double.isFinite(values[8]) && values[8] >= 0 ? values[8] : -1;
            s.cpuPercent = validPercent(values[9]);
            s.gpuPercent = validPercent(values[10]);
            s.gpuEstimated = values[11] == 1;
            return s;
        }
        private static double validPercent(double value) {
            return value >= 0 && value <= 100 ? value : -1;
        }
        private static int dimension(double value) {
            return Double.isFinite(value) && value > 0 && value <= 32768 ? (int) value : 0;
        }
    }

}
