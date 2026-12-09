# GOD EATER 3: turn a loose-file text mod (made for the PC version: resource/common/database/text/us/*_us.u16, as the
# Indonesian packs are) into one the Switch game uses.
#
# The Switch game's text tables are in its PK archives, found by a hash of a path that isn't the PC one, so a PC
# mod's files are never asked for. This finds the game's own tables by content (UTF-16 tables whose first row is
# TextId, TextType, Text, ...), matches each of the mod's tables to the game's table of the chosen language with the
# same TextIds, and writes the game's table with the mod's Text and SubTitles put in row by row (rows the mod hasn't
# stay as the game has them: the Switch version has rows the PC one doesn't, and the other way round). Written as
# romfs/resource/pkhash/<hash>.u16: the port (v1.0.4 and later) puts them into the archives.
#
#   python ge3_textmod.py "<the game's romfs folder>" <the mod: .zip or folder> [out.zip] [--lang en]
#
# --lang: the language the mod replaces (en: English, the default; fr, de, it, es, ja, ko, zh). Set Game language to
# it in the port.
import collections
import os
import struct
import sys
import zipfile
import zlib

args = sys.argv[1:]
lang = "en"
if "--lang" in args:
    k = args.index("--lang")
    lang = args[k + 1].lower() if k + 1 < len(args) else "en"
    del args[k:k + 2]
if len(args) < 2:
    sys.exit(__doc__ if __doc__ else "usage: ge3_textmod.py <romfs> <mod> [out.zip] [--lang en]")
romfs, mod_path = args[0], args[1]
out = args[2] if len(args) > 2 else os.path.join(os.path.dirname(os.path.abspath(mod_path)),
                                                    os.path.splitext(os.path.basename(mod_path))[0] + "_Switch.zip")
packs = os.path.join(romfs, "resource", "target", "nx", "pack", "mount", "retail")
if not os.path.isdir(packs):
    sys.exit("no %s: give the romfs folder (the one with resource/ in it)" % packs)

COLUMNS = ("Text", "SubTitles")


def parse(data):
    # (bom, encoding, header, rows: [cells], line endings) of a UTF-16 text table, or None
    bom = data[:2]
    enc = "utf-16-le" if bom == b"\xff\xfe" else "utf-16-be" if bom == b"\xfe\xff" else None
    if not enc:
        return None
    text = data[2:].decode(enc, errors="replace")
    if not text.startswith("TextId\t"):
        return None
    lines = text.split("\n")
    header = lines[0].rstrip("\r").split("\t")
    return bom, enc, header, lines


def rows_by_id(header, lines):
    cols = {h: i for i, h in enumerate(header) if h in COLUMNS}
    out = {}
    for line in lines[1:]:
        cells = line.rstrip("\r").split("\t")
        if cells and cells[0]:
            out[cells[0]] = {h: cells[i] for h, i in cols.items() if i < len(cells)}
    return out


# The mod's tables
mod_tables = {}  # file name -> {TextId: {column: text}}
if os.path.isdir(mod_path):
    for dirpath, _, files in os.walk(mod_path):
        for f in files:
            if f.lower().endswith(".u16"):
                t = parse(open(os.path.join(dirpath, f), "rb").read())
                if t:
                    mod_tables[os.path.relpath(os.path.join(dirpath, f), mod_path)] = rows_by_id(t[2], t[3])
else:
    with zipfile.ZipFile(mod_path) as z:
        for n in z.namelist():
            if n.lower().endswith(".u16"):
                t = parse(z.read(n))
                if t:
                    mod_tables[n] = rows_by_id(t[2], t[3])
if not mod_tables:
    sys.exit("no text tables (.u16) in %s" % mod_path)
print("mod: %d text tables" % len(mod_tables), flush=True)

# Which language a game table's text is in
STOP = {
    "en": (" the ", " and ", " of ", " to ", " you ", " is "),
    "fr": (" le ", " la ", " les ", " de ", " et ", " vous "),
    "de": (" der ", " die ", " und ", " das ", " ist ", " nicht "),
    "it": (" il ", " di ", " che ", " per ", " non ", " una "),
    "es": (" el ", " los ", " que ", " para ", " por ", " una "),
}


def language(text):
    kana = sum(1 for c in text if "぀" <= c <= "ヿ")
    hangul = sum(1 for c in text if "가" <= c <= "힯")
    han = sum(1 for c in text if "一" <= c <= "鿿")
    if hangul > 20:
        return "ko"
    if kana > 20:
        return "ja"
    if han > 20:
        return "zh"
    low = " " + " ".join(text.lower().split()) + " "
    scores = {k: sum(low.count(w) for w in words) for k, words in STOP.items()}
    best = max(scores, key=scores.get)
    return best if scores[best] else "?"


# The game's tables, newest archive first (an entry in archive_patch10 is the one the game uses)
names = [f[:-4] for f in os.listdir(packs) if f.endswith(".pkh")]
order = sorted((a for a in names if a.startswith("archive_patch")), reverse=True) + \
        sorted(a for a in names if not a.startswith("archive_patch"))
game = []  # (hash, ids, language, (archive, offset, size, compressed size))
seen = set()
for name in order:
    h = open(os.path.join(packs, name + ".pkh"), "rb").read()
    count = struct.unpack_from(">I", h, 4)[0]
    with open(os.path.join(packs, name + ".pk"), "rb") as f:
        for i in range(count):
            hsh, _, off, size, csize = struct.unpack_from(">IIQII", h, 8 + i * 24)
            if i % 5000 == 0:
                print("%s %d/%d" % (name, i, count), flush=True)
            if hsh in seen or size > 32 << 20:
                continue
            packed = csize != 0 and csize != size
            f.seek(off)
            head = f.read(min(csize or size, 512))
            try:
                first = zlib.decompressobj().decompress(head, 16) if packed else head[:16]
            except zlib.error:
                continue
            if first[:2] not in (b"\xff\xfe", b"\xfe\xff"):
                continue
            f.seek(off)
            raw = f.read(csize if packed else size)
            try:
                data = zlib.decompress(raw) if packed else raw
            except zlib.error:
                continue
            t = parse(data)
            if not t:
                continue
            seen.add(hsh)
            rows = rows_by_id(t[2], t[3])
            text = " ".join(v.get("Text", "") for v in rows.values())
            game.append((hsh, set(rows), language(text), (name, off, size, csize if packed else 0)))
print("game: %d text tables" % len(game), flush=True)

# Each mod table -> the game's table of that language with the most TextIds in common
by_id = collections.defaultdict(list)
for k, g in enumerate(game):
    for tid in g[1]:
        by_id[tid].append(k)
report = []
done = 0
replaced_rows = 0
# First the best game table for every mod table; two mod files on one table (a trial version's text, say): the one
# with more TextIds in common gets it
choice = {}
for mname in sorted(mod_tables):
    mrows = mod_tables[mname]
    common = collections.Counter()
    for tid in mrows:
        for k in by_id.get(tid, ()):
            common[k] += 1
    best = None
    for k, n in common.most_common():
        if game[k][2] == lang and (best is None or n > best[1]):
            best = (k, n)
    if not best or best[1] < max(1, len(mrows) // 4):
        report.append("%s: no %s table with its TextIds in the game" % (mname, lang))
        continue
    other = choice.get(best[0])
    if other and other[1] >= best[1]:
        report.append("%s: same table as %s, which has more rows in it: left out" % (mname, other[0]))
        continue
    if other:
        report.append("%s: same table as %s, which has fewer rows in it: left out" % (other[0], mname))
    choice[best[0]] = (mname, best[1])
with zipfile.ZipFile(out + ".tmp", "w", zipfile.ZIP_DEFLATED) as z:
    for k, (mname, n_common) in sorted(choice.items(), key=lambda kv: kv[1][0]):
        mrows = mod_tables[mname]
        best = (k, n_common)
        hsh, ids, _, (arch, off, size, csize) = game[k]
        with open(os.path.join(packs, arch + ".pk"), "rb") as f:
            f.seek(off)
            raw = f.read(csize or size)
        data = zlib.decompress(raw) if csize else raw
        bom, enc, header, lines = parse(data)
        cols = {h: i for i, h in enumerate(header) if h in COLUMNS}
        n_rows = 0
        for j in range(1, len(lines)):
            line = lines[j]
            end = "\r" if line.endswith("\r") else ""
            cells = line[: len(line) - len(end)].split("\t")
            new = mrows.get(cells[0]) if cells and cells[0] else None
            if not new:
                continue
            changed = False
            for h, i in cols.items():
                if h in new and i < len(cells) and new[h] and cells[i] != new[h]:
                    cells[i] = new[h]
                    changed = True
            if changed:
                lines[j] = "\t".join(cells) + end
                n_rows += 1
        z.writestr("romfs/resource/pkhash/%08x.u16" % hsh, bom + "\n".join(lines).encode(enc))
        done += 1
        replaced_rows += n_rows
        report.append("%s -> %s %08x: %d of %d rows (%d ids in common)" % (mname, arch, hsh, n_rows, len(ids), best[1]))
    z.writestr("textmod.txt", "\n".join(report) + "\n")
os.replace(out + ".tmp", out)
langs = collections.Counter(g[2] for g in game)
print("game tables by language: " + ", ".join("%s %d" % kv for kv in langs.most_common()))
print("mod tables matched: %d of %d, %d rows replaced" % (done, len(mod_tables), replaced_rows))
print("Mod: %s\nImport it in the port (Settings -> Mods -> Import; remove the old one), Game language: %s." % (
    out, {"en": "English", "fr": "French", "de": "German", "it": "Italian", "es": "Spanish", "ja": "Japanese",
          "ko": "Korean", "zh": "Traditional Chinese"}.get(lang, lang)))
