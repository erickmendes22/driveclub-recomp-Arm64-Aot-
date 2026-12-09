package org.driveclub.port;

import android.content.Context;
import android.net.Uri;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

final class TurnipCatalog {
    private static final String REPOSITORY = "StevenMXZ/Adreno-Tools-Drivers";
    private static final String RELEASE_DOWNLOAD = "https://github.com/" + REPOSITORY + "/releases/download/";
    private static final String RELEASE_API = "https://api.github.com/repos/" + REPOSITORY + "/releases?per_page=30";
    private static final Set<String> HOSTS = new HashSet<>(Arrays.asList(
            "api.github.com", "github.com", "release-assets.githubusercontent.com", "objects.githubusercontent.com"));

    static final class Asset {
        final String tag, name, digest;
        final long size;
        Asset(String tag, String name, long size, String digest) {
            this.tag = tag;
            this.name = name;
            this.size = size;
            this.digest = digest;
        }

        String label() {
            return name.substring(0, name.length() - 4).replace('_', ' ')
                    + String.format(Locale.forLanguageTag("pt-BR"), " · %.1f MB", size / 1_000_000.0);
        }

        String url() { return RELEASE_DOWNLOAD + tag + "/" + name; }
    }

    static List<Asset> list() {
        try {
            HttpURLConnection connection = connect(RELEASE_API);
            try (InputStream input = connection.getInputStream()) {
                java.io.ByteArrayOutputStream data = new java.io.ByteArrayOutputStream();
                DriverPackage.copy(input, data, 2 * 1024 * 1024, null);
                List<Asset> releases = parse(new JSONArray(new String(data.toByteArray(), StandardCharsets.UTF_8)));
                if (!releases.isEmpty()) return releases;
            } finally {
                connection.disconnect();
            }
        } catch (IOException | JSONException unavailable) {
            // Keep known releases available when the unauthenticated API is throttled.
        }
        return Arrays.asList(
                new Asset("v40", "Turnip_v27.0.0-R3.zip", 2591380,
                        "3a3da776b614550fe8822363bfe7bacca8bc22a5e743d221c196333a54a07add"),
                new Asset("v39", "Turnip_Gen8_V39_Patched.zip", 2705084,
                        "bd457b30f195cf93a334b5302c221b1b5cb59c79c485935decf95d560a38c8a2"),
                new Asset("v39", "Turnip_Gen8_V39.zip", 2668050,
                        "572e415c11b636ea2a4c4968c60a9b24e459302549c8ea38e814dbd07e40654d"),
                new Asset("v39", "Turnip_v27.0.0-R2.zip", 2663719,
                        "8d30be022582d0c03b1918c019540491d00439e14e9e5e1359fe0bb19004f781"));
    }

    static List<Asset> parse(JSONArray releases) {
        ArrayList<Asset> choices = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        for (int i = 0; i < releases.length() && choices.size() < 12; ++i) {
            JSONObject release = releases.optJSONObject(i);
            if (release == null || release.optBoolean("draft") || release.optBoolean("prerelease")
                    || !release.optString("name").startsWith("Turnip ")) continue;
            String tag = release.optString("tag_name");
            if (!tag.matches("[A-Za-z0-9][A-Za-z0-9._-]{0,39}")) continue;
            JSONArray assets = release.optJSONArray("assets");
            if (assets == null) continue;
            for (int j = 0; j < assets.length() && choices.size() < 12; ++j) {
                JSONObject item = assets.optJSONObject(j);
                if (item == null) continue;
                String name = item.optString("name"), digest = item.optString("digest");
                long size = item.optLong("size", -1);
                if (!name.matches("Turnip[_-][A-Za-z0-9][A-Za-z0-9._-]{0,114}\\.zip")
                        || !digest.matches("sha256:[0-9a-f]{64}") || size <= 0
                        || size > DriverPackage.MAX_ARCHIVE_BYTES) continue;
                Asset asset = new Asset(tag, name, size, digest.substring(7));
                if (asset.url().equals(item.optString("browser_download_url")) && seen.add(asset.url()))
                    choices.add(asset);
            }
        }
        return choices;
    }

    static DriverManager.Driver install(Context context, Asset asset, PortLog log) throws IOException {
        Path zip = Files.createTempFile(context.getCacheDir().toPath(), "driver-download-", ".zip");
        try {
            HttpURLConnection connection = connect(asset.url());
            try (InputStream input = connection.getInputStream(); OutputStream output = Files.newOutputStream(zip)) {
                if (DriverPackage.copy(input, output, asset.size, null) != asset.size)
                    throw new IOException("O ZIP baixado está incompleto.");
            } finally {
                connection.disconnect();
            }
            if (!asset.digest.equals(DriverPackage.hash(zip)))
                throw new IOException("O SHA-256 do ZIP não confere com o da release.");
            return DriverManager.importDriver(context, Uri.fromFile(zip.toFile()), log);
        } finally {
            Files.deleteIfExists(zip);
        }
    }

    private static HttpURLConnection connect(String address) throws IOException {
        URL url = new URL(address);
        for (int redirect = 0; redirect < 5; ++redirect) {
            if (!"https".equals(url.getProtocol()) || !HOSTS.contains(url.getHost())
                    || url.getUserInfo() != null || (url.getPort() != -1 && url.getPort() != 443))
                throw new IOException("A release enviou um endereço de download inesperado.");
            HttpURLConnection connection = (HttpURLConnection) url.openConnection();
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(12_000);
            connection.setReadTimeout(20_000);
            connection.setRequestProperty("User-Agent", "Driveclub-Android/" + BuildConfig.VERSION_NAME);
            if ("api.github.com".equals(url.getHost())) {
                connection.setRequestProperty("Accept", "application/vnd.github+json");
            }
            try {
                int status = connection.getResponseCode();
                if (status == 200) return connection;
                String next = connection.getHeaderField("Location");
                if ((status != 301 && status != 302 && status != 303 && status != 307 && status != 308)
                        || next == null) throw new IOException("O GitHub respondeu HTTP " + status + ".");
                url = new URL(url, next);
            } catch (IOException | RuntimeException failure) {
                connection.disconnect();
                throw failure;
            }
            connection.disconnect();
        }
        throw new IOException("Redirecionamentos demais ao acessar a release.");
    }
}
