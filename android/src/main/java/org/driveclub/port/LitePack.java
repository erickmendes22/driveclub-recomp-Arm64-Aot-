package org.driveclub.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.widget.Button;
import android.widget.Toast;
import java.io.*;
import java.net.URL;
import java.net.HttpURLConnection;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.MessageDigest;
import java.util.concurrent.atomic.AtomicBoolean;

final class LitePack {
    private static final String URL_PACK = "https://github.com/The412Banner/winlator-contents/releases/download/neuralscale-npu-v2/neuralscale-npu-qairt-2.48.40.260702.tzst";
    private static final String DIGEST = "d466a860f1c59180244e24ade3f4cf382cd78bc0e39600b90a515e66bb8d2d82";
    private static final AtomicBoolean busy = new AtomicBoolean();
    private static native boolean decompress(String input, String output);

    private static Path root(Context c) {
        return c.getNoBackupFilesDir().toPath().resolve("lite720-v1-qairt248");
    }
    static boolean ready(Context c) {
        return Files.isRegularFile(root(c).resolve("qnn/verified"));
    }
    static void request(Activity activity, Button button) {
        if (!BuildConfig.GAME_RUNTIME || ready(activity) || busy.get()) return;
        new AlertDialog.Builder(activity).setTitle("Qualcomm AI Runtime 2.48.40")
            .setMessage("Baixar o pacote NPU do NeuralScale (43 MB) pelo GitHub? O runtime da Qualcomm tem licença própria. A GPU continua disponível sem o pacote.")
            .setNegativeButton(android.R.string.cancel,null)
            .setPositiveButton("Download", (dialog,id) -> {
                if (!busy.compareAndSet(false,true)) return;
                button.setEnabled(false);
                button.setText("QAIRT · …");
                new Thread(() -> {
                    String result;
                    try {
                        install(activity);
                        result = "NPU · QAIRT 2.48.40 ✓";
                    } catch (Exception | LinkageError e) {
                        result = "NPU · " + e.getMessage();
                    } finally { busy.set(false); }
                    final String status = result;
                    activity.runOnUiThread(() -> {
                        if (activity.isDestroyed()) return;
                        button.setText(status);
                        button.setEnabled(!ready(activity));
                        Toast.makeText(activity,status,Toast.LENGTH_LONG).show();
                    });
                }, "lite-pack").start();
            }).show();
    }

    private static void install(Context c) throws Exception {
        Path parent = Files.createDirectories(root(c));
        Path stage = Files.createTempDirectory(parent,"pack-");
        Path archive = stage.resolve("pack.zst"), tar = stage.resolve("pack.tar");
        try {
            MessageDigest hash = MessageDigest.getInstance("SHA-256");
            HttpURLConnection conn = (HttpURLConnection)new URL(URL_PACK).openConnection();
            conn.setConnectTimeout(20000);
            conn.setReadTimeout(60000);
            conn.setRequestProperty("User-Agent","Driveclub-Android");
            long total = 0;
            try (InputStream in = conn.getInputStream(); OutputStream out = Files.newOutputStream(archive)) {
                byte[] buf = new byte[65536];
                for (int n; (n=in.read(buf))!=-1;) {
                    if ((total+=n)>43273233) throw new IOException("Tamanho inválido");
                    hash.update(buf,0,n);
                    out.write(buf,0,n);
                }
            } finally { conn.disconnect(); }
            StringBuilder digest = new StringBuilder();
            for (byte b : hash.digest()) digest.append(String.format(java.util.Locale.ROOT,"%02x", b & 255));
            if (total!=43273233 || !DIGEST.contentEquals(digest)) throw new IOException("SHA-256 inválido");
            if (!decompress(archive.toString(),tar.toString())) throw new IOException("Zstandard");
            Path payload = Files.createDirectory(stage.resolve("qnn"));
            extract(tar,payload);
            if (!Files.isRegularFile(payload.resolve("jni/arm64-v8a/libQnnHtp.so")) ||
                !Files.isRegularFile(payload.resolve("jni/arm64-v8a/libQnnSystem.so")) ||
                !Files.isRegularFile(payload.resolve("jni/arm64-v8a/libQnnHtpPrepare.so")) ||
                !Files.isDirectory(payload.resolve("adsp"))) throw new IOException("QAIRT incompleto");
            Files.write(payload.resolve("verified"),hashBytes());
            Files.move(payload,parent.resolve("qnn"),StandardCopyOption.ATOMIC_MOVE);
        } finally { DriverStorage.removeTree(stage); }
    }
    private static byte[] hashBytes() { return DIGEST.getBytes(StandardCharsets.US_ASCII); }

    private static void extract(Path tar, Path out) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(tar.toFile(),"r")) {
            byte[] header = new byte[512], buf = new byte[65536];
            while (f.getFilePointer()<f.length()) {
                f.readFully(header);
                if (header[0]==0) break;
                String name = new String(header,0,100,StandardCharsets.UTF_8).split("\\x00",2)[0];
                long size = Long.parseLong(new String(header,124,12,StandardCharsets.US_ASCII).trim(),8);
                long next = f.getFilePointer()+((size+511)/512)*512;
                if (size<0 || next>f.length()) throw new IOException("Tar inválido");
                if ((header[156]==0 || header[156]=='0') && !name.contains("..") &&
                    name.matches("(?:[a-zA-Z0-9_./-]+/)?(?:lib|adsp)/[a-zA-Z0-9_.+-]+")) {
                    String file = name.substring(name.lastIndexOf('/')+1);
                    Path dir = out.resolve(name.contains("adsp/") ? "adsp" : "jni/arm64-v8a");
                    Files.createDirectories(dir);
                    Path dest = dir.resolve(file);
                    try (OutputStream data = Files.newOutputStream(dest, StandardOpenOption.CREATE_NEW)) {
                        while (size>0) {
                            int n=(int)Math.min(buf.length,size);
                            f.readFully(buf,0,n);
                            data.write(buf,0,n);
                            size-=n;
                        }
                    }
                    if (!dest.toFile().setReadOnly()) throw new IOException("QAIRT permissions");
                }
                f.seek(next);
            }
        }
    }

    static int prepare(Context c,int mode,PortLog log) {
        if (mode < 9) return mode;
        boolean preferNpu = mode % 2 == 0;
        try {
            Path dir = Files.createDirectories(root(c).resolve(preferNpu && ready(c) ? "qnn" : "gpu"));
            Files.createDirectories(dir.resolve("cache720"));
            Path shaders=Files.createDirectories(dir.resolve("fsr412_lite"));
            String[] names=c.getAssets().list("fsr412_lite");
            if (names==null || names.length!=19) throw new IOException("Lite assets");
            for (String name:names) {
                try (InputStream data=c.getAssets().open("fsr412_lite/"+name)) {
                    Files.copy(data,shaders.resolve(name),StandardCopyOption.REPLACE_EXISTING);
                }
            }
            android.system.Os.setenv("DC_LITE_DIR",dir.toString(),true);
            if (preferNpu && dir.endsWith("gpu")) {
                log.write("FSR","QAIRT ausente · usando Lite GPU");
                return mode - 1;
            }
            return mode;
        } catch (Exception e) {
            log.write("FSR","Fallback FSR 3.1 · "+e);
            return 6 + PerformanceSettings.RenderOptions.litePreset(mode);
        }
    }
}
