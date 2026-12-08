#!/usr/bin/env python3
"""Where are MH Stories 2's shaders? A report for writing tools/ge3_shader_pack.py's reader.

  python ge3_shader_scan.py ROMFS_FOLDER [--out FOLDER]

Goes through every file and every archive entry and writes ge3_shader_scan.txt (send it back):
 - the MT archive entry types (by their type hash) with counts and sizes, and the names with "shader", "mfx", "sdr",
   "nvn", "program" or "effect" in them;
 - where the NVN magics show up (control 0x98761234, code 0x12345678 / 0x12345679), with the bytes around them;
 - the first bytes of the biggest entries of each type, and which look packed again inside (zlib, zstd, LZ4 frames).
It also writes the entries named like shaders (the first 3 of each type, at most 8 MB each) to FOLDER/samples.
"""

import argparse
import collections
import os
import struct
import zlib

MAGICS = {struct.pack("<I", 0x98761234): "control", struct.pack("<I", 0x12345678): "graphics code",
          struct.pack("<I", 0x12345679): "compute code"}
WORDS = ("shader", "mfx", "sdr", "nvn", "program", "effect", "fx")


def arc_entries(data):
    """(version, entries) of an MT archive: MH Stories 2's version 7 has 128-byte names (0x90 per entry, the size in 24
    bits with flags above), older ones 64 (0x50)"""
    if data[:4] != b"ARC\0" or len(data) < 12:
        return None
    version, count = struct.unpack_from("<HH", data, 4)
    for table, name_size in ((8, 128), (8, 64), (12, 64)):
        entry_size = name_size + 16
        out, ok = [], True
        for k in range(count):
            at = table + entry_size * k
            if at + entry_size > len(data):
                ok = False
                break
            name = data[at:at + name_size].split(b"\0")[0].decode("latin-1", "replace")
            kind, packed, size, offset = struct.unpack_from("<IIII", data, at + name_size)
            if name_size == 128:
                flags, size = size >> 24, size & 0xFFFFFF
            else:
                flags, size = size >> 29, size & 0x1FFFFFFF
            if not name or offset + packed > len(data) or packed == 0 and size:
                ok = False
                break
            raw = data[offset:offset + packed]
            payload, how = None, "?"
            if packed == size:
                payload, how = raw, "stored"
            else:
                for wbits in (15, -15):
                    try:
                        payload, how = zlib.decompress(raw, wbits), "zlib" if wbits > 0 else "deflate"
                        break
                    except zlib.error:
                        continue
            out.append((name, kind, flags, size, how, payload, raw[:16]))
        if ok:
            return version, out
    return version, []


# MT resource types by name (their hash is the jamcrc of the class name, in 31 bits)
TYPE_NAMES = {}
for _n in ("rShader2", "rShaderPackage", "rShaderCache", "rTexture", "rModel", "rMaterial", "rEffectList", "rScheduler",
           "rMotionList", "rCollision", "rGUI", "rArchive", "rEffectAnim", "rSoundBank", "rShader2Material",
           "rMaterialList", "rShaderInfo", "rNvnShader", "rShaderBinary"):
    _h = zlib.crc32(_n.encode()) ^ 0xFFFFFFFF
    TYPE_NAMES[f"{_h & 0x7FFFFFFF:08x}"] = _n
    TYPE_NAMES[f"{_h:08x}"] = _n


def inner_packing(b):
    head = b[:4]
    if head[:2] in (b"\x78\x01", b"\x78\x5e", b"\x78\x9c", b"\x78\xda"):
        return "zlib"
    if head == b"\x28\xb5\x2f\xfd":
        return "zstd"
    if head == b"\x04\x22\x4d\x18":
        return "lz4 frame"
    return ""


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("romfs")
    ap.add_argument("--out", default=".")
    args = ap.parse_args()
    samples = os.path.join(args.out, "samples")
    os.makedirs(samples, exist_ok=True)
    lines = []

    def say(t=""):
        print(t)
        lines.append(t)

    types = collections.defaultdict(lambda: [0, 0, collections.Counter(), []])  # count, bytes, packing, (size, where, head)
    exts = collections.defaultdict(lambda: [0, 0])
    versions, hits, named, saved = collections.Counter(), [], [], collections.Counter()
    for root, _, names in os.walk(args.romfs):
        for n in sorted(names):
            path = os.path.join(root, n)
            rel = os.path.relpath(path, args.romfs)
            try:
                with open(path, "rb") as f:
                    data = f.read()
            except OSError:
                continue
            ext = os.path.splitext(n)[1].lower() or "(none)"
            exts[ext][0] += 1
            exts[ext][1] += len(data)
            parsed = arc_entries(data)
            blobs = []
            if parsed is None:
                blobs.append((rel, "file " + ext, data))
                if ext in (".mfx", ".spkg", ".sch", ".sdl"):
                    named.append(f"loose {len(data):9} {rel}  {data[:32].hex(' ', 4)}")
            else:
                version, entries = parsed
                versions[version] += 1
                if not entries:
                    say(f"archive not read: {rel} (version {version})")
                for name, kind, flags, size, how, payload, head in entries:
                    key = f"{kind:08x}"
                    t = types[key]
                    t[0] += 1
                    t[1] += size
                    t[2][how] += 1
                    t[3].append((size, f"{rel}:{name}", (payload or head)[:32]))
                    if any(w in name.lower() for w in WORDS):
                        named.append(f"{key} {size:9} {how:8} {rel}:{name}")
                        if payload is not None and saved[key] < 3 and size <= 8 << 20:
                            saved[key] += 1
                            safe = "".join(c if c.isalnum() else "_" for c in f"{rel}_{name}")[-120:]
                            with open(os.path.join(samples, f"{key}_{safe}.bin"), "wb") as o:
                                o.write(payload)
                    if payload is not None:
                        blobs.append((f"{rel}:{name}", key, payload))
            for where, kind, b in blobs:
                for m, what in MAGICS.items():
                    at = b.find(m)
                    k = 0
                    while at >= 0 and k < 3:
                        hits.append((what, where, kind, at, b[max(0, at - 16):at + 32]))
                        k += 1
                        at = b.find(m, at + 1)
    say(f"archive versions: {dict(versions)}")
    say("Loose files by extension (count, MB):")
    for ext, (c, s) in sorted(exts.items(), key=lambda kv: -kv[1][1])[:30]:
        say(f"  {ext:<12} {c:6} {s / 2**20:9.1f}")
    say("Archive entry types (type hash, count, MB, how packed; the 3 biggest with their first 32 bytes):")
    for key, (c, s, how, biggest) in sorted(types.items(), key=lambda kv: -kv[1][1])[:60]:
        say(f"  {key} {TYPE_NAMES.get(key, ''):<16} {c:6} {s / 2**20:9.1f}  {dict(how)}")
        for size, where, head in sorted(biggest, reverse=True)[:3]:
            inner = inner_packing(head)
            say(f"      {size:9} {where[-90:]}  {head.hex(' ', 4)}{'  (' + inner + ' inside)' if inner else ''}")
    say(f"Entries named like shaders ({len(named)}):")
    for line in named[:200]:
        say("  " + line)
    say(f"NVN magics ({len(hits)} shown, at most 3 per blob):")
    for what, where, kind, at, around in hits[:200]:
        say(f"  {what:13} {kind} +0x{at:x} {where[-90:]}")
        say(f"      {around.hex(' ', 4)}")
    with open(os.path.join(args.out, "ge3_shader_scan.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print(f"report: {os.path.join(args.out, 'ge3_shader_scan.txt')}")


if __name__ == "__main__":
    main()
