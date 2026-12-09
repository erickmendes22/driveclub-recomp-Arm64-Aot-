package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.view.Gravity;
import android.view.Window;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.function.IntConsumer;

final class GarageChoices {
    static void show(Activity activity, String title, String[] names, String[] details, int selected,
                     int alternateLabel, Runnable alternate, IntConsumer onChoice) {
        LinearLayout list = new LinearLayout(activity);
        list.setOrientation(LinearLayout.VERTICAL);
        list.setPadding(dp(activity, 20), dp(activity, 5), dp(activity, 20), dp(activity, 8));
        ScrollView scroll = new ScrollView(activity);
        scroll.setFillViewport(false);
        scroll.addView(list);
        int available = activity.getResources().getConfiguration().screenHeightDp;
        int rowHeight = details == null ? 54 : 65;
        int height = Math.min(dp(activity, rowHeight * names.length + 12),
                dp(activity, Math.max(108, Math.min(430, available - 158))));
        LinearLayout body = new LinearLayout(activity);
        body.setOrientation(LinearLayout.VERTICAL);
        body.addView(scroll, -1, height);
        AlertDialog.Builder builder = new AlertDialog.Builder(activity).setTitle(title).setView(body)
                .setNegativeButton(R.string.close, null);
        if (alternateLabel != 0) builder.setPositiveButton(alternateLabel, (dialog, which) -> alternate.run());
        AlertDialog dialog = builder.create();

        for (int i = 0; i < names.length; ++i) {
            int index = i;
            boolean active = i == selected;
            LinearLayout row = new LinearLayout(activity);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(activity, 13), dp(activity, 9), dp(activity, 13), dp(activity, 9));
            row.setBackground(new RippleDrawable(ColorStateList.valueOf(0x38ffffff), panel(activity, active), null));
            row.setFocusable(true);
            row.setSelected(active);
            LinearLayout text = new LinearLayout(activity);
            text.setOrientation(LinearLayout.VERTICAL);
            TextView name = line(activity, names[i], 15, 0xfff7f7fa);
            name.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
            text.addView(name);
            if (details != null && details[i] != null && !details[i].isEmpty())
                text.addView(line(activity, details[i], 12, 0xffc3c5d2));
            row.addView(text, new LinearLayout.LayoutParams(0, -2, 1));
            TextView mark = line(activity, active ? "✓" : "›", 19, active ? 0xffff7287 : 0xffaeb1c1);
            mark.setImportantForAccessibility(android.view.View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            row.addView(mark);
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
            params.bottomMargin = dp(activity, 6);
            list.addView(row, params);
            row.setOnClickListener(v -> {
                dialog.dismiss();
                onChoice.accept(index);
            });
        }
        dialog.show();
        Window window = dialog.getWindow();
        if (window == null) return;
        if (activity.getResources().getConfiguration().orientation
                == android.content.res.Configuration.ORIENTATION_PORTRAIT) {
            window.setGravity(Gravity.BOTTOM);
            window.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.WRAP_CONTENT);
        } else {
            int width = Math.min(dp(activity, 445), activity.getWindow().getDecorView().getWidth() - dp(activity, 24));
            if (width > 0) window.setLayout(width, WindowManager.LayoutParams.WRAP_CONTENT);
        }
    }

    static GradientDrawable panel(Context context, boolean selected) {
        GradientDrawable background = new GradientDrawable();
        background.setColor(selected ? 0xff392632 : 0xff262936);
        background.setCornerRadius(dp(context, 11));
        background.setStroke(dp(context, 1), selected ? 0xfff25972 : 0xff383c4c);
        return background;
    }

    private static TextView line(Activity activity, String value, int sp, int color) {
        TextView text = new TextView(activity);
        text.setText(value);
        text.setTextSize(sp);
        text.setTextColor(color);
        return text;
    }

    private static int dp(Context context, int value) {
        return Math.round(context.getResources().getDisplayMetrics().density * value);
    }
}
