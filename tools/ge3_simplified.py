# GOD EATER 3: a Simplified Chinese text mod made from the game's own Traditional Chinese text.
#
# The game's text is in its PK archives (resource/target/nx/pack/mount/retail/*.pk), where the .pkh index holds only a
# hash of each file's path, not its name. So the text is found by what's in it: UTF-16 tables whose first row is
# TextId, TextType, Text, ... Those whose Text column is Traditional Chinese (Han characters, no kana, more traditional
# than simplified forms) have their Text and SubTitles columns turned into Simplified Chinese with OpenCC (Taiwan
# standard and its phrases to Simplified: tw2s), and are written to a mod zip as romfs/resource/pkhash/<hash>.u16:
# the port takes such a file over the archive entry with that hash (runtime/src/nnsdk/fs.cpp). Other columns (IDs,
# file names, the developers' Japanese notes) stay as they are.
#
# The game draws text with FreeType from TrueType/OpenType fonts in the same archives, and its Chinese fonts have no
# Simplified-only characters (们, 这, 说...: blanks). Every Traditional Chinese font in the archives (Traditional
# forms and bopomofo; a .ttc keeps all its faces, since the game asks for a face by its index) gets the
# characters the converted text uses that it lacks, drawn from a Simplified Chinese font (the one given with --font,
# else the phone's own Noto Sans CJK SC, /system/fonts) and scaled to its size; everything already in it (its own
# glyphs, the button icons in its private-use area, its layout tables) stays. Written under the font's own hash.
#
# Import the zip in the port (Settings -> Mods -> Import) and set Game language to Traditional Chinese.
#
#   pip install opencc-python-reimplemented fonttools
#   python ge3_simplified.py "<the game's romfs folder>" [out.zip] [--font <a Simplified Chinese .ttf/.otf/.ttc>]...
#
# --font can be given several times (Light, Regular, Medium, Bold...): each game font draws from the one nearest its
# own weight (from its name, else its OS/2 weight class). --fallback (also several times) gives the fonts for the
# characters the --font ones lack (a GB2312 font has some 7,700 characters; the text may use a few more).
import collections
import os
import struct
import sys
import zipfile
import zlib

try:
    from opencc import OpenCC
except ImportError:
    sys.exit("OpenCC is missing: run  pip install opencc-python-reimplemented  first")

args = sys.argv[1:]
font_args = []  # --font, any number of times: the Simplified Chinese fonts to draw from (matched by weight)
fallback_args = []  # --fallback: for the characters those don't have (matched by weight too)
for flag, into in (("--font", font_args), ("--fallback", fallback_args)):
    while flag in args:
        k = args.index(flag)
        if k + 1 < len(args):
            into.append(args[k + 1])
        del args[k:k + 2]
romfs = args[0] if len(args) > 0 else "."
out = args[1] if len(args) > 1 else "/storage/emulated/0/Download/GE3_SimplifiedChinese.zip"
try:
    import io
    from fontTools.ttLib import TTFont, TTCollection
except ImportError:
    sys.exit("fontTools is missing: run  pip install fonttools  first")
packs = os.path.join(romfs, "resource", "target", "nx", "pack", "mount", "retail")
if not os.path.isdir(packs):
    sys.exit("no %s: give the romfs folder (the one with resource/ in it)" % packs)

try:
    cc = OpenCC("tw2s")
except Exception:
    cc = OpenCC("t2s")

COLUMNS = ("Text", "SubTitles")
# Common characters whose forms differ: which set a text uses
TRAD = set("們這個說會為時來對國過還後學點東車開關見長門問間題發現經區電話記讓應該")
SIMP = set("们这个说会为时来对国过还后学点东车开关见长门问间题发现经区电话记让应该")
SIMP -= TRAD


def kind(text):
    kana = sum(1 for c in text if "぀" <= c <= "ヿ")
    hangul = sum(1 for c in text if "가" <= c <= "힯")
    han = sum(1 for c in text if "一" <= c <= "鿿")
    if han < 20:
        return "latin" if not (kana or hangul) else ("ja" if kana else "ko")
    if kana > han // 20:
        return "ja"
    if hangul > han:
        return "ko"
    t = sum(1 for c in text if c in TRAD)
    s = sum(1 for c in text if c in SIMP)
    return "zh-Hant" if t >= s else "zh-Hans"


def table(data):
    bom = data[:2]
    enc = "utf-16-le" if bom == b"\xff\xfe" else "utf-16-be" if bom == b"\xfe\xff" else None
    if not enc:
        return None
    head = data[2:200].decode(enc, errors="ignore")
    if not head.startswith("TextId\t"):
        return None
    return bom, enc, data[2:].decode(enc, errors="replace")


def columns_text(text, cols):
    out = []
    for line in text.split("\n")[1:]:
        cells = line.rstrip("\r").split("\t")
        out.extend(cells[i] for i in cols if i < len(cells))
    return "".join(out)


used = set()  # every character of the converted text: the fonts must have them


def convert(bom, enc, text):
    lines = text.split("\n")
    header = lines[0].rstrip("\r").split("\t")
    cols = [i for i, h in enumerate(header) if h in COLUMNS]
    changed = 0
    for n in range(1, len(lines)):
        line = lines[n]
        end = "\r" if line.endswith("\r") else ""
        cells = line[: len(line) - len(end)].split("\t")
        for i in cols:
            if i < len(cells) and cells[i]:
                new = cc.convert(cells[i])
                used.update(new)
                if new != cells[i]:
                    cells[i] = new
                    changed += 1
        lines[n] = "\t".join(cells) + end
    return bom + "\n".join(lines).encode(enc), changed


FONT_MAGICS = (b"\x00\x01\x00\x00", b"OTTO", b"true", b"ttcf")


def font_info(data):
    # (family name, has Traditional forms, has Simplified forms, private-use glyphs) or None
    try:
        f = TTFont(io.BytesIO(data), fontNumber=0, lazy=True)
        cmap = f.getBestCmap() or {}
        name = f["name"].getDebugName(4) or f["name"].getDebugName(1) or "?"
    except Exception:
        return None
    trad = sum(1 for c in TRAD if ord(c) in cmap)
    simp = sum(1 for c in SIMP if ord(c) in cmap)
    pua = sum(1 for u in cmap if 0xE000 <= u <= 0xF8FF)
    bopomofo = sum(1 for u in cmap if 0x3105 <= u <= 0x312F)
    return name, trad, simp, pua, bopomofo


def weight_of(face):
    # a face's weight: from its name (Light, Medium, Bold, W2..W9), else its OS/2 weight class
    # (the full, family, typographic and PostScript names: the subfamily is "Regular" in fonts named by weight)
    name = " ".join(filter(None, (face["name"].getDebugName(k) for k in (4, 1, 17, 6)))).lower()
    import re
    m = re.search(r"w([1-9])(?![0-9])", name.replace(" ", ""))
    if m:  # DynaFont and others: W3, W5, W7
        return int(m.group(1)) * 100
    for words, w in ((("thin", "hairline"), 100), (("extralight", "ultralight"), 200), (("light",), 300),
                     (("medium",), 500), (("semibold", "demibold"), 600), (("extrabold", "ultrabold"), 800),
                     (("heavy", "black"), 900), (("bold",), 700), (("regular", "normal", "book"), 400)):
        if any(x in name for x in words):
            return w
    return face["OS/2"].usWeightClass if "OS/2" in face else 400


def simplified_fonts(given):
    # the Simplified Chinese faces to draw from: [(TTFont, where it came from, weight)]
    paths = list(given)
    if not paths:
        for d in ("/system/fonts", "/product/fonts", "/system/product/fonts"):
            if os.path.isdir(d):
                for f in sorted(os.listdir(d)):
                    low = f.lower()
                    if ("cjk" in low or "sc" in low or "hans" in low or "chs" in low) and low.endswith((".ttc", ".otf", ".ttf")):
                        if "bold" not in low and "medium" not in low and "light" not in low and "thin" not in low:
                            paths.append(os.path.join(d, f))
    found = []
    for path in paths:
        if not path or not os.path.isfile(path):
            print("no font at %s" % path)
            continue
        try:
            ttc = open(path, "rb").read(4) == b"ttcf"
            faces = TTCollection(path, lazy=True).fonts if ttc else [TTFont(path, lazy=True)]
        except Exception:
            continue
        best = None
        for k, face in enumerate(faces):
            try:
                cmap = face.getBestCmap() or {}
            except Exception:  # a font with a broken character table (some Big5 builds): not usable
                continue
            simp = sum(1 for c in SIMP if ord(c) in cmap)
            name = (face["name"].getDebugName(4) or "") + " " + (face["name"].getDebugName(1) or "")
            score = simp * 10 + (5 if " SC" in name or "Hans" in name or "SC " in name else 0) - (3 if "Mono" in name else 0)
            if simp >= len(SIMP) * 0.9 and (best is None or score > best[0]):
                best = (score, k, name.strip())
        if best is None:
            print("%s has no Simplified Chinese: left out" % path)
            continue
        face = TTCollection(path).fonts[best[1]] if ttc else TTFont(path)
        found.append((face, "%s (%s)" % (os.path.basename(path), best[2]), weight_of(face)))
        if not given:
            break  # the phone's own: one is enough
    return found


def add_glyphs(data, pick, chars):
    # data: a game font file (a .ttc with every face of it, as the game asks for a face by its index); adds the
    # characters each face lacks. Returns (new bytes, how many added) or (None, 0).
    if data[:4] == b"ttcf":
        coll = TTCollection(io.BytesIO(data))
        total = sum(add_to_face(face, pick(face), chars) for face in coll.fonts)
        if not total:
            return None, 0
        buf = io.BytesIO()
        coll.save(buf)
        return buf.getvalue(), total
    font = TTFont(io.BytesIO(data))
    n = add_to_face(font, pick(font), chars)
    if not n:
        return None, 0
    buf = io.BytesIO()
    font.save(buf)
    return buf.getvalue(), n


def add_to_face(font, sources, chars):
    # adds the characters a face lacks from source (outlines scaled to its em, TrueType quadratics for a glyf font, CFF
    # charstrings for a CFF one); returns how many
    from fontTools.pens.transformPen import TransformPen
    from fontTools.pens.boundsPen import BoundsPen
    cmap = font.getBestCmap() or {}
    if not isinstance(sources, (list, tuple)):
        sources = [sources]
    infos = []  # per source: (font, cmap, glyph set, hmtx, scale)
    for src in sources:
        infos.append((src, src.getBestCmap() or {}, src.getGlyphSet(), src["hmtx"],
                      font["head"].unitsPerEm / src["head"].unitsPerEm))

    def from_source(code):
        for info in infos:
            if code in info[1]:
                return info
        return None

    missing = sorted(c for c in chars if ord(c) not in cmap and ord(c) > 0x20 and from_source(ord(c)))
    if not missing:
        return 0
    order = list(font.getGlyphOrder())
    names = set(order)
    added = []
    cff = "CFF " in font and "glyf" not in font
    if cff:
        from fontTools.pens.t2CharStringPen import T2CharStringPen
        top = font["CFF "].cff.topDictIndex[0]
        cs = top.CharStrings
        fd = getattr(top, "FDArray", None)
        private = fd[0].Private if fd is not None else top.Private
        gsubrs = font["CFF "].cff.GlobalSubrs
    else:
        from fontTools.pens.ttGlyphPen import TTGlyphPen
        from fontTools.pens.cu2quPen import Cu2QuPen
        glyf = font["glyf"]
    next_cid = max([int(n[3:]) for n in names if n.startswith("cid") and n[3:].isdigit()] + [len(order)]) + 1
    for ch in missing:
        source, src_cmap, src_glyphs, src_hmtx, scale = from_source(ord(ch))
        src_name = src_cmap[ord(ch)]
        if cff and fd is not None:
            # a CID-keyed font: its glyphs are named by CID, so the new ones take the next free CIDs
            name = "cid%05d" % next_cid
            next_cid += 1
        else:
            name = "uni%04X" % ord(ch)
            k = 1
            while name in names:
                name = "uni%04X.%d" % (ord(ch), k)
                k += 1
        advance = round(src_hmtx[src_name][0] * scale)
        if cff:
            pen = T2CharStringPen(advance, None)
            src_glyphs[src_name].draw(TransformPen(pen, (scale, 0, 0, scale, 0, 0)))
            charstring = pen.getCharString(private=private, globalSubrs=gsubrs)
            cs.charStringsIndex.append(charstring)
            cs.charStrings[name] = len(cs.charStringsIndex) - 1
            if fd is not None:
                top.FDSelect.append(0)
        else:
            pen = TTGlyphPen(None)
            src_glyphs[src_name].draw(TransformPen(Cu2QuPen(pen, max_err=1.0, reverse_direction=True),
                                                   (scale, 0, 0, scale, 0, 0)))
            glyf[name] = pen.glyph()
        bounds = BoundsPen(None)
        src_glyphs[src_name].draw(TransformPen(bounds, (scale, 0, 0, scale, 0, 0)))
        lsb = round(bounds.bounds[0]) if bounds.bounds else 0
        font["hmtx"][name] = (advance, lsb)
        if "vmtx" in font and "vmtx" in source:
            vadv, tsb = source["vmtx"][src_name]
            font["vmtx"][name] = (round(vadv * scale), round(tsb * scale))
        elif "vmtx" in font:
            font["vmtx"][name] = (font["head"].unitsPerEm, 0)
        order.append(name)
        names.add(name)
        added.append((ord(ch), name))
    font.setGlyphOrder(order)
    if cff:
        top.charset = order
    for table in font["cmap"].tables:
        if table.isUnicode():
            for code, name in added:
                if table.format != 4 or code <= 0xFFFF:
                    table.cmap[code] = name
    for tag in ("hdmx", "LTSH", "VDMX"):  # per-glyph tables that would no longer match: rebuilt or not needed
        if tag in font:
            del font[tag]
    return len(added)


fonts = []  # (archive, hash, size, info, offset, compressed size)

# The newest archive first: an entry in archive_patch10 is the one the game uses
names = [f[:-4] for f in os.listdir(packs) if f.endswith(".pkh")]
order = sorted((a for a in names if a.startswith("archive_patch")), reverse=True) + \
        sorted(a for a in names if not a.startswith("archive_patch"))
seen = set()
kinds = collections.Counter()
report = []
written = cells = 0
with zipfile.ZipFile(out + ".tmp", "w", zipfile.ZIP_DEFLATED) as z:
    for name in order:
        h = open(os.path.join(packs, name + ".pkh"), "rb").read()
        count = struct.unpack_from(">I", h, 4)[0]
        f = open(os.path.join(packs, name + ".pk"), "rb")
        tables = 0
        for i in range(count):
            hsh, _, off, size, csize = struct.unpack_from(">IIQII", h, 8 + i * 24)
            if i % 5000 == 0:
                print("%s %d/%d, %d text tables" % (name, i, count, tables), flush=True)
            if hsh in seen or size > 32 << 20:
                continue
            packed = csize != 0 and csize != size
            f.seek(off)
            head = f.read(min(csize or size, 512))
            try:
                first = zlib.decompressobj().decompress(head, 32) if packed else head[:32]
            except zlib.error:
                continue
            is_font = first[:4] in FONT_MAGICS
            if first[:2] not in (b"\xff\xfe", b"\xfe\xff") and not is_font:
                continue
            f.seek(off)
            raw = f.read(csize if packed else size)
            try:
                data = zlib.decompress(raw) if packed else raw
            except zlib.error:
                continue
            if is_font:
                info = font_info(data)
                if info:
                    seen.add(hsh)
                    fonts.append((name, hsh, len(data), info, off, csize if packed else 0))
                continue
            t = table(data)
            if not t:
                continue
            seen.add(hsh)
            tables += 1
            bom, enc, text = t
            header = text.split("\n", 1)[0].rstrip("\r").split("\t")
            cols = [k for k, c in enumerate(header) if c in COLUMNS]
            k = kind(columns_text(text, cols))
            kinds[k] += 1
            first_id = text.split("\n", 2)[1].split("\t", 1)[0] if text.count("\n") > 1 else ""
            report.append("%s %08x %-8s %7d bytes  first id %s" % (name, hsh, k, len(data), first_id))
            if k != "zh-Hant":
                continue
            new, n = convert(bom, enc, text)
            z.writestr("romfs/resource/pkhash/%08x.u16" % hsh, new)
            written += 1
            cells += n
        print("%s: %d text tables" % (name, tables), flush=True)
    # The fonts: those with Traditional Chinese forms get the characters of the converted text they lack
    font_lines = []
    # Only the Traditional Chinese fonts (Traditional forms and bopomofo: Japanese and Korean fonts have no bopomofo):
    # the converted text is drawn with those, and the others stay as they are
    targets = [x for x in fonts if x[3][1] >= len(TRAD) * 0.8 and x[3][4] >= 20]
    sources = simplified_fonts(font_args) if targets and written else []
    fallbacks = simplified_fonts(fallback_args) if sources and fallback_args else []
    source = sources[0][0] if sources else None
    used_sources = collections.Counter()

    def pick(face):
        # the source face nearest in weight, then the nearest fallback for what it lacks
        w = weight_of(face)
        chosen = []
        for group, label in ((sources, ""), (fallbacks, " (fallback)")):
            if group:
                best = min(group, key=lambda x: abs(x[2] - w))
                used_sources["%s for weight %d%s" % (best[1], w, label)] += 1
                chosen.append(best[0])
        return chosen

    merged = 0
    for arch, hsh, size, (fname, trad, simp, pua, bopo), off, csize in fonts:
        note = ""
        if source is not None and (arch, hsh, size, (fname, trad, simp, pua, bopo), off, csize) in targets:
            with open(os.path.join(packs, arch + ".pk"), "rb") as fh:
                fh.seek(off)
                raw = fh.read(csize or size)
            data = zlib.decompress(raw) if csize else raw
            print("font %s: adding characters..." % fname, flush=True)
            try:
                new, n = add_glyphs(data, pick, used)
            except Exception as e:
                new, n, note = None, 0, "  -> couldn't add characters (%s)" % e
            if new:
                z.writestr("romfs/resource/pkhash/%08x.ttf" % hsh, new)
                merged += 1
                note = "  -> %d characters added" % n
            elif not note:
                note = "  -> has every character"
        elif (arch, hsh, size, (fname, trad, simp, pua, bopo), off, csize) in targets:
            note = "  -> needs a Simplified Chinese font"
        font_lines.append("%s %08x %9d bytes  %-40s traditional %d/%d simplified %d/%d bopomofo %d private-use %d%s" % (
            arch, hsh, size, fname, trad, len(TRAD), simp, len(SIMP), bopo, pua, note))
    z.writestr("fonts.txt", "\n".join(font_lines) + "\n")
    z.writestr("text_tables.txt", "\n".join(report) + "\n")
os.replace(out + ".tmp", out)

print("Text tables by language: " + ", ".join("%s %d" % kv for kv in kinds.most_common()))
print("Traditional Chinese tables converted: %d (%d text cells changed)" % (written, cells))
print("Fonts in the archives: %d; Traditional Chinese ones: %d; given the missing characters: %d" % (len(fonts), len(targets), merged))
if source is not None:
    for k in sorted(used_sources):
        print("Characters drawn from: %s" % k)
elif targets and written:
    print("No Simplified Chinese font found on this phone: give one with --font <file> (e.g. NotoSansSC-Regular.otf)")
if written:
    print("Mod: %s\nImport it in the port (Settings -> Mods -> Import), then set Game language to Traditional Chinese."
          % out)
else:
    print("No Traditional Chinese text found: send %s (its text_tables.txt lists what was found)." % out)
