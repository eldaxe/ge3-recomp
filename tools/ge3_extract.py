# GOD EATER 3: pull files out of the game's PK archives by what's inside them (the .pkh index has only hashes, no
# names). Models (.mdl) and shaders (.csp) are "KPKy" files, textures (.mntx, .bntx) are "BNTX" files; both carry their
# own name inside, so a file is picked when the text you give is in it.
#
#   python ge3_extract.py <romfs>/resource/target/nx/pack/mount/retail <out folder> [text ...]
#
# Default texts: FE0011 (the Fenrir Battle Bodysuit: P_T_FE0011.mdl and its P_B_FE0011_* textures). Writes
# <out>/ge3-extract.zip with every match (named archive_hash_magic.ext) and list.txt saying which text each one has.
import os, struct, sys, zlib, zipfile

root, out = sys.argv[1], sys.argv[2]
texts = [t.encode() for t in (sys.argv[3:] or ['FE0011'])]
magics = {b'KPKy': 'kpky', b'BNTX': 'bntx'}
os.makedirs(out, exist_ok=True)
z = zipfile.ZipFile(os.path.join(out, 'ge3-extract.zip'), 'w', zipfile.ZIP_DEFLATED)
lines = []
total = 0
for name in ('archive_patch10', 'archive00', 'archive01'):
    pkh = os.path.join(root, name + '.pkh')
    if not os.path.isfile(pkh):
        print('no', pkh)
        continue
    h = open(pkh, 'rb').read()
    n = struct.unpack_from('>I', h, 4)[0]
    f = open(os.path.join(root, name + '.pk'), 'rb')
    found = 0
    for i in range(n):
        hsh, _, off, size, csize = struct.unpack_from('>IIQII', h, 8 + i * 24)
        if i % 2000 == 0:
            print('%s %d/%d, %d found' % (name, i, n, found), flush=True)
        if size > 64 << 20:
            continue
        f.seek(off)
        packed = csize != 0 and csize != size
        head = f.read(min(csize or size, 256))
        try:
            first = zlib.decompressobj().decompress(head, 8) if packed else head[:8]
        except zlib.error:
            continue
        kind = magics.get(first[:4])
        if not kind:
            continue
        f.seek(off)
        raw = f.read(csize if packed else size)
        try:
            data = zlib.decompress(raw) if packed else raw
        except zlib.error:
            continue
        hit = [t.decode() for t in texts if t in data]
        if not hit:
            continue
        entry = '%s_%08x_%s.bin' % (name, hsh, kind)
        z.writestr(entry, data)
        # the names inside: the first few strings that have a text in them
        names = set()
        for t in texts:
            at = data.find(t)
            while at >= 0 and len(names) < 6:
                a = at
                while a > 0 and 32 <= data[a - 1] < 127: a -= 1
                b = at
                while b < len(data) and 32 <= data[b] < 127: b += 1
                names.add(data[a:b].decode('ascii', 'replace'))
                at = data.find(t, b)
        lines.append('%s  %d bytes  %s' % (entry, len(data), ', '.join(sorted(names))))
        found += 1
        total += 1
    print('%s: %d found' % (name, found), flush=True)
z.writestr('list.txt', '\n'.join(lines) + '\n')
z.close()
print('done: %d files in %s' % (total, os.path.join(out, 'ge3-extract.zip')))
