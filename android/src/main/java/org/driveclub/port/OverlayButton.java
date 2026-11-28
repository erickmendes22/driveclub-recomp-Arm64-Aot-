package org.driveclub.port;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.graphics.drawable.RippleDrawable;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;

/** Small visual chrome with a full 48 dp touch target, shared by play and preview. */
final class OverlayButton extends Button {
    OverlayButton(Context context, String label, String description) {
        super(context);
        setText(label);
        setContentDescription(description);
        setTooltipText(description);
        setTextSize("HUD".equals(label) ? 10 : 26);
        setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        setAllCaps(false);
        setSingleLine(true);
        setGravity(Gravity.CENTER);
        setTextColor(0xfff0f2f5);
        setIncludeFontPadding(false);
        setMinWidth(0); setMinimumWidth(0); setMinHeight(0); setMinimumHeight(0);
        GradientDrawable fill = new GradientDrawable();
        fill.setColor(0x660b1017);
        fill.setCornerRadius(dp(6));
        GradientDrawable mask = new GradientDrawable();
        mask.setColor(0xffffffff);
        mask.setCornerRadius(dp(6));
        setBackground(new RippleDrawable(ColorStateList.valueOf(0x446f8db2),
                new InsetDrawable(fill, dp(8)), new InsetDrawable(mask, dp(8))));
        // The inset belongs to the background, not the text. Apply this after
        // setBackground and override the theme's relative Button padding too.
        setPadding(0, 0, 0, 0);
        setPaddingRelative(0, 0, 0, 0);
        setStateListAnimator(null);
        setLayoutParams(new LinearLayout.LayoutParams(dp(48), dp(48)));
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }
}
