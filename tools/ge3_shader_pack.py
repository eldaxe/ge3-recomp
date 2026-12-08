#!/usr/bin/env python3
"""Makes a shader pack for the God Eater 3 port from the game's own files (as tools/rise_shader_pack.py does for Rise).

The runtime already adds every compute shader the game uses to <data>/ge3_shaders.pack as it plays, and the settings
export and import that pack: this tool is for a pack with all of them before they're first used, made from a dump of
the game (its romfs folder).

  python ge3_shader_pack.py ROMFS_FOLDER [--out FOLDER] [--compute-only] [--find PRINT ...] [--samples N]

The game's files are MT Framework archives (.arc: "ARC\\0", zlib-packed entries) and loose files; both are read. A
shader is found by its content: every NVN program has a control section that starts with 0x98761234, and its code starts
with 0x12345678 (graphics) or 0x12345679 (compute) or, for some compute shaders, nothing. The control section says the
stage at +0x714 (5 is compute) and where the code's constants start and end (+0x700, +0x704); a shader's print in the
runtime's log is FNV-1a over its code up to the start of its constants (for a vertex shader in two programs, up to
+0x704), so --find checks a pack against a log.

Programs may sit 2-byte aligned (they do in MH Stories 2's package). Two layouts are recognised: a control section right after its two sizes (0x880 and the code's, then the code: Rise's
SDF files) and, otherwise, the code that comes next after (or, if none, right before) the control section in the same
file. The report, ge3_shader_pack.txt, says how many of each it found: send it back if the pack comes out empty.
The pack, ge3_shaders.pack, has every shader once (MH Stories 2's are all in nativeNXx64/sa/NX_64/root.arc's shader
package: ~20 000 vertex and pixel shaders, no compute; ~150 MB). Import it from Settings →
Performance → Shader pack, or copy it to the port's data folder (where ge3.ini is).
"""

import argparse
import bisect
import collections
import os
import struct
import sys
import time
import zlib

CONTROL_MAGIC = struct.pack("<I", 0x98761234)
CODE_MAGICS = (struct.pack("<I", 0x12345678), struct.pack("<I", 0x12345679))
CONTROL_SIZE = 0x880
STAGES = {0: "vertex", 1: "pixel", 2: "tess control", 3: "tess eval", 4: "geometry", 5: "compute"}
PACK_MAGIC = b"RSPK"
PACK_VERSION = 1
HEADER_SIZE = 0x30  # NVN's header before a graphics shader's SPH


def u32(b, at):
    return struct.unpack_from("<I", b, at)[0]


def vertex_b_offset(control):
    stage, first, second, second_size, total = (u32(control, 0x714), u32(control, 0x748), u32(control, 0x754),
                                                u32(control, 0x758), u32(control, 0x704))
    dual = stage == 0 and first == HEADER_SIZE and second > first and second_size and \
        second + second_size <= total and total <= 0x100000
    return second if dual else 0


def code_length(control):
    if vertex_b_offset(control):
        return u32(control, 0x704)
    begin = u32(control, 0x700)
    return begin if begin <= 0x100000 else 0


def print_of(control, code):
    n = code_length(control)
    if not n or n > len(code):
        return 0
    h = 0xcbf29ce484222325
    for b in code[:n]:
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def code_size(control):
    """The code and its constants (what the runtime keeps): up to the end of both"""
    return max(u32(control, 0x700), u32(control, 0x704))


# --- MT Framework archives ---
def arc_entries(data):
    """(name, payload) of each entry of an "ARC\\0" archive; [] if it isn't one this reads. MH Stories 2's are version 7
    (as Fexty's mhst2-arc-tool reads them): after the 8-byte header, per entry a 128-byte name, the type hash, the packed
    size, the size (24 bits, flags in the top 8) and the offset (0x90 bytes); older MT games have 64-byte names (0x50)."""
    if data[:4] != b"ARC\0" or len(data) < 12:
        return []
    count = struct.unpack_from("<H", data, 6)[0]
    for table, name_size in ((8, 128), (8, 64), (12, 64)):
        entry_size = name_size + 16
        out, ok = [], True
        for k in range(count):
            at = table + entry_size * k
            if at + entry_size > len(data):
                ok = False
                break
            name = data[at:at + name_size].split(b"\0")[0].decode("latin-1", "replace")
            packed, size, offset = struct.unpack_from("<III", data, at + name_size + 4)
            size &= 0xFFFFFF if name_size == 128 else 0x1FFFFFFF  # (the top bits are flags)
            if not name or offset + packed > len(data) or packed == 0 and size:
                ok = False
                break
            raw = data[offset:offset + packed]
            payload = None
            if packed == size and raw[:1] != b"\x78":  # (stored; a size over 24 bits can't say, zlib's header can)
                payload = raw
            else:
                for wbits in (15, -15):
                    try:
                        payload = zlib.decompress(raw, wbits)
                        break
                    except zlib.error:
                        continue
            out.append((name, payload))
        if ok:
            return out
    return []


# --- Programs in a blob ---
def found(data, needle):
    """Every place needle is (MH Stories 2's shader package keeps its programs 2-byte aligned, not 4)"""
    at = data.find(needle)
    while at >= 0:
        yield at
        at = data.find(needle, at + 1)


def programs(data, counts):
    """(stage, control, code) of each program in a blob"""
    controls = list(found(data, CONTROL_MAGIC))
    if not controls:
        return
    codes = sorted(at for m in CODE_MAGICS for at in found(data, m))
    used = set()
    for at in controls:
        if at + CONTROL_SIZE > len(data):
            continue
        control = data[at:at + CONTROL_SIZE]
        stage, size = u32(control, 0x714), code_size(control)
        if stage > 5 or not size or size > 0x110000:
            counts["bad control"] += 1
            continue
        # Rise's layout: the sizes, the control section, the code
        if at >= 8 and u32(data, at - 8) == CONTROL_SIZE:
            code_at = at + CONTROL_SIZE
            if code_at + u32(data, at - 4) <= len(data):
                counts["sizes before"] += 1
                yield stage, control, data[code_at:code_at + size]
                continue
        # Otherwise the next code after it not taken yet, or the last one before it
        pick = None
        k = bisect.bisect_right(codes, at)
        while k < len(codes) and (codes[k] in used or codes[k] + size > len(data)):
            k += 1
        if k < len(codes):
            pick = codes[k]
        else:
            k = bisect.bisect_left(codes, at) - 1
            while k >= 0 and (codes[k] in used or codes[k] + size > at):
                k -= 1
            if k >= 0:
                pick = codes[k]
        if pick is None and stage == 5 and at + CONTROL_SIZE + size <= len(data):
            counts["compute without magic, right after"] += 1
            yield stage, control, data[at + CONTROL_SIZE:at + CONTROL_SIZE + size]
            continue
        if pick is None:
            counts["no code found"] += 1
            continue
        used.add(pick)
        counts["code after" if pick > at else "code before"] += 1
        yield stage, control, data[pick:pick + size]


def blobs(romfs, counts):
    """(where, bytes) of every file and every archive entry under romfs"""
    for root, _, names in os.walk(romfs):
        for n in sorted(names):
            path = os.path.join(root, n)
            try:
                with open(path, "rb") as f:
                    data = f.read()
            except OSError:
                continue
            counts["files"] += 1
            if data[:4] == b"ARCC":
                counts["encrypted archives (ARCC, not read)"] += 1
                continue
            entries = arc_entries(data)
            if entries:
                counts["archives"] += 1
                for name, payload in entries:
                    if payload is None:
                        counts["archive entries not unpacked"] += 1
                        continue
                    yield f"{os.path.relpath(path, romfs)}:{name}", payload
            else:
                yield os.path.relpath(path, romfs), data


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("romfs")
    ap.add_argument("--out", default=".")
    ap.add_argument("--compute-only", action="store_true", help="only the compute shaders (MH Stories 2 has none)")
    ap.add_argument("--find", nargs="*", default=[])
    ap.add_argument("--samples", type=int, default=5, help="list the N files with the most shaders")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    lines, counts, start = [], collections.Counter(), time.time()

    def say(text=""):
        print(text)
        lines.append(text)

    seen = {}  # print -> (stage, control, code)
    per_stage, per_file = collections.Counter(), collections.Counter()
    for n, (where, data) in enumerate(blobs(args.romfs, counts), 1):
        if CONTROL_MAGIC not in data:
            continue
        for stage, control, code in programs(data, counts):
            per_stage[stage] += 1
            per_file[where] += 1
            p = print_of(control, code)
            if p and p not in seen:
                seen[p] = (stage, control, code)
        if n % 2000 == 0:
            print(f"  {n} files, {len(seen)} shaders, {time.time() - start:.0f} s", file=sys.stderr)

    say(f"{counts['files']} files ({counts['archives']} archives), {sum(per_stage.values())} programs, "
        f"{len(seen)} different shaders")
    for k in sorted(counts):
        if k not in ("files", "archives"):
            say(f"  {k}: {counts[k]}")
    unique = collections.Counter(s for s, _, _ in seen.values())
    for stage in sorted(per_stage):
        size = sum(len(c) for s, _, c in seen.values() if s == stage)
        say(f"  {STAGES.get(stage, stage):<12} {per_stage[stage]:7} programs, {unique[stage]:6} different, "
            f"{size / 2**20:7.1f} MB of code")
    say("Files with the most programs:")
    for where, k in per_file.most_common(args.samples):
        say(f"  {k:6}  {where}")
    for text in args.find:
        p = int(text, 16)
        say(f"{p:016x}: {STAGES.get(seen[p][0], seen[p][0]) + ' shader' if p in seen else 'not found'}")

    wanted = [(p, v) for p, v in seen.items() if not args.compute_only or v[0] == 5]
    pack = os.path.join(args.out, "ge3_shaders.pack")
    with open(pack, "wb") as f:
        f.write(PACK_MAGIC + struct.pack("<II", PACK_VERSION, len(wanted)))
        for p, (stage, control, code) in wanted:
            f.write(struct.pack("<QII", p, stage, len(code)) + control + code)
    say(f"{pack}: {len(wanted)} shaders, {os.path.getsize(pack) / 2**20:.1f} MB")
    with open(os.path.join(args.out, "ge3_shader_pack.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print(f"({time.time() - start:.0f} s)")


if __name__ == "__main__":
    main()
