package org.driveclub.port;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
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
import java.util.Arrays;
import java.util.Locale;
import java.util.function.LongSupplier;

/** Displays successful game presentations from native code, never Android UI refreshes. */
final class PerformanceHud extends LinearLayout {
    interface Source { double[] sample(); }
    private static final Locale PT = Locale.forLanguageTag("pt-BR");
    private static final long POLL_MS = 250, STALL_MS = 1000;
    private static final int WHITE = 0xfffafafa, MUTED = 0xffc9cdd5, RED = 0xffff6272;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Source source;
    private final LongSupplier clock;
    private final TextView fps, interval, details;
    private final FrameGraph graph;
    private PerformanceSettings settings;
    private int mode = PerformanceSettings.HUD_COMPACT;
    private boolean sampling;
    private long lastFrameCount = -1, lastAdvanceMs;
    private String spoken = "Indicador de desempenho: aguardando frames do jogo";
    private final Runnable poll = new Runnable() {
        @Override public void run() {
            if (!sampling || !isAttachedToWindow() || mode == PerformanceSettings.HUD_HIDDEN) return;
            refresh();
            handler.postDelayed(this, POLL_MS);
        }
    };

    PerformanceHud(Context context, Source source, PerformanceSettings settings) {
        this(context, source, settings, SystemClock::uptimeMillis);
    }

    /** The clock/source are injected only by instrumentation; production uses the JNI snapshot. */
    PerformanceHud(Context context, Source source, PerformanceSettings settings, LongSupplier clock) {
        super(context);
        this.source = source;
        this.settings = settings;
        this.clock = clock;
        setOrientation(VERTICAL);
        setPadding(dp(11), dp(7), dp(11), dp(7));
        GradientDrawable background = new GradientDrawable();
        background.setColor(0xdf141820);
        background.setCornerRadius(dp(10));
        background.setStroke(dp(1), 0x555f6878);
        setBackground(background);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_NONE);
        setFocusable(true);
        setClickable(false);
        fps = line(23, WHITE, true);
        fps.setFontFeatureSettings("tnum");
        fps.setSingleLine(true);
        fps.setAutoSizeTextTypeUniformWithConfiguration(15, 23, 1, android.util.TypedValue.COMPLEX_UNIT_SP);
        interval = line(12, MUTED, false);
        details = line(11, MUTED, false);
        details.setPadding(0, dp(5), 0, 0);
        graph = new FrameGraph(context);
        addView(graph, new LinearLayout.LayoutParams(-1, dp(21)));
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

    void setSettings(PerformanceSettings applied) {
        settings = applied;
        graph.referenceMs = settings != null && settings.fpsLimit() > 0 ? 1000f / settings.fpsLimit() : 0;
    }

    void setMode(int value) {
        if (value < PerformanceSettings.HUD_COMPACT || value > PerformanceSettings.HUD_HIDDEN)
            throw new IllegalArgumentException("Modo do HUD inválido");
        mode = value;
        setVisibility(value == PerformanceSettings.HUD_HIDDEN ? GONE : VISIBLE);
        details.setVisibility(value == PerformanceSettings.HUD_DETAILED ? VISIBLE : GONE);
        graph.setVisibility(value == PerformanceSettings.HUD_DETAILED ? VISIBLE : GONE);
        handler.removeCallbacks(poll);
        if (value == PerformanceSettings.HUD_HIDDEN) graph.clear();
        else if (sampling && isAttachedToWindow()) handler.post(poll);
    }

    int getMode() { return mode; }
    String summary() { return spoken; }

    /** Layout against the real pad geometry; the parent already applies cutout insets. */
    void positionBetween(FrameLayout root, View toolbar, RacingControls controls) {
        android.graphics.Rect buttons = controls.getTopControlsBounds();
        int left = toolbar.getRight() + dp(8);
        int right = buttons.isEmpty() ? root.getWidth() - root.getPaddingRight() - dp(12)
                : controls.getLeft() + buttons.left - dp(8);
        int width = Math.max(1, Math.min(dp(250), right - left));
        FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) getLayoutParams();
        int margin = left - root.getPaddingLeft() + Math.max(0, (right - left - width) / 2);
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
        graph.clear();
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
        try { snapshot = Snapshot.read(source.sample()); }
        catch (RuntimeException | LinkageError unavailable) { snapshot = Snapshot.unavailable(); }
        show(snapshot, clock.getAsLong());
    }

    private void show(Snapshot snapshot, long now) {
        boolean advanced = snapshot.valid && snapshot.frames != lastFrameCount;
        if (advanced) {
            if (snapshot.frames < lastFrameCount) graph.clear();
            lastFrameCount = snapshot.frames;
            lastAdvanceMs = now;
        }
        double age = snapshot.ageMs;
        if (snapshot.valid && snapshot.frames > 0 && !advanced)
            age = Math.max(age, Math.max(0, now - lastAdvanceMs));
        boolean waiting = !snapshot.valid || snapshot.frames == 0 || snapshot.ageMs < 0 || snapshot.state == 0;
        boolean stalled = !waiting && (snapshot.state == 2 || age >= STALL_MS);
        boolean measured = !waiting && !stalled && snapshot.meanMs > 0 && snapshot.fps > 0;
        String main = stalled ? "0,0 FPS" : measured ? String.format(PT, "%.1f FPS", snapshot.fps) : "— FPS";
        String timing = stalled ? String.format(PT, "Sem frames há %.1f s", age / 1000)
                : measured ? String.format(PT, "%.1f ms entre frames", snapshot.meanMs)
                : waiting ? "Aguardando frames do jogo" : "Medindo intervalo…";
        fps.setText(main);
        fps.setTextColor(stalled ? RED : WHITE);
        interval.setText(timing);
        String frame = size(snapshot.frameWidth, snapshot.frameHeight);
        String surface = size(snapshot.outputWidth, snapshot.outputHeight);
        String limit = snapshot.cap == 30 || snapshot.cap == 60 ? snapshot.cap + " FPS"
                : snapshot.cap == 1000 ? "Livre" : settings == null ? "—" : settings.limitLabel() + " (selecionado)";
        String memory = snapshot.residentBytes >= 0 ? memory(snapshot.residentBytes) : "indisponível";
        String extra = "Quadro " + frame + " · tela " + surface
                + "\nInterna selecionada " + (settings == null ? "—" : settings.internalLabel())
                + "\nSaída selecionada " + (settings == null ? "—" : settings.outputLabel())
                + "\nLimite configurado " + limit + "\nRAM (RSS) " + memory;
        details.setText(extra);
        spoken = "Desempenho do jogo. " + main + ". " + timing + ". " + extra
                + ". RAM medida do processo; intervalo não representa tempo de CPU ou GPU.";
        setContentDescription(spoken);
        graph.referenceMs = snapshot.cap == 30 || snapshot.cap == 60 ? 1000f / snapshot.cap : 0;
        // The graph is a series of measured mean intervals, not an invented per-frame trace.
        graph.add(measured && advanced ? (float) snapshot.meanMs : Float.NaN);
    }

    private static String size(int width, int height) {
        return width > 0 && height > 0 ? width + " × " + height : "—";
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
        int frameWidth, frameHeight, outputWidth, outputHeight, cap, state;
        static Snapshot unavailable() { return new Snapshot(); }
        static Snapshot read(double[] values) {
            Snapshot s = new Snapshot();
            if (values == null || values.length < 12 || values[0] != 1
                    || !Double.isFinite(values[1]) || values[1] < 0
                    || !Double.isFinite(values[2]) || values[2] < 0
                    || !Double.isFinite(values[3]) || values[3] < -1
                    || !Double.isFinite(values[4]) || values[4] < -1
                    || values[8] < 0 || values[8] > 2 || !Double.isFinite(values[8])) return s;
            s.valid = true;
            s.frames = (long) values[1]; s.fps = values[2]; s.meanMs = values[3]; s.ageMs = values[4];
            s.frameWidth = dimension(values[5]); s.frameHeight = dimension(values[6]);
            s.residentBytes = Double.isFinite(values[7]) && values[7] >= 0 ? values[7] : -1;
            s.state = (int) values[8];
            s.outputWidth = dimension(values[9]); s.outputHeight = dimension(values[10]);
            s.cap = (int) values[11];
            return s;
        }
        private static int dimension(double value) {
            return Double.isFinite(value) && value > 0 && value <= 32768 ? (int) value : 0;
        }
    }

    private final class FrameGraph extends View {
        private final float[] values = new float[40];
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();
        private int next;
        private float referenceMs;
        FrameGraph(Context context) { super(context); clear(); setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO); }
        void clear() { Arrays.fill(values, Float.NaN); next = 0; invalidate(); }
        void add(float value) { values[next] = value; next = (next + 1) % values.length; invalidate(); }
        @Override protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            float scale = Math.max(40, referenceMs * 1.5f);
            for (float value : values) if (Float.isFinite(value)) scale = Math.max(scale, Math.min(value, 250));
            float height = Math.max(1, getHeight() - dp(4));
            paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(dp(1)); paint.setColor(0x667e8999);
            if (referenceMs > 0) {
                float y = height - Math.min(referenceMs, scale) / scale * height + dp(2);
                canvas.drawLine(0, y, getWidth(), y, paint);
            }
            path.reset(); boolean open = false;
            for (int i = 0; i < values.length; ++i) {
                float value = values[(next + i) % values.length];
                if (!Float.isFinite(value)) { open = false; continue; }
                float x = getWidth() * i / (float) (values.length - 1);
                float y = height - Math.min(value, scale) / scale * height + dp(2);
                if (open) path.lineTo(x, y); else path.moveTo(x, y);
                open = true;
            }
            paint.setColor(0xffe8b1b8); paint.setStrokeWidth(dp(1)); canvas.drawPath(path, paint);
        }
    }
}
