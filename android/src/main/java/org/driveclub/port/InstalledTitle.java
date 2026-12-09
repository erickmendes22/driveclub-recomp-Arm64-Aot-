package org.driveclub.port;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Read region metadata from the actual PSF key/value table, not from filenames or text scans. */
final class InstalledTitle {
    private static final int LIMIT = 65536;
    private static final Pattern TITLE = Pattern.compile("CUSA[0-9]{5}");
    private static final Pattern CONTENT = Pattern.compile("[A-Z]{2}[0-9]{4}-(CUSA[0-9]{5})_[0-9]{2}-[A-Z0-9_]{16}");
    private InstalledTitle() {}
    static final class Conflict extends IOException {
        Conflict(String message) { super(message); }
    }

    static String read(InputStream source) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream(4096);
        byte[] chunk = new byte[4096];
        int n;
        while ((n = source.read(chunk)) != -1) {
            if (n == 0) continue;
            if (n > LIMIT - out.size()) throw new IOException("param.sfo maior que 64 KiB");
            out.write(chunk, 0, n);
        }
        return parse(out.toByteArray());
    }

    static String parse(byte[] bytes) throws IOException {
        ByteBuffer b = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (bytes.length < 20 || bytes.length > LIMIT || b.getInt(0) != 0x46535000)
            throw new IOException("assinatura PSF inválida");
        long keys = Integer.toUnsignedLong(b.getInt(8)), values = Integer.toUnsignedLong(b.getInt(12));
        long count = Integer.toUnsignedLong(b.getInt(16));
        if (20L + 16L*count > keys || keys > values || values > bytes.length)
            throw new IOException("tabela PSF inválida");
        String title = null, content = null;
        for (int i = 0; i < count; ++i) {
            int p = 20 + 16*i;
            long start = keys + Short.toUnsignedInt(b.getShort(p));
            if (start >= values) throw new IOException("chave PSF fora da tabela");
            int end = (int)start;
            while (end < values && bytes[end] != 0) ++end;
            if (end >= values) throw new IOException("chave PSF sem terminador");
            String key = new String(bytes, (int)start, end-(int)start, StandardCharsets.US_ASCII);
            if (!key.equals("TITLE_ID") && !key.equals("CONTENT_ID")) continue;
            int format = Short.toUnsignedInt(b.getShort(p+2));
            long length = Integer.toUnsignedLong(b.getInt(p+4));
            long capacity = Integer.toUnsignedLong(b.getInt(p+8));
            long offset = values + Integer.toUnsignedLong(b.getInt(p+12));
            if ((format != 0x0204 && format != 0x0004) || length > capacity ||
                    offset > bytes.length || length > bytes.length - offset)
                throw new IOException("campo PSF inválido: " + key);
            int stop = (int)(offset + length);
            int nul = (int)offset;
            while (nul < stop && bytes[nul] != 0) ++nul;
            for (int k = nul; k < stop; ++k)
                if (bytes[k] != 0 && bytes[k] != ' ') throw new IOException("dados após o identificador " + key);
            String value = new String(bytes, (int)offset, nul-(int)offset, StandardCharsets.US_ASCII)
                    .trim().toUpperCase(Locale.ROOT);
            if (key.equals("TITLE_ID")) {
                if (title != null && !title.equals(value)) throw new Conflict("TITLE_ID duplicado e conflitante");
                title = value;
            } else {
                if (content != null && !content.equals(value)) throw new Conflict("CONTENT_ID duplicado e conflitante");
                content = value;
            }
        }
        String fromTitle = title != null && TITLE.matcher(title).matches() ? title : null;
        Matcher m = CONTENT.matcher(content == null ? "" : content);
        String fromContent = m.matches() ? m.group(1) : null;
        if (fromTitle != null && fromContent != null && !fromTitle.equals(fromContent))
            throw new Conflict("TITLE_ID " + fromTitle + " diverge do CONTENT_ID " + fromContent);
        // Some extracted bases retain a valid CONTENT_ID but omit TITLE_ID.
        // A nonempty, malformed TITLE_ID is not evidence of a different region.
        String result = fromTitle != null ? fromTitle : fromContent;
        if (result == null) throw new IOException("TITLE_ID/CONTENT_ID não identificam uma região PS4");
        return result;
    }
}
