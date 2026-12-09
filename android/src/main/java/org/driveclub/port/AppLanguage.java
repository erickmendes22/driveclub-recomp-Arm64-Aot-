package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import java.util.Arrays;
import java.util.Locale;

/** Launcher and overlay language, independent of the game's text language. */
final class AppLanguage {
    private static final String[] TAGS = {"pt-BR", "en", "es", "system"};
    private static final String PREFS = "interface-language";

    private static SharedPreferences preferences(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    private static int selected(Context context) {
        return Math.max(0, Arrays.asList(TAGS).indexOf(preferences(context).getString("tag", TAGS[0])));
    }

    static Context wrap(Context base) {
        int selected = selected(base);
        Locale locale;
        if ("system".equals(TAGS[selected])) {
            locale = android.content.res.Resources.getSystem().getConfiguration().getLocales().get(0);
            if (!"pt".equals(locale.getLanguage()) && !"es".equals(locale.getLanguage())
                    && !"en".equals(locale.getLanguage())) locale = Locale.ENGLISH;
        } else {
            locale = Locale.forLanguageTag(TAGS[selected]);
        }
        Configuration configuration = new Configuration(base.getResources().getConfiguration());
        configuration.setLocale(locale);
        return base.createConfigurationContext(configuration);
    }

    private static String[] choices(Context context) {
        return new String[]{"Português (Brasil)", "English", "Español", context.getString(R.string.system_language)};
    }

    static String label(Context context) { return choices(context)[selected(context)]; }

    static void show(Activity activity) {
        int previous = selected(activity);
        new AlertDialog.Builder(activity).setTitle(R.string.app_language)
                .setSingleChoiceItems(choices(activity), previous, (dialog, index) -> {
                    dialog.dismiss();
                    if (index != previous && preferences(activity).edit().putString("tag", TAGS[index]).commit())
                        activity.recreate();
                }).setNegativeButton(R.string.close, null).show();
    }
}
