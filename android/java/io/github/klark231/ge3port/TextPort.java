package io.github.klark231.ge3port;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;

// PC text mods on the Switch game (as tools/ge3_textmod.py does, at import). A PC text mod replaces
// resource/common/database/text/<language>/*_<language>.u16 (UTF-16 tables: TextId, TextType, Text, ...), but the Switch
// game's text tables are in its PK archives under hashes of other paths, so those files are never asked for. Each of
// the mod's tables is matched to the game's table of its language (from the mod's folder: us, fr, ge, it, sp, jp, kr,
// tw...) with the most TextIds in common, and that table is written with the mod's Text and SubTitles put in by TextId
// (rows only one version has stay as the game has them) as resource/pkhash/<hash>.u16, which the runtime puts into the
// archives (nnsdk/fs.cpp, archive_overlay). The PC files it came from are removed from the mod.
final class TextPort {
    private TextPort() {}

    static final class Result {
        int tables, rows, unmatched;
        String language = "";

        boolean changed() { return tables > 0; }
    }

    private static final String[] COLUMNS = {"Text", "SubTitles"};

    // the language of a mod file, from its folder or name (GOD EATER 3's language codes), or null
    private static String languageOf(String rel) {
        String low = rel.toLowerCase(Locale.ROOT);
        String[][] codes = {{"us", "en"}, {"ue", "en"}, {"fr", "fr"}, {"ge", "de"}, {"it", "it"}, {"sp", "es"},
                {"as", "es"}, {"jp", "ja"}, {"kr", "ko"}, {"tw", "zh"}, {"cn", "zh"}};
        for (String[] c : codes)
            if (low.contains("/text/" + c[0] + "/") || low.endsWith("_" + c[0] + ".u16")) return c[1];
        return null;
    }

    private static final class Table {
        byte[] bom;
        Charset charset;
        String[] header;
        List<String> lines;  // each with its "\r" if it had one, the header first

        Map<String, Map<String, String>> rows() {
            Map<String, Integer> cols = columns();
            Map<String, Map<String, String>> out = new HashMap<>();
            for (int i = 1; i < lines.size(); i++) {
                String[] cells = strip(lines.get(i)).split("\t", -1);
                if (cells.length == 0 || cells[0].isEmpty()) continue;
                Map<String, String> m = new HashMap<>();
                for (Map.Entry<String, Integer> c : cols.entrySet())
                    if (c.getValue() < cells.length) m.put(c.getKey(), cells[c.getValue()]);
                out.put(cells[0], m);
            }
            return out;
        }

        Map<String, Integer> columns() {
            Map<String, Integer> cols = new HashMap<>();
            for (int i = 0; i < header.length; i++)
                for (String c : COLUMNS)
                    if (c.equals(header[i])) cols.put(c, i);
            return cols;
        }

        byte[] bytes() {
            byte[] body = String.join("\n", lines).getBytes(charset);
            byte[] out = new byte[bom.length + body.length];
            System.arraycopy(bom, 0, out, 0, bom.length);
            System.arraycopy(body, 0, out, bom.length, body.length);
            return out;
        }
    }

    private static String strip(String line) {
        return line.endsWith("\r") ? line.substring(0, line.length() - 1) : line;
    }

    private static Table parse(byte[] data) {
        if (data.length < 16) return null;
        Charset cs;
        if ((data[0] & 0xff) == 0xff && (data[1] & 0xff) == 0xfe) cs = StandardCharsets.UTF_16LE;
        else if ((data[0] & 0xff) == 0xfe && (data[1] & 0xff) == 0xff) cs = StandardCharsets.UTF_16BE;
        else return null;
        String text = new String(data, 2, data.length - 2, cs);
        if (!text.startsWith("TextId\t")) return null;
        Table t = new Table();
        t.bom = Arrays.copyOf(data, 2);
        t.charset = cs;
        t.lines = new ArrayList<>(Arrays.asList(text.split("\n", -1)));
        t.header = strip(t.lines.get(0)).split("\t", -1);
        return t;
    }

    // The language of a game table's Text column
    private static final Map<String, String[]> STOP = new HashMap<>();
    static {
        STOP.put("en", new String[] {" the ", " and ", " of ", " to ", " you ", " is "});
        STOP.put("fr", new String[] {" le ", " la ", " les ", " de ", " et ", " vous "});
        STOP.put("de", new String[] {" der ", " die ", " und ", " das ", " ist ", " nicht "});
        STOP.put("it", new String[] {" il ", " di ", " che ", " per ", " non ", " una "});
        STOP.put("es", new String[] {" el ", " los ", " que ", " para ", " por ", " una "});
    }

    private static String language(Table t) {
        Integer col = t.columns().get("Text");
        if (col == null) return "?";
        StringBuilder sb = new StringBuilder(" ");
        int kana = 0, hangul = 0, han = 0;
        for (int i = 1; i < t.lines.size(); i++) {
            String[] cells = strip(t.lines.get(i)).split("\t", -1);
            if (col >= cells.length) continue;
            String s = cells[col];
            for (int k = 0; k < s.length(); k++) {
                char c = s.charAt(k);
                if (c >= '぀' && c <= 'ヿ') kana++;
                else if (c >= '가' && c <= '힯') hangul++;
                else if (c >= '一' && c <= '鿿') han++;
            }
            sb.append(s.toLowerCase(Locale.ROOT).replaceAll("\\s+", " ")).append(' ');
        }
        if (hangul > 20) return "ko";
        if (kana > 20) return "ja";
        if (han > 20) return "zh";
        String low = sb.toString();
        String best = "?";
        int bestScore = 0;
        for (Map.Entry<String, String[]> e : STOP.entrySet()) {
            int score = 0;
            for (String w : e.getValue())
                for (int at = low.indexOf(w); at >= 0; at = low.indexOf(w, at + 1)) score++;
            if (score > bestScore) {
                bestScore = score;
                best = e.getKey();
            }
        }
        return best;
    }

    private static final class Entry {
        String archive;
        int hash;
        long offset;
        int size, packed;
    }

    private static final class GameTable {
        Entry entry;
        Set<String> ids;
        String language;
    }

    private static byte[] read(RandomAccessFile pk, Entry e, int limit) throws IOException {
        int stored = e.packed != 0 && e.packed != e.size ? e.packed : e.size;
        byte[] raw = new byte[Math.min(stored, limit)];
        pk.seek(e.offset);
        pk.readFully(raw);
        if (stored == e.size) return raw;
        Inflater inf = new Inflater();
        try {
            inf.setInput(raw);
            byte[] out = new byte[limit < stored ? Math.min(e.size, 64) : e.size];
            int n = 0;
            while (n < out.length && !inf.finished()) {
                int got = inf.inflate(out, n, out.length - n);
                if (got == 0 && (inf.needsInput() || inf.needsDictionary())) break;
                n += got;
            }
            return n == out.length ? out : Arrays.copyOf(out, n);
        } catch (DataFormatException ex) {
            return null;
        } finally {
            inf.end();
        }
    }

    // modRomfs: the mod's romfs/ folder; packs: the game's resource/target/nx/pack/mount/retail
    static Result port(File modRomfs, File packs) throws IOException {
        Result r = new Result();
        // The mod's text tables, by language
        Map<String, Map<String, Map<String, Map<String, String>>>> mod = new HashMap<>();  // language -> file -> rows
        Map<String, File> files = new HashMap<>();
        Set<String> allIds = new HashSet<>();
        List<File> stack = new ArrayList<>();
        stack.add(new File(modRomfs, "resource"));
        while (!stack.isEmpty()) {
            File dir = stack.remove(stack.size() - 1);
            File[] kids = dir.listFiles();
            if (kids == null) continue;
            for (File k : kids) {
                if (k.isDirectory()) {
                    if (!k.getName().equalsIgnoreCase("pkhash")) stack.add(k);
                    continue;
                }
                if (!k.getName().toLowerCase(Locale.ROOT).endsWith(".u16")) continue;
                String rel = modRomfs.toPath().relativize(k.toPath()).toString().replace('\\', '/');
                String lang = languageOf(rel);
                if (lang == null) continue;
                Table t = parse(Files.readAllBytes(k.toPath()));
                if (t == null) continue;
                Map<String, Map<String, String>> rows = t.rows();
                mod.computeIfAbsent(lang, x -> new HashMap<>()).put(rel, rows);
                files.put(rel, k);
                allIds.addAll(rows.keySet());
            }
        }
        if (mod.isEmpty() || !packs.isDirectory()) return r;

        // The game's tables that share TextIds with the mod, newest archive first (archive_patch10's entry is the one
        // the game uses)
        File[] pkhs = packs.listFiles((d, n) -> n.endsWith(".pkh"));
        if (pkhs == null) return r;
        List<String> names = new ArrayList<>();
        for (File f : pkhs) names.add(f.getName().substring(0, f.getName().length() - 4));
        names.sort((a, b) -> {
            boolean pa = a.startsWith("archive_patch"), pb = b.startsWith("archive_patch");
            if (pa != pb) return pa ? -1 : 1;
            return pa ? b.compareTo(a) : a.compareTo(b);
        });
        List<GameTable> game = new ArrayList<>();
        Set<Integer> seen = new HashSet<>();
        for (String name : names) {
            byte[] h = Files.readAllBytes(new File(packs, name + ".pkh").toPath());
            if (h.length < 8) continue;
            java.nio.ByteBuffer b = java.nio.ByteBuffer.wrap(h);  // big-endian
            int count = b.getInt(4);
            try (RandomAccessFile pk = new RandomAccessFile(new File(packs, name + ".pk"), "r")) {
                for (int i = 0; i < count && 8 + i * 24 + 24 <= h.length; i++) {
                    Entry e = new Entry();
                    e.archive = name;
                    e.hash = b.getInt(8 + i * 24);
                    e.offset = b.getLong(8 + i * 24 + 8);
                    e.size = b.getInt(8 + i * 24 + 16);
                    e.packed = b.getInt(8 + i * 24 + 20);
                    if (seen.contains(e.hash) || e.size < 16 || e.size > (32 << 20)) continue;
                    byte[] head = read(pk, e, 512);
                    if (head == null || head.length < 2) continue;
                    int b0 = head[0] & 0xff, b1 = head[1] & 0xff;
                    if (!((b0 == 0xff && b1 == 0xfe) || (b0 == 0xfe && b1 == 0xff))) continue;
                    byte[] data = read(pk, e, Integer.MAX_VALUE);
                    Table t = data == null ? null : parse(data);
                    if (t == null) continue;
                    seen.add(e.hash);
                    Set<String> ids = t.rows().keySet();
                    boolean shares = false;
                    for (String id : ids)
                        if (allIds.contains(id)) {
                            shares = true;
                            break;
                        }
                    if (!shares) continue;
                    String lang = language(t);
                    if (!mod.containsKey(lang)) continue;
                    GameTable g = new GameTable();
                    g.entry = e;
                    g.ids = new HashSet<>(ids);
                    g.language = lang;
                    game.add(g);
                }
            }
        }

        // Each mod table -> the game table of its language with the most TextIds in common; two mod files on one table:
        // the one with more in common
        Map<GameTable, String> choice = new HashMap<>();
        Map<GameTable, Integer> choiceCommon = new HashMap<>();
        Map<String, String> langOf = new HashMap<>();
        for (Map.Entry<String, Map<String, Map<String, Map<String, String>>>> byLang : mod.entrySet()) {
            for (Map.Entry<String, Map<String, Map<String, String>>> m : byLang.getValue().entrySet()) {
                langOf.put(m.getKey(), byLang.getKey());
                GameTable best = null;
                int bestN = 0;
                for (GameTable g : game) {
                    if (!g.language.equals(byLang.getKey())) continue;
                    int n = 0;
                    for (String id : m.getValue().keySet())
                        if (g.ids.contains(id)) n++;
                    if (n > bestN) {
                        best = g;
                        bestN = n;
                    }
                }
                if (best == null || bestN < Math.max(1, m.getValue().size() / 4)) {
                    r.unmatched++;
                    continue;
                }
                Integer had = choiceCommon.get(best);
                if (had != null && had >= bestN) {
                    r.unmatched++;
                    continue;
                }
                if (had != null) r.unmatched++;
                choice.put(best, m.getKey());
                choiceCommon.put(best, bestN);
            }
        }

        // The game's table with the mod's lines in it, under its hash
        File out = new File(modRomfs, "resource/pkhash");
        Set<String> langs = new HashSet<>();
        for (Map.Entry<GameTable, String> c : choice.entrySet()) {
            GameTable g = c.getKey();
            Map<String, Map<String, String>> rows = mod.get(langOf.get(c.getValue())).get(c.getValue());
            byte[] data;
            try (RandomAccessFile pk = new RandomAccessFile(new File(packs, g.entry.archive + ".pk"), "r")) {
                data = read(pk, g.entry, Integer.MAX_VALUE);
            }
            Table t = data == null ? null : parse(data);
            if (t == null) continue;
            Map<String, Integer> cols = t.columns();
            int changed = 0;
            for (int i = 1; i < t.lines.size(); i++) {
                String line = t.lines.get(i);
                String end = line.endsWith("\r") ? "\r" : "";
                String[] cells = strip(line).split("\t", -1);
                Map<String, String> m = cells.length > 0 ? rows.get(cells[0]) : null;
                if (m == null) continue;
                boolean any = false;
                for (Map.Entry<String, Integer> col : cols.entrySet()) {
                    String v = m.get(col.getKey());
                    if (v != null && !v.isEmpty() && col.getValue() < cells.length && !v.equals(cells[col.getValue()])) {
                        cells[col.getValue()] = v;
                        any = true;
                    }
                }
                if (any) {
                    t.lines.set(i, String.join("\t", cells) + end);
                    changed++;
                }
            }
            Files.createDirectories(out.toPath());
            Files.write(new File(out, String.format(Locale.ROOT, "%08x.u16", g.entry.hash)).toPath(), t.bytes());
            //noinspection ResultOfMethodCallIgnored
            files.get(c.getValue()).delete();  // the PC file: in the archive now
            r.tables++;
            r.rows += changed;
            langs.add(langOf.get(c.getValue()));
        }
        r.language = String.join(", ", langs);
        return r;
    }
}
