"""The exFAT stock oracle (job exfat_stock_oracle): what the player's own libufs writes, the reader reads.

For each firmware extract given (1.82 and 1.85: the extract's libufs.so, libc 2.20, ld and gconv modules,
run under qemu-arm with shim.c standing in for the RTSC driver) and each image:
  M1-M7  mkfs.exfat images of every allocation layout: 512 B, 4 KiB (default), 32 KiB, 1 MiB and 32 MiB
         clusters, --pack-bitmap, a 4 MiB alignment (a bitmap of several clusters, a heap behind a gap);
  M9     an MBR disk with the exFAT volume in partition 1 at LBA 2048;
stock libufs (libufs_exfat.c) makes a folder, writes files of 1 MiB, 3000 and 2000 bytes, replaces
ub820_menu.cfg as the store's tool does (W1 .new, R1 target -> .old, R2 .new -> target, unlink .old),
replaces rep.cfg by a rename over it, reads back and lists. Every native return code and every listed
name is asserted; fsck.exfat -n must call the image clean before and after. The reader
(exfat_oracle_reader.c over platform/store/volume.c) then locates the one exFAT volume at its LBA, opens it
pinned, finds every file by the fold and the exact lookup and reads it byte-exact, finds the replaced and
unlinked names absent, walks the folder to exactly the expected names, and reports the same digest as
before the mount although stock rewrote masked boot-sector bytes (asserted on at least one image).
  E10    the NoFatChain control: a 10000-byte NoFatChain file (crafted below from the exFAT specification
         into a mkfs image) that stock reads exactly and the reader reads without touching the FAT; stock
         then writes a file beside it.
Missing data is never a pass: a qemu run that stops, a line missing or extra, an unexpected code fail.

usage: exfat_stock_oracle.py --stock DIR --reader BIN --mkfs PATH --fsck PATH --work DIR FWDIR...
(FWDIR: an extract root holding rootfs/ and appfs/dtvrec/lib/; its name labels the output.)
"""
import argparse, glob, os, re, struct, subprocess, sys

# ---- sparse files -----------------------------------------------------------------------------------
CHUNK = 1 << 20
def sparse_copy(src, dst, src_off=0, length=None, dst_off=0, dst_size=None):
    """copies length bytes of src from src_off to dst at dst_off, writing only non-zero chunks"""
    total = os.path.getsize(src) - src_off if length is None else length
    with open(src, 'rb') as a, open(dst, 'r+b' if os.path.exists(dst) else 'wb') as b:
        a.seek(src_off)
        done = 0
        while done < total:
            c = a.read(min(CHUNK, total - done))
            if not c: raise SystemExit('short source %s' % src)
            if c.count(0) != len(c):
                b.seek(dst_off + done); b.write(c)
            done += len(c)
        b.truncate(dst_size if dst_size is not None else dst_off + total)

# ---- the NoFatChain control file (exFAT specification; independent of the reader) -------------------
def set_checksum(raw):
    s = 0
    for i, c in enumerate(raw):
        if i in (2, 3): continue
        s = ((((s & 1) << 15) | (s >> 1)) + c) & 0xffff
    return s
def pattern(n, seed):
    return bytes((k * 7 + seed) & 0xff for k in range(n))
def craft_nofat(path, name, size, seed):
    """a NoFatChain file of size pattern bytes in the root of the mkfs image at path (FAT entries left 0)"""
    with open(path, 'r+b') as f:
        def rd(off, n): f.seek(off); return f.read(n)
        b = rd(0, 512)
        fat_off, _, heap, clusters, root = struct.unpack_from('<IIIII', b, 80)
        bps, cl = 1 << b[108], 1 << (b[108] + b[109])
        coff = lambda c: heap * bps + (c - 2) * cl
        fat = lambda c: struct.unpack('<I', rd(fat_off * bps + 4 * c, 4))[0]
        chain, c = [], root
        while 2 <= c < 0xFFFFFFF7 and len(chain) < 4096: chain.append(c); c = fat(c)
        bm = None
        for c in chain:
            for i in range(0, cl, 32):
                e = rd(coff(c) + i, 32)
                if e[0] == 0x81: bm = struct.unpack_from('<I', e, 20)[0]
        if bm is None: raise SystemExit('no allocation bitmap in %s' % path)
        bit = lambda c: rd(coff(bm) + (c - 2) // 8, 1)[0] >> ((c - 2) % 8) & 1
        n = -(-size // cl)
        first = 64
        while any(bit(x) for x in range(first, first + n)): first += 1
        for x in range(first, first + n):
            o = coff(bm) + (x - 2) // 8; v = rd(o, 1)[0] | 1 << ((x - 2) % 8); f.seek(o); f.write(bytes([v]))
        f.seek(coff(first)); f.write(pattern(size, seed))
        u = name.encode('utf-16le')
        ents = [bytearray(32) for _ in range(2 + -(-len(u) // 30))]
        ents[0][0] = 0x85; ents[0][1] = len(ents) - 1; struct.pack_into('<H', ents[0], 4, 0x20)
        ents[1][0] = 0xC0; ents[1][1] = 0x03; ents[1][3] = len(u) // 2
        h = 0
        for x in name.upper().encode('utf-16le'): h = ((((h & 1) << 15) | (h >> 1)) + x) & 0xffff
        struct.pack_into('<HxxQ', ents[1], 4, h, size); struct.pack_into('<IQ', ents[1], 20, first, size)
        for i in range(2, len(ents)):
            ents[i][0] = 0xC1; p = u[(i - 2) * 30:(i - 1) * 30]; ents[i][2:2 + len(p)] = p
        struct.pack_into('<H', ents[0], 2, set_checksum(b''.join(ents)))
        slots = [coff(c) + i for c in chain for i in range(0, cl, 32)]
        k = next(j for j, o in enumerate(slots) if rd(o, 1)[0] == 0)
        if k + len(ents) >= len(slots): raise SystemExit('root full in %s' % path)
        for j, e in enumerate(ents): f.seek(slots[k + j]); f.write(e)

# ---- stock libufs under qemu-arm --------------------------------------------------------------------
LIBS = {'ld-linux-armhf.so.3': 'ld-*.so', 'libc.so.6': 'libc-*.so', 'libdl.so.2': 'libdl-*.so',
        'libpthread.so.0': 'libpthread-*.so', 'librt.so.1': 'librt-*.so', 'libm.so.6': 'libm-*.so'}
def sh(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, errors='replace', **kw)
def qroot(fw, work, stock):
    """the player's userland for qemu-arm -L: the extract's libc, ld, gconv and libraries, the driver, the shim"""
    q = os.path.join(work, 'qroot-' + os.path.basename(fw.rstrip('/')))
    for d in ('lib', 'usr/lib/gconv', 'usr/dtvrec/lib', 'dev/dtvrec/rtsc', 'mnt/usb', 'tmp'):
        os.makedirs(os.path.join(q, d), exist_ok=True)
    for pat, to in (('rootfs/lib/*.so*', 'lib'), ('rootfs/usr_root/lib/gconv/*', 'usr/lib/gconv'), ('appfs/dtvrec/lib/*.so', 'usr/dtvrec/lib')):
        files = glob.glob(os.path.join(fw, pat))
        if not files: raise SystemExit('%s: no %s' % (fw, pat))
        r = sh(['cp', '-f', *files, os.path.join(q, to)])
        if r.returncode: raise SystemExit(r.stderr)
    for link, pat in LIBS.items():
        m = sorted(glob.glob(os.path.join(q, 'lib', pat)))
        if len(m) != 1: raise SystemExit('%s: %s matches %s' % (fw, pat, m))
        dst = os.path.join(q, 'lib', link)
        if os.path.lexists(dst): os.unlink(dst)
        os.symlink(os.path.basename(m[0]), dst)
    crt = '/usr/arm-linux-gnueabihf/lib'
    cf = ['-O1', '-fno-stack-protector', '-U_FORTIFY_SOURCE', '-U_TIME_BITS', '-U_FILE_OFFSET_BITS', '-nostdlib']
    r = sh(['arm-linux-gnueabihf-gcc', *cf, '-o', os.path.join(q, 'libufs_exfat'), crt + '/crt1.o', crt + '/crti.o',
            os.path.join(stock, 'libufs_exfat.c'), os.path.join(q, 'lib/libc.so.6'), os.path.join(q, 'usr/dtvrec/lib/libufs.so'),
            crt + '/crtn.o', '-lgcc', '-Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3', '-Wl,--allow-shlib-undefined',
            '-Wl,-rpath-link=%s:%s' % (os.path.join(q, 'usr/dtvrec/lib'), os.path.join(q, 'lib'))])
    if r.returncode: raise SystemExit('driver build: ' + r.stdout + r.stderr)
    r = sh(['arm-linux-gnueabihf-gcc', *cf, '-shared', '-fPIC', '-o', os.path.join(q, 'lib/shim.so'), os.path.join(stock, 'shim.c'),
            os.path.join(q, 'lib/libdl.so.2'), os.path.join(q, 'lib/libc.so.6')])
    if r.returncode: raise SystemExit('shim build: ' + r.stdout + r.stderr)
    return q
def ipc_ids():
    """the SysV shared memory and semaphore ids of this namespace (DFAT keeps its state in them)"""
    out = set()
    for kind in ('-m', '-s'):
        for line in sh(['ipcs', kind]).stdout.splitlines():
            f = line.split()
            if len(f) > 2 and f[1].isdigit(): out.add((kind, f[1]))
    return out
def stock(q, img, steps):
    """runs the steps on a copy of img as /dev/dtvrec/rtsc/uma; the image after them replaces img.after.
    The SysV objects the run created are removed (each run mounts afresh)."""
    uma = os.path.join(q, 'dev/dtvrec/rtsc/uma')
    if os.path.exists(uma): os.unlink(uma)
    sparse_copy(img, uma)
    before = ipc_ids()
    env = dict(os.environ, QEMU_LD_PREFIX=q)
    r = sh(['qemu-arm', '-L', q, '-E', 'LD_LIBRARY_PATH=/usr/dtvrec/lib:/lib', '-E', 'LD_PRELOAD=/lib/shim.so',
            os.path.join(q, 'libufs_exfat'), *steps], env=env, timeout=300)
    for kind, i in ipc_ids() - before: sh(['ipcrm', kind, i])
    if os.path.exists(img + '.after'): os.unlink(img + '.after')
    sparse_copy(uma, img + '.after')
    os.unlink(uma)
    return r.returncode, r.stdout
KEYS = ('init ', 'mount ', 'mediainfo ', 'mkdir ', 'write ', 'read ', 'rename ', 'unlink ', 'list ', ' name ', ' readdir', ' closedir', 'unknown ')
def expected(steps):
    """the driver's lines for steps when every call succeeds; listings as ('list', path, names)"""
    out = ['init rc=0', 'mount rc=0', 'mediainfo rc=0']
    i = 0
    while i < len(steps):
        s = steps[i]
        if s == 'seed': i += 2; continue
        if s == 'mkdir': out.append('mkdir /mnt/usb/%s rc=0' % steps[i + 1]); i += 2
        elif s == 'write': out.append('write /mnt/usb/%s open=0 write=0 done=%s close=0' % (steps[i + 1], steps[i + 2])); i += 3
        elif s == 'rename': out.append('rename /mnt/usb/%s /mnt/usb/%s rc=0' % (steps[i + 1], steps[i + 2])); i += 3
        elif s == 'unlink': out.append('unlink /mnt/usb/%s rc=0' % steps[i + 1]); i += 2
        elif s == 'read': out.append(('read', steps[i + 1])); i += 2
        elif s == 'list': out.append(('list', steps[i + 1])); i += 2
        else: raise SystemExit('step ' + s)
    return out
def check_stock(rc, text, steps, sizes, names):
    """every expected line, in order, and nothing else the driver prints; reads exact; the listing exact"""
    got = [l for l in text.splitlines() if l.startswith(KEYS)]
    bad = [] if rc == 0 else ['qemu exit %d' % rc]
    k = 0
    for e in expected(steps):
        if isinstance(e, tuple) and e[0] == 'read':
            want = 'read /mnt/usb/%s stat=0 size=%d open=0 read=0 done=%d close=0 mismatches=0' % (e[1], sizes[e[1]], sizes[e[1]])
            if k >= len(got) or got[k] != want: bad.append('want %r got %r' % (want, got[k] if k < len(got) else None))
            k += 1
        elif isinstance(e, tuple):
            path = '/mnt/usb/%s' % e[1] if e[1] else '/mnt/usb'
            if k >= len(got) or got[k] != 'list %s open=0' % path: bad.append('list %s: %r' % (path, got[k] if k < len(got) else None)); break
            k += 1
            listed = []
            while k < len(got) and got[k].startswith(' name '):
                m = re.fullmatch(r' name len=(\d+) type=8 ([0-9a-f]*)', got[k])
                listed.append(bytes.fromhex(m.group(2)).decode('utf-8', 'replace') if m and len(m.group(2)) == 2 * int(m.group(1)) else '?' + got[k])
                k += 1
            if sorted(listed) != sorted(names[e[1]]): bad.append('list %s: %s, want %s' % (path, sorted(listed), sorted(names[e[1]])))
            for w in (' readdir=0 end', ' closedir=0'):
                if k >= len(got) or got[k] != w: bad.append('list %s: want %r got %r' % (path, w, got[k] if k < len(got) else None))
                k += 1
        else:
            if k >= len(got) or got[k] != e: bad.append('want %r got %r' % (e, got[k] if k < len(got) else None))
            k += 1
    if k < len(got): bad.append('extra lines %r' % got[k:])
    return bad
def fsck(tool, img, lba=0, size=None):
    path = img
    if lba:
        path = img + '.part'
        if os.path.exists(path): os.unlink(path)
        sparse_copy(img, path, src_off=lba * 512, length=size)
    r = sh([tool, '-n', path])
    if lba: os.unlink(path)
    return r.returncode, (r.stdout + r.stderr).strip().splitlines()[-1:]
def reader(binary, img, lba, files=(), walk=None):
    args = [binary, img, str(lba)]
    for path, size, seed in files: args += [path, str(size), str(seed)]
    if walk: args += ['--', walk[0], *walk[1]]
    r = sh(args)
    m = re.search(r'^volume fs=2 lba=(\d+) digest=([0-9a-f]{8}) b106=([0-9a-f]{2}) b107=([0-9a-f]{2}) b112=([0-9a-f]{2})$', r.stdout, re.M)
    return r.returncode, m.groups()[1:] if m and int(m.group(1)) == lba else None, r.stdout + r.stderr

# ---- the rows ---------------------------------------------------------------------------------------
M_ROWS = [('M1-c512', 64 << 20, ['-c', '512']), ('M2-c4k', 64 << 20, []), ('M3-c32k', 1 << 30, ['-c', '32K']),
          ('M4-c1m', 1 << 30, ['-c', '1M']), ('M5-c32m', 4 << 30, ['-c', '32M']), ('M6-packbitmap', 64 << 20, ['--pack-bitmap']),
          ('M7-align4m', 256 << 20, ['-b', '4M']), ('M9-mbr', 64 << 20, [])]
STEPS = ['mkdir', 'sub', 'write', 'sub/big.cfg.new', '1048576', 'rename', 'sub/big.cfg.new', 'sub/big.cfg',
         'write', 'sub/ub820_menu.cfg', '3000', 'write', 'sub/rep.cfg', '2000',
         'seed', '11', 'write', 'sub/ub820_menu.cfg.new', '5000', 'rename', 'sub/ub820_menu.cfg', 'sub/ub820_menu.cfg.old',
         'rename', 'sub/ub820_menu.cfg.new', 'sub/ub820_menu.cfg', 'unlink', 'sub/ub820_menu.cfg.old', 'read', 'sub/ub820_menu.cfg',
         'seed', '13', 'write', 'sub/rep.cfg.new', '4000', 'rename', 'sub/rep.cfg.new', 'sub/rep.cfg', 'read', 'sub/rep.cfg',
         'seed', '3', 'read', 'sub/big.cfg', 'list', 'sub']
SIZES = {'sub/ub820_menu.cfg': 5000, 'sub/rep.cfg': 4000, 'sub/big.cfg': 1048576}
NAMES = {'sub': ['big.cfg', 'ub820_menu.cfg', 'rep.cfg']}
FILES = [('sub/big.cfg', 1048576, 3), ('sub/ub820_menu.cfg', 5000, 11), ('sub/rep.cfg', 4000, 13),
         ('sub/big.cfg.new', -1, 0), ('sub/ub820_menu.cfg.new', -1, 0), ('sub/ub820_menu.cfg.old', -1, 0), ('sub/rep.cfg.new', -1, 0)]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--stock', required=True); ap.add_argument('--reader', required=True)
    ap.add_argument('--mkfs', required=True); ap.add_argument('--fsck', required=True); ap.add_argument('--work', required=True)
    ap.add_argument('fw', nargs='+')
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    fails, rows, marked = [], 0, 0
    def fail(row, why): fails.append('%s: %s' % (row, why)); print('FAIL %s: %s' % (row, why))
    for fw in a.fw:
        label = os.path.basename(fw.rstrip('/'))
        q = qroot(fw, a.work, a.stock)
        for name, size, opts in M_ROWS:
            row = '%s %s' % (label, name)
            img = os.path.join(a.work, name + '.img')
            lba = 2048 if name.startswith('M9') else 0
            vol = img + '.vol' if lba else img
            for p in (img, vol):
                if os.path.exists(p): os.unlink(p)
            with open(vol, 'wb') as f: f.truncate(size)
            r = sh([a.mkfs, '-L', 'HELPER', *opts, vol])
            if r.returncode: fail(row, 'mkfs: ' + r.stdout + r.stderr); continue
            if lba:                                                # MBR, partition 1 (type 0x07) at 2048
                mbr = bytearray(512); mbr[446 + 4] = 0x07; struct.pack_into('<II', mbr, 446 + 8, 2048, size // 512); mbr[510:512] = b'\x55\xAA'
                with open(img, 'wb') as f: f.write(mbr)
                sparse_copy(vol, img, dst_off=lba * 512); os.unlink(vol)
            rc, line = fsck(a.fsck, img, lba, size)
            if rc: fail(row, 'fsck before: exit %d %s' % (rc, line))
            rc, before, out = reader(a.reader, img, lba)
            if rc or not before: fail(row, 'reader before: ' + out); continue
            rc, text = stock(q, img, STEPS)
            for b in check_stock(rc, text, STEPS, SIZES, NAMES): fail(row, 'stock: ' + b)
            rc, line = fsck(a.fsck, img + '.after', lba, size)
            if rc: fail(row, 'fsck after: exit %d %s' % (rc, line))
            rc, after, out = reader(a.reader, img + '.after', lba, FILES, ('sub', NAMES['sub']))
            if rc or not after: fail(row, 'reader after: ' + out)
            elif after[0] != before[0]: fail(row, 'digest %s before the mount, %s after' % (before[0], after[0]))
            else:
                marked += after[1:] != before[1:]
                print('%s: stock codes, fsck and reader ok; digest %s; masked bytes %s -> %s' % (row, after[0], '/'.join(before[1:]), '/'.join(after[1:])))
            rows += 1
            for p in (img, img + '.after'):
                if os.path.exists(p): os.unlink(p)
        # E10: the NoFatChain control
        row = '%s E10-nofat' % label
        img = os.path.join(a.work, 'e10.img')
        if os.path.exists(img): os.unlink(img)
        with open(img, 'wb') as f: f.truncate(64 << 20)
        r = sh([a.mkfs, '-L', 'HELPER', img])
        if r.returncode: fail(row, 'mkfs: ' + r.stdout + r.stderr); continue
        craft_nofat(img, 'nofat.cfg', 10000, 3)
        rc, line = fsck(a.fsck, img)
        if rc: fail(row, 'fsck before: exit %d %s' % (rc, line))
        rc, before, out = reader(a.reader, img, 0, [('nofat.cfg', 10000, 3)])
        if rc or not before: fail(row, 'reader before: ' + out)
        steps = ['read', 'nofat.cfg', 'write', 'probe.cfg', '3000', 'list', '']
        rc, text = stock(q, img, steps)
        for b in check_stock(rc, text, steps, {'nofat.cfg': 10000}, {'': ['nofat.cfg', 'probe.cfg']}): fail(row, 'stock: ' + b)
        rc, line = fsck(a.fsck, img + '.after')
        if rc: fail(row, 'fsck after: exit %d %s' % (rc, line))
        rc, after, out = reader(a.reader, img + '.after', 0, [('nofat.cfg', 10000, 3), ('probe.cfg', 3000, 3)], ('', ['nofat.cfg', 'probe.cfg']))
        if rc or not after or after[0] != before[0]: fail(row, 'reader after: ' + out)
        else: print('%s: stock read the NoFatChain file and wrote beside it; reader ok' % row)
        rows += 1
        for p in (img, img + '.after'):
            if os.path.exists(p): os.unlink(p)
    if not marked: fail('all', 'stock changed no masked boot-sector byte on any image: the digest rule was not exercised')
    if fails:
        bad = {f.split(':')[0] for f in fails if not f.startswith('all:')}
        print('exfat_stock_oracle FAILED: %d failures on %d images%s (%d images checked to the end)' %
              (len(fails), len(bad), ' and the run as a whole' if len(bad) < len({f.split(':')[0] for f in fails}) else '', rows))
        return 1
    print('exfat_stock_oracle passed: %d images (%s), stock codes and listings, fsck clean, the reader exact, '
          'the digest stable across %d mounts that changed masked bytes' % (rows, ', '.join(os.path.basename(f.rstrip('/')) for f in a.fw), marked))
    return 0

if __name__ == '__main__':
    sys.exit(main())
