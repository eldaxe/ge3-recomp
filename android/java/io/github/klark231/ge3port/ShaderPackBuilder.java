package io.github.klark231.ge3port;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.zip.Inflater;

// The whole shader pack made on the phone from the game's own files. GOD EATER 3 keeps everything in a few PK archives,
// resource/target/nx/pack/mount/retail/<name>.pk with its index <name>.pkh ("PKH\0", a big-endian count, then 24-byte
// big-endian entries {hash, 0, offset (8), size, packed size (0: stored)}; each file zlib on its own). The shaders are
// the .csp files (resource/target/nx/shader: 392 in archive00, 111 more in archive_patch10), but the index has only
// hashes, so this doesn't look for them by name: it reads every file that can hold code (not textures, sound, movies,
// tables or text, told by their first bytes) and takes each NVN shader in it. Each is a control section (0x880 bytes,
// magic 0x98761234, its stage at +0x714 and where its code's constants start and end at +0x700 / +0x704) and its code
// (magic 0x12345678; 0x12345679 a compute's), the code being the next one after the control section not taken yet (or
// else the last one before it). A shader's print is FNV-1a over its code up to its constants (a vertex shader in two
// programs: up to +0x704), as the runtime prints it, so one in two archives (archive_patch10 has new versions) is kept
// once per version. They go to <data>/ge3_shaders_game.pack (MH Rise's format), a file of its own: the runtime appends
// what the game uses to ge3_shaders.pack while it runs, so two writers never share a file. The warm-up reads
// ge3_shaders.pack first (what this player has seen), then this one.
//
// Memory: one file at a time, unpacked into a reused off-heap buffer (the largest so far; files over 96 MB are passed).
final class ShaderPackBuilder {
    private ShaderPackBuilder() {}

    static final String MARKER = "shader_pack_built.txt";  // what the last build did (and that it ran: once by itself)
    private static final int CONTROL = 0x880, CONTROL_MAGIC = 0x98761234, CODE_MAGIC = 0x12345678,
            COMPUTE_MAGIC = 0x12345679, HEADER = 0x30, MAX_FILE = 96 << 20;
    // The archives, the patch first (any other .pkh there is read too, after these)
    private static final String[] ARCHIVES = {"archive_patch10", "archive00", "archive01"};

    // What the build is at: a line of text and how far (0..100, by the archives' bytes read); cancelled() stops it
    interface Progress {
        void at(String what, int percent);

        default boolean cancelled() {
            return false;
        }
    }

    static final class Cancelled extends IOException {
        Cancelled() {
            super("cancelled");
        }
    }

    // The game's romfs folder, from rutas.txt (the start screen writes it); null if it isn't there
    static File romfs(File data) {
        try {
            for (String line : Files.readAllLines(new File(data, "rutas.txt").toPath(), StandardCharsets.UTF_8))
                if (line.startsWith("romfs=")) {
                    File f = new File(line.substring(6).trim());
                    return f.isDirectory() ? f : null;
                }
        } catch (IOException ignored) {
        }
        File f = new File(data, "romfs");
        return f.isDirectory() ? f : null;
    }

    static File packageFile(File romfs) {
        return new File(romfs, "resource/target/nx/pack/mount/retail");
    }

    /** The archives in the game files, the patch first; each a {pkh, pk} */
    static File[][] archives(File romfs) {
        File dir = packageFile(romfs);
        java.util.List<File[]> out = new java.util.ArrayList<>();
        Set<String> taken = new HashSet<>();
        java.util.List<String> names = new java.util.ArrayList<>(Arrays.asList(ARCHIVES));
        String[] all = dir.list();
        if (all != null) {
            Arrays.sort(all);
            for (String n : all)
                if (n.endsWith(".pkh")) names.add(n.substring(0, n.length() - 4));
        }
        for (String n : names) {
            File pkh = new File(dir, n + ".pkh"), pk = new File(dir, n + ".pk");
            if (pkh.isFile() && pk.isFile() && taken.add(n)) out.add(new File[] {pkh, pk});
        }
        return out.toArray(new File[0][]);
    }

    // Once by itself (GameActivity, in the background): when the game files are found and it never ran
    static boolean wanted(File data) {
        File romfs = romfs(data);
        return Game.SHADER_PACKAGE && !new File(data, MARKER).exists() && romfs != null && archives(romfs).length > 0;
    }

    /** Builds and merges; returns what it did, in words (also written to the marker) */
    static String build(File data, Progress progress) throws IOException {
        File romfs = romfs(data);
        if (romfs == null) throw new IOException("the game files (romfs) aren't set yet");
        File[][] archives = archives(romfs);
        if (archives.length == 0) throw new IOException("no " + packageFile(romfs).getPath() + "/archive00.pkh in the game files");
        long start = System.currentTimeMillis();
        File pack = new File(data, ShaderPack.GAME + ".build");
        int programs = 0, files = 0, withShaders = 0;
        StringBuilder where = new StringBuilder();
        // How much there is to read, for the percentage
        long total = 0, read = 0;
        java.util.List<Entry[]> all = new java.util.ArrayList<>();
        for (File[] a : archives) {
            Entry[] es = entries(a[0]);
            all.add(es);
            for (Entry e : es) total += e.stored();
        }
        total = Math.max(1, total);
        int lastPercent = -1;
        try {
            Set<Long> seen = new HashSet<>();
            int count = 0;
            ByteBuffer m = ByteBuffer.allocateDirect(1 << 20).order(ByteOrder.LITTLE_ENDIAN);
            byte[] in = new byte[1 << 16], buf = new byte[1 << 16], control = new byte[CONTROL];
            Inflater inflater = new Inflater();
            try (RandomAccessFile out = new RandomAccessFile(pack, "rw")) {
                out.setLength(0);
                out.write(new byte[] {'R', 'S', 'P', 'K', 1, 0, 0, 0, 0, 0, 0, 0});
                for (int ai = 0; ai < archives.length; ai++) {
                    File[] a = archives[ai];
                    String name = a[0].getName();
                    Entry[] entries = all.get(ai);
                    int found = 0;
                    try (RandomAccessFile pk = new RandomAccessFile(a[1], "r")) {
                        long pkLength = pk.length();
                        for (int i = 0; i < entries.length; i++) {
                            Entry e = entries[i];
                            read += e.stored();
                            int percent = (int) (read * 100 / total);
                            if (percent != lastPercent || (i & 511) == 0) {
                                if (progress.cancelled()) throw new Cancelled();
                                lastPercent = percent;
                                progress.at(String.format(Locale.ROOT, "%s: %d shaders so far",
                                        name.substring(0, name.length() - 4), count), Math.min(99, percent));
                            }
                            if (e.size < CONTROL + 8 || e.size > MAX_FILE || e.offset + e.stored() > pkLength) continue;
                            if (m.capacity() < e.size)
                                m = ByteBuffer.allocateDirect((int) Math.min(MAX_FILE, Math.max(e.size, (long) m.capacity() * 2)))
                                        .order(ByteOrder.LITTLE_ENDIAN);
                            m.clear();
                            // The first bytes first: files that can't hold code aren't unpacked further
                            if (!unpack(pk, e, m, inflater, in, buf, 64) || skip(m)) continue;
                            m.clear();
                            if (!unpack(pk, e, m, inflater, in, buf, (int) e.size)) continue;
                            m.flip();
                            files++;
                            int[] controls = find(m, CONTROL_MAGIC, null);
                            if (controls.length == 0) continue;
                            int[] codes = find(m, CODE_MAGIC, find(m, COMPUTE_MAGIC, null));
                            Arrays.sort(codes);
                            boolean[] used = new boolean[codes.length];
                            int length = m.limit(), before = count;
                            for (int at : controls) {
                                if ((long) at + CONTROL > length) continue;
                                int stage = m.getInt(at + 0x714);
                                long size = Math.max(m.getInt(at + 0x700) & 0xFFFFFFFFL, m.getInt(at + 0x704) & 0xFFFFFFFFL);
                                if (stage < 0 || stage > 5 || size == 0 || size > 0x110000) continue;
                                int code = pick(codes, used, at, (int) size, length);
                                if (code < 0) continue;
                                int n = (int) Math.min(size, length - code);
                                programs++;
                                m.position(at);
                                m.get(control);
                                long print = print(control, m, code, n);
                                if (print == 0 || !seen.add(print)) continue;
                                byte[] body = new byte[n];
                                m.position(code);
                                m.get(body);
                                ByteBuffer head = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN);
                                head.putLong(print).putInt(stage).putInt(n);
                                out.write(head.array());
                                out.write(control);
                                out.write(body);
                                count++;
                            }
                            withShaders++;
                            found += count - before;
                        }
                    }
                    where.append(String.format(Locale.ROOT, "%s%s %d", where.length() > 0 ? ", " : "",
                            name.substring(0, name.length() - 4), found));
                }
                out.seek(8);
                out.write(ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(count).array());
            } finally {
                inflater.end();
            }
            if (count == 0)
                throw new IOException("no shaders found in the game's archives (" + files + " files read)");
            File game = new File(data, ShaderPack.GAME);
            Files.move(pack.toPath(), game.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            String done = String.format(Locale.ROOT,
                    "%d shaders from the game files (%d programs in %d files; new per archive: %s; %.0f MB) in %d s", count,
                    programs, withShaders, where, game.length() / 1048576.0, (System.currentTimeMillis() - start) / 1000);
            writeMarker(data, done);
            return done;
        } catch (Cancelled e) {
            writeMarker(data, "skipped (make it in Settings -> Performance -> Shader pack)");
            throw e;
        } catch (IOException | RuntimeException e) {
            writeMarker(data, "failed: " + e.getMessage());
            throw e instanceof IOException ? (IOException) e : new IOException(e.toString(), e);
        } finally {
            pack.delete();
        }
    }

    private static void writeMarker(File data, String text) {
        try {
            Files.write(new File(data, MARKER).toPath(), (text + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    // ---- the archives ----

    static final class Entry {
        long size, packed, offset;  // packed 0: stored

        long stored() {
            return packed != 0 ? packed : size;
        }
    }

    static Entry[] entries(File pkh) throws IOException {
        byte[] h = Files.readAllBytes(pkh.toPath());
        if (h.length < 8 || h[0] != 'P' || h[1] != 'K' || h[2] != 'H' || h[3] != 0)
            throw new IOException(pkh.getName() + " isn't a PK index this reads");
        ByteBuffer b = ByteBuffer.wrap(h).order(ByteOrder.BIG_ENDIAN);
        int count = b.getInt(4);
        if (count < 0 || 8L + 24L * count > h.length) throw new IOException(pkh.getName() + " is cut short");
        Entry[] out = new Entry[count];
        for (int i = 0; i < count; i++) {
            int at = 8 + 24 * i;
            Entry e = new Entry();
            e.offset = b.getLong(at + 8);
            e.size = b.getInt(at + 16) & 0xFFFFFFFFL;
            e.packed = b.getInt(at + 20) & 0xFFFFFFFFL;
            out[i] = e;
        }
        return out;
    }

    /** Unpacks the first `want` bytes of a file into m (from its position); false if it can't be read */
    private static boolean unpack(RandomAccessFile pk, Entry e, ByteBuffer m, Inflater inflater, byte[] in, byte[] buf,
            int want) throws IOException {
        long left = e.stored();
        pk.seek(e.offset);
        boolean zlib = e.packed != 0 && e.packed != e.size;
        if (!zlib) {
            int n = (int) Math.min(want, left);
            while (n > 0) {
                int k = pk.read(in, 0, Math.min(in.length, n));
                if (k <= 0) return false;
                m.put(in, 0, k);
                n -= k;
            }
            return true;
        }
        inflater.reset();
        int got = 0;
        try {
            while (got < want && !inflater.finished()) {
                if (inflater.needsInput()) {
                    if (left <= 0) return false;
                    int k = pk.read(in, 0, (int) Math.min(in.length, left));
                    if (k <= 0) return false;
                    left -= k;
                    inflater.setInput(in, 0, k);
                }
                int k = inflater.inflate(buf, 0, Math.min(buf.length, want - got));
                if (k == 0 && (inflater.needsDictionary() || (inflater.needsInput() && left <= 0))) return false;
                m.put(buf, 0, k);
                got += k;
            }
        } catch (java.util.zip.DataFormatException ex) {
            return false;
        }
        return true;
    }

    /** Files that can't hold shader code, by their first bytes (m holds them, from 0 to its position) */
    private static boolean skip(ByteBuffer m) {
        if (m.position() < 8) return true;
        int b0 = m.get(0) & 0xFF;
        // text: comments, JSON, XML, CSV and the like, also UTF-8 / UTF-16 with a BOM
        if (b0 == '/' || b0 == '{' || b0 == '[' || b0 == '<' || b0 == ';' || b0 == 0xEF || b0 == 0xFF || b0 == 0xFE) return true;
        String magic = new String(new byte[] {m.get(0), m.get(1), m.get(2), m.get(3)}, StandardCharsets.ISO_8859_1);
        switch (magic) {
            case "BNTX":  // textures
            case "DDS ":
            case "AFS2":  // CRI sound
            case "@UTF":  // CRI tables (ACB / ACF)
            case "FORM":  // audio
            case "OTTO":  // fonts
            case "RIFF":
            case "CRID":  // CRI movies
                return true;
            default:
                return false;
        }
    }

    // ---- programs ----

    /** Every byte offset the 32-bit word is at (any alignment), with `also`'s offsets added */
    static int[] find(ByteBuffer m, int magic, int[] also) {
        int[] out = also != null ? Arrays.copyOf(also, Math.max(16, also.length * 2)) : new int[1024];
        int n = also != null ? also.length : 0;
        int limit = m.limit() - 3;
        byte b0 = (byte) magic, b1 = (byte) (magic >>> 8), b2 = (byte) (magic >>> 16), b3 = (byte) (magic >>> 24);
        for (int i = 0; i < limit; i++) {
            if (m.get(i) != b0 || m.get(i + 1) != b1 || m.get(i + 2) != b2 || m.get(i + 3) != b3) continue;
            if (n == out.length) out = Arrays.copyOf(out, n * 2);
            out[n++] = i;
        }
        return Arrays.copyOf(out, n);
    }

    /** The code for the control section at `at`: the next code after it not taken yet, or else the last one before it */
    static int pick(int[] codes, boolean[] used, int at, int size, long length) {
        int k = Arrays.binarySearch(codes, at + 1);
        if (k < 0) k = -k - 1;
        while (k < codes.length && (used[k] || (long) codes[k] + size > length)) k++;
        if (k < codes.length) {
            used[k] = true;
            return codes[k];
        }
        k = Arrays.binarySearch(codes, at);
        k = k < 0 ? -k - 2 : k - 1;
        while (k >= 0 && (used[k] || codes[k] + size > at)) k--;
        if (k >= 0) {
            used[k] = true;
            return codes[k];
        }
        return -1;
    }

    private static int u32(byte[] b, int at) {
        return (b[at] & 0xFF) | (b[at + 1] & 0xFF) << 8 | (b[at + 2] & 0xFF) << 16 | (b[at + 3] & 0xFF) << 24;
    }

    /** How much of the code the print covers (0: none) */
    static long printLength(byte[] control) {
        long stage = u32(control, 0x714) & 0xFFFFFFFFL, first = u32(control, 0x748) & 0xFFFFFFFFL,
                second = u32(control, 0x754) & 0xFFFFFFFFL, secondSize = u32(control, 0x758) & 0xFFFFFFFFL,
                total = u32(control, 0x704) & 0xFFFFFFFFL;
        boolean dual = stage == 0 && first == HEADER && second > first && secondSize != 0 && second + secondSize <= total
                && total <= 0x100000;
        if (dual) return total;
        long begin = u32(control, 0x700) & 0xFFFFFFFFL;
        return begin <= 0x100000 ? begin : 0;
    }

    static long print(byte[] control, ByteBuffer m, int code, int available) {
        long n = printLength(control);
        if (n == 0 || n > available) return 0;
        long h = 0xcbf29ce484222325L;
        for (int i = 0; i < n; i++) h = (h ^ (m.get(code + i) & 0xFF)) * 0x100000001b3L;
        return h;
    }
}
