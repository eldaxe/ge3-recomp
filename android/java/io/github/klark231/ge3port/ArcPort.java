package io.github.klark231.ge3port;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.zip.DataFormatException;
import java.util.zip.Deflater;
import java.util.zip.Inflater;

import javax.crypto.Cipher;
import javax.crypto.spec.SecretKeySpec;

// PC .arc archives of MH Stories 2 made into the Switch game's. The two are the same MT Framework v7 archive (8-byte
// header, 144-byte entries: 128-byte path, type hash, compressed size, size with flags, offset; zlib data from 0x8000)
// and most files in them are byte for byte the same; what differs, checked against the Switch game's em359.arc:
//  - PC archives are "ARCC": everything after the header is Blowfish ECB with the key below, on 4-byte-swapped words.
//  - Textures (rTexture, v0xA3): the PC's have a u64 offset per mip after the 16-byte header and linear data; the
//    Switch's have the data's size (u32), a u32 offset per mip, and every mip block-linear (Tegra GOBs of 64 bytes x 8
//    rows, 2^sy GOBs per block, sy from the mip's own row count: clamp(log2(rows) - 3, 0, 4)), padded to whole GOB
//    blocks. Capcom also shipped the big ones at half size (the PC's mip 1 is the Switch's mip 0, byte for byte), the
//    size the game's memory is planned for on the Switch: those lose their top mip here too.
//  - Materials (rMaterial): the word at 0x10 (the shader package's hash) is the platform's.
//  - Sounds: MS-ADPCM waves to DSP-ADPCM, and the banks and requests that name them (SoundPort).
final class ArcPort {
    private ArcPort() {}

    static final int TEXTURE = 0x241f5deb, MATERIAL = 0x2749c8a8;
    static final int MRL_PC = 0x7a241ec7, MRL_NX = 0xa7e737e1;
    private static final byte[] KEY = "QZHaM;-5:)dV#".getBytes(StandardCharsets.US_ASCII);
    private static final int ENTRY = 144, DATA_START = 0x8000;

    /** What a conversion did, for the import message */
    static final class Result {
        int archives, textures, materials, halved, sounds;
        final List<String> skipped = new ArrayList<>();  // textures left as they were (with why)

        boolean changed() { return archives > 0; }
    }

    /** Every .arc under dir that comes from the PC game is rewritten as the Switch game's */
    static Result portTree(File dir) throws IOException {
        Result r = new Result();
        walk(dir, r);
        return r;
    }

    private static void walk(File f, Result r) throws IOException {
        File[] kids = f.listFiles();
        if (kids == null) return;
        Arrays.sort(kids);
        for (File k : kids) {
            if (k.isDirectory()) walk(k, r);
            else if (k.getName().toLowerCase(java.util.Locale.ROOT).endsWith(".arc")) {
                byte[] out = port(Files.readAllBytes(k.toPath()), r, k.getName());
                if (out != null) {
                    File tmp = new File(k.getPath() + ".tmp");
                    Files.write(tmp.toPath(), out);
                    if (!tmp.renameTo(k)) {
                        Files.copy(tmp.toPath(), k.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                        tmp.delete();
                    }
                    r.archives++;
                }
            }
        }
    }

    /** The Switch version of a PC archive; null if it's already the Switch's (or not an archive) */
    static byte[] port(byte[] arc, Result r, String name) throws IOException {
        if (arc.length < 8 || arc[0] != 'A' || arc[1] != 'R' || arc[2] != 'C') return null;
        boolean encrypted = arc[3] == 'C';
        if (!encrypted && arc[3] != 0) return null;
        ByteBuffer h = ByteBuffer.wrap(arc).order(ByteOrder.LITTLE_ENDIAN);
        if (h.getShort(4) != 7) return null;
        int count = h.getShort(6) & 0xFFFF;
        if (encrypted) arc = decrypt(arc);
        h = ByteBuffer.wrap(arc).order(ByteOrder.LITTLE_ENDIAN);
        if (8 + (long) count * ENTRY > arc.length) throw new IOException(name + ": broken archive");

        List<byte[]> data = new ArrayList<>(count);
        int[] types = new int[count], flags = new int[count];
        boolean changed = encrypted;
        List<Integer> waves = new ArrayList<>();
        List<java.util.concurrent.Future<byte[]>> jobs = new ArrayList<>();
        for (int i = 0; i < count; i++) {
            int e = 8 + i * ENTRY;
            types[i] = h.getInt(e + 128);
            int cs = h.getInt(e + 132), ds = h.getInt(e + 136), off = h.getInt(e + 140);
            flags[i] = ds & 0xE0000000;
            int size = ds & 0x1FFFFFFF;
            if (off < 0 || cs < 0 || (long) off + cs > arc.length) throw new IOException(name + ": broken archive");
            byte[] file = inflate(arc, off, cs, size);
            byte[] ported = null;
            if (types[i] == TEXTURE) ported = texture(file, r, path(arc, e));
            else if (types[i] == MATERIAL) ported = material(file, r);
            else if (types[i] == SoundPort.WAVE_PC) {
                // re-encoding is the slow part: on all cores, filled in below
                final byte[] src = file;
                waves.add(i);
                jobs.add(pool().submit(() -> SoundPort.wave(src)));
                data.add(null);
                continue;
            } else if (types[i] == SoundPort.BANK) ported = SoundPort.bank(file);
            else if (types[i] == SoundPort.REQUEST) ported = SoundPort.request(file);
            changed |= ported != null;
            data.add(ported != null ? ported : file);
        }
        for (int j = 0; j < waves.size(); j++) {
            int i = waves.get(j);
            byte[] ported;
            try {
                ported = jobs.get(j).get();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException("stopped");
            } catch (java.util.concurrent.ExecutionException e) {
                ported = null;  // a broken wave: kept as it was, below
            }
            if (ported != null) {
                types[i] = SoundPort.WAVE_NX;
                r.sounds++;
                changed = true;
                data.set(i, ported);
            } else {
                // not a wave this knows: kept, the archive still loads and that sound may be silent
                data.set(i, inflate(arc, h.getInt(8 + i * ENTRY + 140), h.getInt(8 + i * ENTRY + 132),
                        h.getInt(8 + i * ENTRY + 136) & 0x1FFFFFFF));
                r.skipped.add(path(arc, 8 + i * ENTRY) + " (sound format)");
            }
        }
        if (!changed) return null;  // a Switch archive already

        ByteArrayOutputStream body = new ByteArrayOutputStream(arc.length);
        int headerEnd = Math.max(DATA_START, (8 + count * ENTRY + 15) & ~15);
        byte[] table = new byte[headerEnd];
        ByteBuffer t = ByteBuffer.wrap(table).order(ByteOrder.LITTLE_ENDIAN);
        t.put("ARC\0".getBytes(StandardCharsets.US_ASCII)).putShort((short) 7).putShort((short) count);
        Deflater d = new Deflater(Deflater.DEFAULT_COMPRESSION);
        byte[] buf = new byte[1 << 16];
        for (int i = 0; i < count; i++) {
            int e = 8 + i * ENTRY;
            System.arraycopy(arc, e, table, e, 128);
            byte[] f = data.get(i);
            d.reset();
            d.setInput(f);
            d.finish();
            int before = body.size();
            while (!d.finished()) body.write(buf, 0, d.deflate(buf));
            t.putInt(e + 128, types[i]).putInt(e + 132, body.size() - before)
                .putInt(e + 136, (f.length & 0x1FFFFFFF) | (flags[i] != 0 ? flags[i] : 0x40000000))
                .putInt(e + 140, headerEnd + before);
            data.set(i, null);
        }
        d.end();
        ByteArrayOutputStream out = new ByteArrayOutputStream(headerEnd + body.size());
        out.write(table);
        body.writeTo(out);
        return out.toByteArray();
    }

    private static java.util.concurrent.ExecutorService pool;

    private static synchronized java.util.concurrent.ExecutorService pool() {
        if (pool == null) {
            int n = Math.max(1, Runtime.getRuntime().availableProcessors());
            pool = java.util.concurrent.Executors.newFixedThreadPool(n, run -> {
                Thread t = new Thread(run, "ArcPort");
                t.setDaemon(true);
                return t;
            });
        }
        return pool;
    }

    private static String path(byte[] arc, int e) {
        int n = 0;
        while (n < 128 && arc[e + n] != 0) n++;
        return new String(arc, e, n, StandardCharsets.ISO_8859_1);
    }

    static byte[] decrypt(byte[] arc) throws IOException {
        byte[] out = arc.clone();
        int n = (arc.length - 8) & ~7;
        try {
            Cipher c = Cipher.getInstance("Blowfish/ECB/NoPadding");
            c.init(Cipher.DECRYPT_MODE, new SecretKeySpec(KEY, "Blowfish"));
            byte[] body = Arrays.copyOfRange(arc, 8, 8 + n);
            swap(body);
            byte[] plain = c.doFinal(body);
            swap(plain);
            System.arraycopy(plain, 0, out, 8, n);
        } catch (java.security.GeneralSecurityException e) {
            throw new IOException("can't decrypt a PC archive: " + e.getMessage());
        }
        out[3] = 0;
        return out;
    }

    private static void swap(byte[] b) {
        for (int i = 0; i + 3 < b.length; i += 4) {
            byte x = b[i];
            b[i] = b[i + 3];
            b[i + 3] = x;
            x = b[i + 1];
            b[i + 1] = b[i + 2];
            b[i + 2] = x;
        }
    }

    private static byte[] inflate(byte[] src, int off, int len, int size) throws IOException {
        Inflater inf = new Inflater();
        try {
            inf.setInput(src, off, len);
            byte[] out = new byte[size];
            int got = 0;
            while (got < size && !inf.finished()) {
                int n = inf.inflate(out, got, size - got);
                if (n == 0 && (inf.needsInput() || inf.needsDictionary())) break;
                got += n;
            }
            if (got != size) throw new IOException("a file in the archive is cut short");
            return out;
        } catch (DataFormatException e) {
            throw new IOException("a file in the archive is damaged");
        } finally {
            inf.end();
        }
    }

    // ---- materials ----

    static byte[] material(byte[] f, Result r) {
        if (f.length < 0x14 || f[0] != 'M' || f[1] != 'R' || f[2] != 'L') return null;
        ByteBuffer b = ByteBuffer.wrap(f).order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt(0x10) != MRL_PC) return null;
        byte[] out = f.clone();
        ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).putInt(0x10, MRL_NX);
        r.materials++;
        return out;
    }

    // ---- textures ----

    static final int GOB = 512;
    // MT formats whose units are 4x4 blocks of 16 bytes (BC7 and its kind): the same size as 1 byte per pixel, so the
    // size alone can't tell them from 8-bit formats. Anything of 8 bytes per 4x4 block is BC1/BC4 by its size.
    private static final int[] BLOCK16 = {0x15, 0x17, 0x18, 0x19, 0x1F, 0x20, 0x2A, 0x37, 0x38};

    /** null if it isn't a PC texture this knows (left as it is; the reason is in r.skipped when it's a PC one) */
    static byte[] texture(byte[] f, Result r, String name) {
        if (f.length < 16 || f[0] != 'T' || f[1] != 'E' || f[2] != 'X' || f[3] != 0) return null;
        ByteBuffer b = ByteBuffer.wrap(f).order(ByteOrder.LITTLE_ENDIAN);
        int d1 = b.getInt(4), d2 = b.getInt(8), d3 = b.getInt(12);
        if ((d1 & 0xFFF) != 0xA3) return null;
        int mips = d2 & 0x3F, w = (d2 >>> 6) & 0x1FFF, h = d2 >>> 19;
        int faces = d3 & 0xFF, fmt = (d3 >>> 8) & 0xFF;
        if (mips == 0 || w == 0 || h == 0) return null;
        // the PC's: a u64 offset per mip (and face), the first right after that table
        int table = 16 + 8 * mips * Math.max(1, faces);
        if (f.length < table || b.getLong(16) != table) return null;  // already the Switch's (u32 size, u32 offsets)
        if (faces != 1) {
            r.skipped.add(name + " (cube map)");
            return null;
        }
        long[] off = new long[mips + 1];
        for (int m = 0; m < mips; m++) off[m] = b.getLong(16 + 8 * m);
        off[mips] = f.length;
        // what a unit is: a pixel of n bytes or a 4x4 block of 8/16 bytes, from mip 0's size
        long size0 = off[1] - off[0];
        int bw4 = (w + 3) / 4, bh4 = (h + 3) / 4;
        int unitPx, unitBytes;
        boolean b16 = Arrays.stream(BLOCK16).anyMatch(x -> x == fmt);
        if (size0 == (long) bw4 * bh4 * 8) { unitPx = 4; unitBytes = 8; }
        else if (b16 && size0 == (long) bw4 * bh4 * 16) { unitPx = 4; unitBytes = 16; }
        else if (size0 % ((long) w * h) == 0 && size0 / ((long) w * h) <= 16) { unitPx = 1; unitBytes = (int) (size0 / ((long) w * h)); }
        else if (size0 == (long) bw4 * bh4 * 16) { unitPx = 4; unitBytes = 16; }
        else {
            r.skipped.add(name + " (format 0x" + Integer.toHexString(fmt) + ")");
            return null;
        }
        if (16 % unitBytes != 0 && unitBytes % 16 != 0) {
            r.skipped.add(name + " (" + unitBytes + " bytes per pixel)");
            return null;
        }
        // half size for the big ones, as Capcom did (only when there's a mip to drop to)
        int drop = (mips > 1 && Math.min(w, h) >= 256) ? 1 : 0;
        int outMips = mips - drop, ow = Math.max(1, w >> drop), oh = Math.max(1, h >> drop);

        List<byte[]> parts = new ArrayList<>(outMips);
        int total = 0;
        for (int m = drop; m < mips; m++) {
            int mw = Math.max(1, w >> m), mh = Math.max(1, h >> m);
            int cols = (mw + unitPx - 1) / unitPx, rows = (mh + unitPx - 1) / unitPx;
            int rowBytes = cols * unitBytes;
            if (off[m] < table || off[m] + (long) rowBytes * rows > f.length) {
                r.skipped.add(name + " (mip sizes)");
                return null;
            }
            int wp = (rowBytes + 15) / 16;  // 16-byte packets per row
            byte[] lin = new byte[wp * 16 * rows];
            for (int y = 0; y < rows; y++) System.arraycopy(f, (int) off[m] + y * rowBytes, lin, y * wp * 16, rowBytes);
            byte[] sw = swizzle(lin, wp, rows, blockHeightLog(rows));
            parts.add(sw);
            total += sw.length;
        }
        int head = 16 + 4 + 4 * outMips;
        byte[] out = new byte[head + total];
        ByteBuffer o = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN);
        int firstRows = (oh + unitPx - 1) / unitPx;
        // byte 7's low nibble: 1 on the Switch's textures with blocks of 4+ GOBs at mip 0, 0 on the small ones
        int nd1 = (d1 & ~0x0F000000) | (blockHeightLog(firstRows) >= 2 ? 0x01000000 : 0);
        o.putInt(0, b.getInt(0)).putInt(4, nd1).putInt(8, outMips | (ow << 6) | (oh << 19))
            .putInt(12, d3).putInt(16, total);
        int at = 0;
        for (int i = 0; i < outMips; i++) {
            o.putInt(20 + 4 * i, at);
            System.arraycopy(parts.get(i), 0, out, head + at, parts.get(i).length);
            at += parts.get(i).length;
        }
        r.textures++;
        if (drop > 0) r.halved++;
        return out;
    }

    /** sy of a mip: clamp(ceil(log2(rows)) - 3, 0, 4) */
    static int blockHeightLog(int rows) {
        int l = rows <= 1 ? 0 : 32 - Integer.numberOfLeadingZeros(rows - 1);
        return Math.max(0, Math.min(4, l - 3));
    }

    // 16-byte packets in rows of wp, into GOBs (4 packets x 8 rows, 512 bytes) stacked 2^sy high in blocks
    private static final int[][] INNER = new int[8][4];

    static {
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 4; x++)
                INNER[y][x] = (x / 2) * 256 + (y / 2) * 64 + (x % 2) * 32 + (y % 2) * 16;
    }

    static byte[] swizzle(byte[] lin, int wp, int hp, int sy) {
        int bh = 1 << sy, rpb = 8 * bh;
        int hyperW = (wp + 3) / 4, hyperH = (hp + rpb - 1) / rpb, blk = GOB * bh;
        byte[] out = new byte[hyperW * hyperH * blk];
        for (int y = 0; y < hp; y++) {
            int baseY = (y / rpb) * hyperW * blk + ((y / 8) % bh) * GOB;
            int[] inner = INNER[y % 8];
            int src = y * wp * 16;
            for (int x = 0; x < wp; x++)
                System.arraycopy(lin, src + x * 16, out, baseY + (x / 4) * blk + inner[x % 4], 16);
        }
        return out;
    }
}
