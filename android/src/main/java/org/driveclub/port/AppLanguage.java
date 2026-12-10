package org.driveclub.port;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.os.LocaleList;
import java.util.Locale;

/** One language preference shared by the launcher, overlay and guest game. */
final class AppLanguage {
    static final String[] TAGS = {
            "ja-JP", "en-US", "fr-FR", "es-ES", "de-DE", "it-IT", "nl-NL",
            "pt-PT", "ru-RU", "ko-KR", "zh-Hant-TW", "zh-Hans-CN", "fi-FI",
            "sv-SE", "da-DK", "nb-NO", "pl-PL", "pt-BR", "en-GB", "tr-TR", "es-MX"
    };
    private static final String PREFS = "game-language";
    private static final String KEY = "unified-id";
    static boolean valid(int id) { return id >= GameLanguage.AUTO && id < TAGS.length; }

    private static SharedPreferences preferences(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static int selected(Context context) {
        SharedPreferences prefs = preferences(context);
        if (prefs.contains(KEY)) {
            int id = prefs.getInt(KEY, GameLanguage.AUTO);
            return valid(id) ? id : GameLanguage.AUTO;
        }
        // Respect a deliberately selected guest language first; otherwise retain
        // the old launcher preference (Brazilian Portuguese was the default).
        int game = prefs.getInt("id", GameLanguage.AUTO);
        if (game >= 0 && valid(game)) return game;
        String tag = context.getSharedPreferences("interface-language", Context.MODE_PRIVATE)
                .getString("tag", "pt-BR");
        if ("system".equals(tag)) return GameLanguage.AUTO;
        int old = GameLanguage.forLocale(Locale.forLanguageTag(tag));
        return valid(old) && old != GameLanguage.AUTO ? old : 17;
    }

    static boolean save(Context context, int id) {
        if (!valid(id)) return false;
        return preferences(context).edit().putInt(KEY, id).commit();
    }

    static Locale locale(int id, Locale device) {
        if (id == GameLanguage.AUTO) {
            int supported = GameLanguage.forLocale(device);
            return Locale.forLanguageTag(TAGS[supported >= 0 ? supported : 1]);
        }
        return Locale.forLanguageTag(TAGS[id]);
    }

    static Context wrap(Context base) {
        Locale device = android.content.res.Resources.getSystem().getConfiguration().getLocales().get(0);
        Locale selected = locale(selected(base), device);
        Configuration configuration = new Configuration(base.getResources().getConfiguration());
        configuration.setLocales(new LocaleList(selected));
        return base.createConfigurationContext(configuration);
    }

    static String label(Context context) {
        return GameLanguage.label(context, selected(context));
    }

    static String[] choices(Context context) {
        String[] choices = new String[TAGS.length + 1];
        choices[0] = context.getString(R.string.automatic);
        for (int id = 0; id < TAGS.length; ++id) choices[id + 1] = GameLanguage.label(context, id);
        return choices;
    }

    static void show(Activity activity) {
        int previous = selected(activity);
        String[] choices = choices(activity);
        String[] details = new String[choices.length];
        details[0] = activity.getString(R.string.follows_android);
        GarageChoices.show(activity, activity.getString(R.string.choose_language), choices,
                details, previous + 1, 0, null, position -> {
                    int id = position - 1;
                    if (id != previous && save(activity, id)) activity.recreate();
                });
    }
}
