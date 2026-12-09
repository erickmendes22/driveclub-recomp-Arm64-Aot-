package org.driveclub.port;

import android.app.Activity;
import android.content.Context;
import android.os.LocaleList;
import android.os.ParcelFileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

final class GameLanguage {
    static final int AUTO = -1;
    static final String INTENT_KEY = "gameLanguage";
    private static final int AMERICAN_ENGLISH = 1, BRITISH_ENGLISH = 18;
    private static final String PREFS = "game-language";
    // Console system language IDs, using the filenames in the Driveclub DATX index.
    private static final String[] TEXT = {
            "japanese", "american", "french", "spanish", "german", "italian", "dutch",
            "portuguese", "russian", "korean", "chinese", "simplifiedchinese", "finnish",
            "swedish", "danish", "norwegian", "polish", "brazilianportuguese", "english",
            "turkish", "mexicanspanish"
    };
    private static final String[] LABELS = {
            "日本語", "English (US)", "Français", "Español (España)", "Deutsch", "Italiano", "Nederlands",
            "Português (Portugal)", "Русский", "한국어", "繁體中文", "简体中文", "Suomi",
            "Svenska", "Dansk", "Norsk", "Polski", "Português (Brasil)", "English (UK)",
            "Türkçe", "Español (Latinoamérica)"
    };

    static int preference(Context context) {
        int id = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getInt("id", AUTO);
        return id >= 0 && id < TEXT.length ? id : AUTO;
    }

    static String label(Context context, int id) {
        return id == AUTO ? context.getString(R.string.auto_game_language) : LABELS[id];
    }

    private static String textPath(int id) { return "gui/lams/" + TEXT[id] + ".csv"; }

    private static ArchiveQuality.OpenFile open(RuntimeFiles files) {
        return name -> new ParcelFileDescriptor.AutoCloseInputStream(files.openDescriptor(name)).getChannel();
    }

    static List<Integer> installed(RuntimeFiles files) throws IOException {
        ByteBuffer index = null;
        IOException indexFailure = null;
        try {
            index = ArchiveQuality.readIndex(open(files));
        } catch (IOException failure) {
            indexFailure = failure;
        }
        List<Integer> result = new ArrayList<>();
        for (int id = 0; id < TEXT.length; ++id) {
            String name = textPath(id);
            if (files.hasFile(name)) {
                result.add(id);
            } else if (index != null) {
                DatxQualityIndex.Entry entry = DatxQualityIndex.find(index, name);
                if (entry != null && files.hasFile(entry.volumeName())) result.add(id);
            }
        }
        if (result.isEmpty() && indexFailure != null) throw indexFailure;
        return result;
    }

    static void show(Activity activity, List<Integer> installed, Runnable changed) {
        Set<Integer> order = new LinkedHashSet<>();
        order.add(AUTO);
        int previous = preference(activity);
        if (previous >= 0) order.add(previous);
        add(order, forLocale(android.content.res.Resources.getSystem().getConfiguration().getLocales().get(0)));
        add(order, AMERICAN_ENGLISH);
        add(order, 20);
        if (installed == null) {
            for (int i = 0; i < TEXT.length; ++i) order.add(i);
        } else {
            order.addAll(installed);
            order.removeIf(id -> id != AUTO && !installed.contains(id));
        }
        List<Integer> ids = new ArrayList<>(order);
        String[] choices = new String[ids.size()];
        String[] details = new String[choices.length];
        for (int i = 0; i < choices.length; ++i)
            choices[i] = ids.get(i) == AUTO ? activity.getString(R.string.automatic) : label(activity, ids.get(i));
        details[0] = activity.getString(R.string.follows_android);
        GarageChoices.show(activity, activity.getString(R.string.game_language), choices, details,
                ids.indexOf(previous), 0, null, index -> {
                    activity.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putInt("id", ids.get(index)).apply();
                    changed.run();
                });
    }

    static int forLocale(Locale locale) {
        String region = locale.getCountry();
        switch (locale.getLanguage()) {
            case "ja": return 0;
            case "en":
                switch (region) {
                    case "GB": case "IE": case "AU": case "NZ": case "ZA": return BRITISH_ENGLISH;
                    default: return AMERICAN_ENGLISH;
                }
            case "fr": return 2;
            case "es": return region.isEmpty() || region.equals("ES") ? 3 : 20;
            case "de": return 4;
            case "it": return 5;
            case "nl": return 6;
            case "pt": return region.equals("BR") ? 17 : 7;
            case "ru": return 8;
            case "ko": return 9;
            case "zh":
                String script = locale.getScript();
                if ("Hant".equals(script)) return 10;
                if ("Hans".equals(script)) return 11;
                return region.equals("TW") || region.equals("HK") || region.equals("MO") ? 10 : 11;
            case "fi": return 12;
            case "sv": return 13;
            case "da": return 14;
            case "no": case "nb": case "nn": return 15;
            case "pl": return 16;
            case "tr": return 19;
            default: return AUTO;
        }
    }

    private static void add(Set<Integer> order, int id) {
        if (id == AUTO) return;
        order.add(id);
        switch (id) {
            case 7: order.add(17); break;
            case 17: order.add(7); break;
            case 20: order.add(3); break;
            case 3: order.add(20); break;
            case BRITISH_ENGLISH: order.add(AMERICAN_ENGLISH); break;
            case AMERICAN_ENGLISH: order.add(BRITISH_ENGLISH); break;
            default: break;
        }
    }

    static int resolve(int selected, RuntimeFiles files, PortLog log) {
        if (selected < 0 || selected >= TEXT.length) selected = AUTO;
        LocaleList device = android.content.res.Resources.getSystem().getConfiguration().getLocales();
        Set<Integer> order = new LinkedHashSet<>();
        add(order, selected);
        for (int i = 0; i < device.size(); ++i) add(order, forLocale(device.get(i)));
        add(order, AMERICAN_ENGLISH);
        ByteBuffer index = null;
        ArchiveQuality.OpenFile open = open(files);
        try {
            index = ArchiveQuality.readIndex(open);
        } catch (IOException failure) {
            log.write("Idioma", "Índice de textos indisponível: " + failure.getMessage());
        }
        for (int id : order) {
            String name = textPath(id);
            try {
                if (files.hasFile(name)) {
                    try (FileChannel loose = open.open(name)) {
                        if (loose.size() > 0) return resolved(log, selected, id, name);
                    }
                }
                if (index == null) continue;
                DatxQualityIndex.Entry entry = DatxQualityIndex.find(index, name);
                if (entry != null && entry.size <= 4 * 1024 * 1024) {
                    try (FileChannel volume = open.open(entry.volumeName())) {
                        ArchiveQuality.readEntry(volume, entry);
                        return resolved(log, selected, id, name);
                    }
                }
            } catch (IOException failure) {
                log.write("Idioma", name + " indisponível: " + failure.getMessage());
            }
        }
        log.write("Idioma", "Nenhum texto selecionado pôde ser confirmado; padrão do jogo (English US).");
        return AMERICAN_ENGLISH;
    }

    private static int resolved(PortLog log, int selected, int id, String file) {
        log.write("Idioma", (selected == AUTO ? "Automático" : LABELS[selected]) + " → " + LABELS[id] + " · " + file);
        return id;
    }
}
