"""The composed playlists and the virtual clips' CLPIs read by STOCK apl_bdv (1.82 and 1.85) under Unicorn, through
stock's own IFO readers and Helper's own IFO hooks.

    python3 clip_stock_test.py CLIP_TEST IFO_HOST HOOKS_ARM WORKDIR FW182_DIR FW185_DIR [CORPUS_DIR ...]

CLIP_TEST is a host build of tests/features/audio/clip_test.c: its --dump writes synthetic disc playlists (one
PlayItem at PTS 0, 3, 5, 12 with angles, 255; existing SubPaths of types 3 and 7; extension data; marks), their
compositions and clip information; --compose composes one recorded disc playlist. IFO_HOST is a host build of
tests/hosts/bdv/audio_ifo_host.c. Helper hooks IFO open (0xef268) and size (0xd13b8). A host folder
stands in for the disc. The original calls open its files and use stat for the size, as 0xd13b8 does.

Each playlist is put on the disc folder (BDMV/PLAYLIST and BDMV/BACKUP/PLAYLIST) and loaded by stock's own playlist
loader 0xdaf8c -> 0xdad30 (open, size by path, read exactly that size, parse, validate, the BACKUP retry 0xdaf10),
each clip information file by stock's 0xd7254 -> 0xd7010; mapped at their link addresses with the firmware's data.
Only the I/O leaves are answered (Loader): the IFO open and the size are Helper's hooks, reads and closes go to the
descriptor the reader holds. The result is judged as the play path judges a cache open (0xedbf4: the load's error,
else 0xd4940, which is 7 while a status flag such as 0x80 "the parse ran out" is set). Then stock's readers:

  read    PlayList 0xe3428, PlayItem 0xe4254, STN counts 0xe4c9c, entries 0xe8038 0xe8124 0xe8218 0xe8310
          0xe8430 0xe8584, SubPath 0xe3a08, SubPlayItem 0xe3d80, PlayListMark 0xe36f8
  clpi    ClipInfo 0xdc044, STC 0xdc850, program sequence 0xdf67c, stream coding 0xdf380, EP map 0xdf854,
          EP entry by index 0xdf9fc

Cases (UB820_TEST_CASE, comma-separated; empty: all; UB820_TEST_FAILFAST=1 stops at the first failed case):
  synthetic   the dump's playlists: stock accepts the original with injection off and Helper's composition with
              injection on (the IFO open hook serves exactly clip_test's bytes, first name as asked); stock reads every PlayItem,
              disc STN entry, disc SubPath and SubPlayItem and mark of the composition as in the original; per
              PlayItem, primary audio n_d + 1 and n_d + 2 (n_d = the largest count of any PlayItem, shorter ones are
              filled up with entries to SubPath m) are out-of-mux entries to SubPath m and m + 1, PID 0x1100,
              TrueHD (0x83) 2.0 (3) 48 kHz (1) "und"; SubPath m + r is type 5 with P SubPlayItems, the k-th on clip
              first + r*P + k, M2TS, connection 1 for k = 0 else the PlayItem's, IN/OUT/sync_start the PlayItem's,
              sync k; every dumped clip's information, of both reserves, served by the IFO open hook (the dump's bytes) and loaded
              by stock: its fields are the geometry's, every EP entry is PTS IN + s seconds (45 kHz, low 8 bits
              cleared as stored) and SPN 32 * floor((L_k + 45000 s - 13500) * 125 / 6768), and PID 0x1b00 has no EP
              map (stock's type-5 window reads the clip whole)
  corpus      the recorded disc playlists stock accepts: each eligible one as in synthetic, and the clip
              information of its last name; each ineligible one (our parser refuses it with a reason, never
              MALFORMED) is still stock's own with injection on (the IFO open hook serves the original bytes, stock accepts it).
              E7 means no primary audio in any PlayItem. Check both directions against stock's STN counts
              (0xe4c9c). A named.json in a corpus folder states playlists with a known result:
              {"folder/name.mpls": "composed" or "E7"}. One that is missing or ends otherwise fails
              the corpus check.
  controls    without the size hook, the firmware uses the original file sizes. It rejects the composed playlist
              (flag 0x80, 7) and the clip information (0xd, no such file on the disc).
  loader_reads  Helper's FsAvRead hook serves stock Loader 1 requests through ub_aud_read behind
              ub_hook_aud_fs_av_read (IFO_HOST's ifo_host_h6_*). For named playlists composed by the IFO open hook, each clip
              of reserve 0 (bound to a CBR file) is loaded by stock's CLPI reader. For the start at IN, at the first and
              last three EP entries s >= 1 (their SPN and SPN - 32, 0x130782) and trick play at the first and last
              three, stock's own 0x12f0cc (first read size), CacheReleaseAll 0x14692c and CacheRead 0x1460a4 run
              under Unicorn and call the FsAvRead hook at 0x104210; LoaderReadMedia's sizing around them as
              LoaderReadMedia does it (first read max(0x12f0cc, 0x1000) packets, then 0x1000, the element's last
              read of the rest, trick play the 4096-aligned span to the next EP). Every request must be served whole:
              rc 0, *ret == size, copies at consecutive units split at 4096-packet boundaries, none over a segment,
              both stock mutexes held at each copy; every scheduled read must reach the read hook and advance; and each
              firmware's requests must include 1, 2, 3 and 7 or 8 segments, a partial last read and a read past the
              clip's end (else the case lost its inputs)
  change_loop stock's AVL thread 0x119dc4 with its mutex, sent to the audio change 0x115ebc, runs its loop 0x116076 and
              0x10bdf8 with libavd always busy (0x10b8c4 answers 4): without Helper it never ends and holds the mutex;
              with the hook's answer at its return address 0x11607c it ends after 5 s or 1 s, reports the failure
              (0xff510) and releases the mutex
  refusals    LoaderReadMedia's reactions to the read hook's answers, read from each firmware's bytes (Capstone): ABORT goes back
              to the loop head, which repeats the request at once while running (sched_yield 0x1325ec); any other
              error clears running (0x132d32) so the loader waits for its next event
  s_...       stock's own change and START of a sound (SOUND_ROWS, one case a row) with the second video layer of a Dolby Vision film,
              and with Helper's hooks 0x11e140, 0x10fec8 and 0x101170 as the payload has them: HOOKS_ARM is audio.c and
              audio_hooks.c built for ARM (with tests/hosts/bdv/audio_stock_arm.c, which only sets their state), its addresses
              come from precision_source_hooks.json, for each firmware its own
Exit 0 and a "passed" line; 1 with FAIL lines (a missing value is a failure, never a pass)."""
import functools, hashlib, io, json, os, struct, subprocess, sys
from pathlib import Path

STACK, HEAP, TRAP, RET = 0x7f000000, 0x60000000, 0x5e000000, 0x5f000000
HEAP_SIZE = 0x02000000
fails = []
CASE = ['-']


def fail(msg):
    fails.append(msg)
    if len(fails) <= 60:
        print('FAIL clip_stock_parse: case %s: %s' % (CASE[0], msg))


@functools.lru_cache(maxsize=2)
def firmware_image(path):
    """Decode each immutable ELF once. Every emulation still starts with fresh memory and CPU state."""
    from elftools.elf.elffile import ELFFile
    elf = ELFFile(io.BytesIO(Path(path).read_bytes()))
    segments = tuple((s['p_vaddr'], s['p_memsz'], s.data()) for s in elf.iter_segments() if s['p_type'] == 'PT_LOAD')
    syms = elf.get_section_by_name('.dynsym')
    imports = tuple((r['r_offset'], syms.get_symbol(r['r_info_sym']).name)
                    for r in elf.get_section_by_name('.rel.plt').iter_relocations())
    return segments, imports


class Stock:
    """apl_bdv's PT_LOAD segments at their link addresses; PLT imports trapped to Python."""

    def __init__(self, path):
        from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_PROT_ALL, UC_HOOK_CODE
        from unicorn import arm_const as A
        self.A = A
        segments, imports = firmware_image(path)
        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        for addr, size, data in segments:
            lo, hi = addr & ~0xfff, (addr + size + 0xfff) & ~0xfff
            uc.mem_map(lo, hi - lo, UC_PROT_ALL)
            uc.mem_write(addr, data)
        for base, size in ((STACK - 0x100000, 0x110000), (HEAP, HEAP_SIZE), (TRAP, 0x10000), (RET, 0x1000)):
            uc.mem_map(base, size, UC_PROT_ALL)
        uc.mem_write(RET, b'\xfe\xe7' * 8)
        uc.reg_write(A.UC_ARM_REG_C1_C0_2, uc.reg_read(A.UC_ARM_REG_C1_C0_2) | (0xf << 20))
        uc.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
        self.imports = {}
        for i, (offset, name) in enumerate(imports):
            t = TRAP + 4 * i
            self.imports[t] = name
            uc.mem_write(offset, struct.pack('<I', t))
            uc.mem_write(t, b'\x1e\xff\x2f\xe1')
        self.unknown = set()
        uc.hook_add(UC_HOOK_CODE, self._trap, begin=TRAP, end=TRAP + 0xffff)
        self.mark = HEAP

    def reset_heap(self):
        self.heap = HEAP

    def alloc(self, n, align=16):
        p = (self.heap + align - 1) & ~(align - 1)
        self.heap = p + n
        if self.heap > HEAP + HEAP_SIZE:
            raise MemoryError('emulated heap')
        self.uc.mem_write(p, b'\0' * n)
        return p

    def _trap(self, uc, addr, size, user):
        A = self.A
        name = self.imports.get(addr, '?')
        r = [uc.reg_read(x) for x in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2)]
        ret = 0
        if name == 'memset':
            uc.mem_write(r[0], bytes([r[1] & 0xff]) * r[2])
            ret = r[0]
        elif name in ('memcpy', 'memmove'):
            uc.mem_write(r[0], bytes(uc.mem_read(r[1], r[2])))
            ret = r[0]
        elif name == 'memcmp':
            a, b = bytes(uc.mem_read(r[0], r[2])), bytes(uc.mem_read(r[1], r[2]))
            ret = 0 if a == b else (1 if a > b else 0xffffffff)
        elif name in ('rindex', 'strrchr'):
            s = bytes(uc.mem_read(r[0], 1100)).split(b'\0')[0]
            i = s.rfind(bytes([r[1] & 0xff]))
            ret = r[0] + i if i >= 0 else 0
        elif name == 'strlen':
            ret = len(bytes(uc.mem_read(r[0], 1100)).split(b'\0')[0])
        elif name in ('_Znwj', '_ZnwjRKSt9nothrow_t', 'malloc'):
            ret = self.alloc(r[0])
        elif name in ('_ZdlPv', '_ZdlPvRKSt9nothrow_t', 'free'):
            pass
        else:
            self.unknown.add(name)          # any other import: the case fails (stock reached code we do not model)
        uc.reg_write(A.UC_ARM_REG_R0, ret)

    def call(self, fn, *args):
        A = self.A
        uc = self.uc
        sp = (STACK - 0x100 - 4 * max(0, len(args) - 4)) & ~7
        for i, a in enumerate(args[4:]):
            uc.mem_write(sp + 4 * i, struct.pack('<I', a & 0xffffffff))
        for reg, a in zip((A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3), args[:4]):
            uc.reg_write(reg, a & 0xffffffff)
        uc.reg_write(A.UC_ARM_REG_SP, sp)
        uc.reg_write(A.UC_ARM_REG_LR, RET | 1)
        uc.emu_start(fn | 1, RET, count=20_000_000)
        if uc.reg_read(A.UC_ARM_REG_PC) & ~1 != RET:
            raise RuntimeError('did not return: %#x' % uc.reg_read(A.UC_ARM_REG_PC))
        return uc.reg_read(A.UC_ARM_REG_R0)

    def w32(self, a, v):
        self.uc.mem_write(a, struct.pack('<I', v & 0xffffffff))

    def rb(self, a, n):
        return bytes(self.uc.mem_read(a, n))

    def u32(self, a):
        return struct.unpack('<I', self.rb(a, 4))[0]

    def out(self, n=0x100):
        p = self.alloc(n)
        self.uc.mem_write(p, b'\xa5' * n)           # every output starts non-zero: a skipped store cannot pass
        return p


class Host:
    """Helper's IFO open and size hooks on the host (tests/hosts/bdv/audio_ifo_host.c) over the disc folder root."""

    def __init__(self, so, root):
        import ctypes as C
        self.C, self.root = C, Path(root)
        L = self.lib = C.CDLL(str(so))
        L.ifo_host_reset.argtypes, L.ifo_host_reset.restype = [C.c_char_p, C.c_uint32, C.c_int], C.c_int
        L.ifo_host_open.argtypes = [C.c_char_p, C.c_uint32, C.POINTER(C.c_int), C.c_char_p]
        L.ifo_host_open.restype = C.c_int
        for f in (L.ifo_host_size, L.ifo_host_disc_size):
            f.argtypes, f.restype = [C.c_char_p], C.c_int64
        L.ifo_host_first.argtypes, L.ifo_host_first.restype = [], C.c_uint32
        L.ifo_host_h6_begin.argtypes, L.ifo_host_h6_begin.restype = [], C.c_int
        L.ifo_host_h6_open.argtypes, L.ifo_host_h6_open.restype = [C.c_uint32], C.c_uint32
        L.ifo_host_h6_read.argtypes = [C.c_int, C.c_uint32, C.c_uint32, C.c_uint32, C.c_uint32, C.c_uint32, C.c_int,
                                       C.POINTER(C.c_uint64), C.POINTER(C.c_uint32), C.c_uint32, C.POINTER(C.c_uint32),
                                       C.POINTER(C.c_uint32)]
        L.ifo_host_h6_read.restype = C.c_int
        self.copies = (C.c_uint32 * 128)()

    def disc(self, files):
        """The disc folder holds exactly these {relative path: bytes} (playlists also under BACKUP, as discs do)."""
        for p in sorted(self.root.rglob('*'), reverse=True):
            p.unlink() if p.is_file() else p.rmdir()
        for rel, b in files.items():
            f = self.root / rel
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(b)

    def reset(self, first, inject):
        if self.lib.ifo_host_reset(str(self.root).encode(), first, inject):
            raise RuntimeError('ifo_host_reset')

    def open(self, path, mode):
        fd, rp = self.C.c_int(-1), self.C.create_string_buffer(0x400)
        rc = self.lib.ifo_host_open(self.C.create_string_buffer(path, 0x400), mode, self.C.byref(fd), rp)
        return rc, fd.value, rp.raw

    def size(self, path, disc=False):
        return (self.lib.ifo_host_disc_size if disc else self.lib.ifo_host_size)(self.C.create_string_buffer(path, 0x400))

    def first(self):
        return self.lib.ifo_host_first()

    def h6_begin(self):
        return self.lib.ifo_host_h6_begin()

    def h6_open(self, k):
        return self.lib.ifo_host_h6_open(k)

    def h6_read(self, n, fd, size, hi, seq, unit, held):
        """Host implementation of FsAvRead: (rc, ret, [(unit, size) of each copy], protocol faults)."""
        C = self.C
        ret, nc, bad = C.c_uint64(0), C.c_uint32(0), C.c_uint32(0)
        rc = self.lib.ifo_host_h6_read(n, fd, size, hi, seq, unit, held, C.byref(ret), self.copies, 64, C.byref(nc), C.byref(bad))
        return rc & 0xffffffff, ret.value, [(self.copies[2 * i], self.copies[2 * i + 1]) for i in range(min(nc.value, 64))], bad.value


class Loader:
    """Stock's IFO readers run whole; only their I/O leaves are answered:
      0xef2e4 -> 0xef268  the IFO open: Host.open; its original opens the disc folder's file. On rc 0
                          the reader gets 0xef268's success fields: +0x10000 the path stock copies back, +0x10400 and
                          +0x10404 the reader, +0x10408 0, +0x1040c the mode, +0x10410 the descriptor (the host's)
      0xd13b8             the size by path: Host.size; its original stats the disc folder's file
                          (disc_size: the negative control, Helper without the size hook)
      0xd137c             read(fd, buf, n) until n bytes or the end, as its loop over 0x191c7c
      0xeeffc             the reader's close (0xd1368 on +0x10410): only a descriptor this loader opened
      0xefe94 / 0xefeb8   the IFO pool's allocator / free: a bump heap
      0xe9e50             the clip information pool's set-up (a 2 MiB memset; the pool is given)"""

    def __init__(self, st, host, ver):
        from unicorn import UC_HOOK_CODE
        self.st, self.A, self.host = st, st.A, host
        self.g = 0xf0 if ver == '1.85' else 0                         # 1.85 data addresses: +0xf0
        self.disc_size, self.fds, self.served, self.sized = False, set(), [], []
        stubs = {0xef2e4: self.ifo_open, 0xd13b8: self.size_by_path, 0xd137c: self.read, 0xeeffc: self.close,
                 0xefe94: self.pool_alloc, 0xefeb8: self.pool_free, 0xe9e50: self.pool_init}
        for a, fn in stubs.items():
            st.uc.hook_add(UC_HOOK_CODE, self._stub(fn), begin=a, end=a)

    def _stub(self, fn):
        A = self.A

        def cb(uc, addr, size, user):
            regs = [uc.reg_read(r) for r in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)]
            ret = fn(*regs)
            r0, r1 = (ret if isinstance(ret, tuple) else (ret, None))
            uc.reg_write(A.UC_ARM_REG_R0, r0 & 0xffffffff)
            if r1 is not None:
                uc.reg_write(A.UC_ARM_REG_R1, r1 & 0xffffffff)
            uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
        return cb

    def ifo_open(self, reader, path, mode, prc):
        st = self.st
        p = st.rb(path, 0x400)
        rc, fd, rpath = self.host.open(p, mode)
        if rc == 0:
            self.fds.add(fd)
            self.served.append((p.split(b'\0')[0].decode('latin1'), os.pread(fd, 0x200000, 0)))
            st.uc.mem_write(reader + 0x10000, rpath)
            st.w32(reader + 0x10400, reader); st.w32(reader + 0x10404, reader)
            st.w32(reader + 0x10408, 0); st.w32(reader + 0x1040c, mode)
        st.w32(reader + 0x10410, fd if rc == 0 else 0xffffffff)
        st.w32(prc, rc)
        return reader

    def size_by_path(self, path, *_):
        p = self.st.rb(path, 0x400)
        n = self.host.size(p, self.disc_size)
        self.sized.append((p.split(b'\0')[0].decode('latin1'), n))
        return n & 0xffffffff, (n >> 32) & 0xffffffff               # int64 in r0:r1 (-1 when the stat fails)

    def read(self, fd, buf, n, *_):
        got = b''
        while len(got) < n:
            c = os.read(fd, n - len(got)) if fd in self.fds else b''
            if not c:
                break
            got += c
        self.st.uc.mem_write(buf, got)
        return len(got)

    def close(self, reader, *_):
        fd = self.st.u32(reader + 0x10410)
        if fd in self.fds:
            self.fds.discard(fd)
            os.close(fd)
        return reader

    def pool_alloc(self, pool, n, *_):
        return self.st.alloc(n)

    def pool_free(self, *_):
        return 0

    def pool_init(self, pool, *_):
        return pool

    def judged(self, err, obj):
        """The cache open's answer on the play path (0xedbf4): the load's error, else 0xd4940 (7 with a status flag)."""
        return err or self.st.call(0xd4940, obj)

    def mpls(self, name):
        """0xd3f04's body: the object, 0xdaf8c(obj, path, 0, &err). (judged result, obj, table)."""
        st = self.st
        self.served, self.sized = [], []
        st.reset_heap()
        obj = st.alloc(0x96460 + 0x100)
        path = st.alloc(0x400)
        st.uc.mem_write(path, ('/mnt/odd/BDMV/PLAYLIST/%s.mpls' % name).encode() + b'\0')
        err = st.alloc(16)
        st.w32(err, 0xa5a5a5a5)
        st.call(0xdaf8c, obj, path, 0, err)
        rc = self.judged(st.u32(err), obj)
        return rc, obj, (st.u32(obj + 0x440) if rc == 0 else 0)

    def clpi(self, clip):
        """0xd7254(obj, path, 0, &err) with the IFO pool given (0x8c381c, 1.85 0x8c390c). (judged result, obj, table)."""
        st = self.st
        self.served, self.sized = [], []
        st.reset_heap()
        pool = st.alloc(0x200010)
        st.w32(pool, pool + 8); st.w32(pool + 4, pool + 8)           # {base, cur} as 0xe9ea0 reads them
        st.w32(0x8c381c + self.g, pool); st.w32(0x8c3820 + self.g, 2)  # a pool exists: 0xd7254 makes none
        obj = st.alloc(0x480 + 0x100)
        path = st.alloc(0x400)
        st.uc.mem_write(path, b'/mnt/odd/BDMV/CLIPINF/%05d.clpi\0' % clip)
        err = st.alloc(16)
        st.w32(err, 0xa5a5a5a5)
        st.call(0xd7254, obj, path, 0, err)              # 0xd4580 copies the path from argument 2
        rc = self.judged(st.u32(err), obj)
        return rc, obj, (st.u32(obj + 0x440) if rc == 0 else 0)


ENTRY_READERS = (0xe8038, 0xe8124, 0xe8218, 0xe8310, 0xe8430, 0xe8584)   # STN types 0..5 (0xf1e98's switch)


def read_playlist(st, table, b):
    """Everything stock reads from the playlist it loaded (table), b its bytes: the view holds raw accessor outputs,
    or (rc, None) when an accessor fails."""
    v = {}
    o = st.out()
    rc = st.call(0xe3428, table, o)
    if rc:
        return rc, None
    n_pi, n_sp = struct.unpack('<HH', st.rb(o + 0x24, 4))
    v['n_pi'], v['n_sp'] = n_pi, n_sp
    v['pi'], v['stn'], v['entries'] = [], [], []
    for k in range(n_pi):
        o = st.out()
        rc = st.call(0xe4254, table, 0, k, 0, o)
        v['pi'].append((rc, st.rb(o, 0x2c)))
        c = st.out(16)
        rc = st.call(0xe4c9c, table, k, c)
        counts = st.rb(c, 8)
        v['stn'].append((rc, counts))
        ent = []
        for t, fn in enumerate(ENTRY_READERS):
            n = counts[t] + (counts[6] if t == 2 else 0)
            for i in range(n):
                o = st.out()
                rc = st.call(fn, table, k, i, o)
                ent.append((t, i, rc, st.rb(o, 0x20)))
        v['entries'].append(ent)
    v['sp'] = []
    for j in range(n_sp):
        o = st.out()
        rc = st.call(0xe3a08, table, j, o)
        typ, rep, cnt = st.u32(o), st.u32(o + 4), st.rb(o + 8, 1)[0]
        spis = []
        for k in range(cnt if rc == 0 else 0):
            q = st.out()
            r = st.call(0xe3d80, table, j, k, 0, q)
            spis.append((r, st.rb(q, 0x2c)))
        v['sp'].append((rc, typ, rep, cnt, spis))
    mark = struct.unpack('>I', b[12:16])[0]
    n_marks = struct.unpack('>H', b[mark + 4:mark + 6])[0]     # the count as the file says (independent of our parser)
    v['marks'] = []
    for i in range(n_marks):
        o = st.out()
        rc = st.call(0xe36f8, table, i, o)
        v['marks'].append((rc, st.rb(o, 0x12)))
    return 0, v


def check_composition(tag, orig, comp, first):
    """orig/comp: read_playlist views of the original and our composition (stock's reading of both)."""
    P, m = orig['n_pi'], orig['n_sp']
    largest = max(c[1] for _, c in orig["stn"])
    if comp['n_pi'] != P or comp['n_sp'] != m + 2:
        return fail('%s: PlayList counts %s/%s, want %s/%s' % (tag, comp['n_pi'], comp['n_sp'], P, m + 2))
    for k in range(P):
        if comp['pi'][k] != orig['pi'][k]:
            fail('%s: PlayItem %d reads differently' % (tag, k))
        (rc0, c0), (rc1, c1) = orig['stn'][k], comp['stn'][k]
        n_d = c0[1]
        if rc0 or rc1 or c1[0] != c0[0] or c1[1] != largest + 2 or c1[2:] != c0[2:]:
            fail('%s: PlayItem %d STN counts %s -> %s' % (tag, k, c0.hex(), c1.hex()))
            continue
        ours = [e for e in comp['entries'][k] if e[0] == 1 and e[1] >= n_d]
        theirs = [e for e in comp['entries'][k] if not (e[0] == 1 and e[1] >= n_d)]
        if theirs != orig['entries'][k]:
            fail('%s: PlayItem %d: a disc STN entry reads differently' % (tag, k))
        if len(ours) != largest + 2 - n_d:
            fail('%s: PlayItem %d: %d reserve entries' % (tag, k, len(ours)))
            continue
        for r, (t, i, rc, raw) in enumerate(ours):
            typ, pid, sub_clip = raw[0], struct.unpack('<H', raw[2:4])[0], raw[4]
            sp, coding, pres, fs = struct.unpack('<IIII', raw[8:24])
            lang = raw[24:27]
            if rc or (typ, pid, sub_clip, sp, coding, pres, fs, lang) != (2, 0x1100, 0, m + (i == largest + 1), 0x83, 3, 1, b'und'):
                fail('%s: PlayItem %d reserve %d reads as rc %#x type %d pid %#x SubPath %d coding %#x presentation %d fs %d %r'
                     % (tag, k, r, rc, typ, pid, sp, coding, pres, fs, lang))
    for j in range(m):
        if comp['sp'][j] != orig['sp'][j]:
            fail('%s: disc SubPath %d reads differently' % (tag, j))
    for r in range(2):
        rc, typ, rep, cnt, spis = comp['sp'][m + r]
        if rc or (typ, rep, cnt) != (5, 0, P):
            fail('%s: SubPath %d: rc %#x type %d repeat %d count %d' % (tag, m + r, rc, typ, rep, cnt))
            continue
        for k, (rc, raw) in enumerate(spis):
            pi = orig['pi'][k][1]
            pin, pout = struct.unpack('<II', pi[0x1c:0x24])
            pcc = struct.unpack('<I', pi[0x14:0x18])[0]
            name, codec = raw[4:9], raw[9:13]
            cc, multi, stc, sin, sout, sync, sstart = struct.unpack('<IIIIIII', raw[0x10:0x2c])
            want = ('%05d' % (first + r * P + k)).encode(), b'M2TS', (1 if k == 0 else pcc), 0, 0, pin, pout, k, pin
            got = name, codec, cc, multi, stc, sin, sout, sync, sstart
            if rc or got != want:
                fail('%s: SubPath %d SubPlayItem %d: rc %#x %r, want %r' % (tag, m + r, k, rc, got, want))
    if comp['marks'] != orig['marks'] or any(rc for rc, _ in comp['marks']):
        fail('%s: PlayListMarks read differently' % tag)


def check_clpi(st, tag, table, inp, outp, units, segs):
    lead = min(13500, inp)
    o = st.out()
    rc = st.call(0xdc044, table, o)
    app, rate, n = st.u32(o), st.u32(o + 8), st.u32(o + 12)
    if rc or (app, rate, n) != (7, 5000000, 32 * units):
        fail('%s: ClipInfo rc %#x app %d rate %d N %d' % (tag, rc, app, rate, n))
    o = st.out()
    rc = st.call(0xdc850, table, 0, 0, 0, o)
    pcr, spn, start, end = struct.unpack('<HxxIII', st.rb(o, 16))
    if rc or (pcr, spn, start, end) != (0x1001, 0, inp, outp):
        fail('%s: STC sequence rc %#x %#x %d %d %d' % (tag, rc, pcr, spn, start, end))
    o = st.out()
    rc = st.call(0xdf67c, table, 0, 0, o)
    if rc or (st.u32(o), struct.unpack('<H', st.rb(o + 4, 2))[0], st.rb(o + 6, 1)[0]) != (0, 0x0100, 1):
        fail('%s: program sequence rc %#x %s' % (tag, rc, st.rb(o, 8).hex()))
    o = st.out()
    rc = st.call(0xdf380, table, 0, 0x1100, o)
    if rc or struct.unpack('<III', st.rb(o, 12)) != (0x83, 3, 1) or st.rb(o + 12, 3) != b'und':
        fail('%s: stream coding info rc %#x %s' % (tag, rc, st.rb(o, 16).hex()))
    o = st.out()
    rc = st.call(0xdf854, table, 0, 0, 0x1100, o)
    pid, ep_type, _, fine = struct.unpack('<HxxIII', st.rb(o, 16))
    if rc or (pid, ep_type, fine) != (0x1100, 3, segs):
        fail('%s: EP map of PID 0x1100 rc %#x %s' % (tag, rc, st.rb(o, 16).hex()))
    o = st.out()
    if st.call(0xdf854, table, 0, 0, 0x1b00, o) == 0:
        fail('%s: an EP map for PID 0x1b00 (stock would window the type-5 element)' % tag)
    o = st.out()
    if st.call(0xdf9fc, table, 0, 0x1b00, 0, o) == 0:
        fail('%s: an EP entry for PID 0x1b00' % tag)
    for s in range(segs):
        o = st.out()
        rc = st.call(0xdf9fc, table, 0, 0x1100, s, o)
        idx, pts, spn = st.u32(o + 4), st.u32(o + 0x10), st.u32(o + 0x14)
        c = lead + 45000 * s
        want_spn = 32 * (0 if c <= 13500 else (c - 13500) * 125 // 6768)
        want_pts = ((2 * (inp + 45000 * s)) & ~0x1ff) >> 1
        if rc or (idx, pts, spn) != (s, want_pts, want_spn):
            fail('%s: EP %d rc %#x (%d, %#x, %d), want (%d, %#x, %d)' % (tag, s, rc, idx, pts, spn, s, want_pts, want_spn))


DISC_NAME = '00001'


def on_disc(host, b):
    host.disc({'BDMV/PLAYLIST/%s.mpls' % DISC_NAME: b, 'BDMV/BACKUP/PLAYLIST/%s.mpls' % DISC_NAME: b})


def stock_view(L, tag, b):
    """The original as stock reads it with injection off (Helper passes every call through): its view, or None."""
    L.host.reset(90000, 0)
    on_disc(L.host, b)
    rc, _, table = L.mpls(DISC_NAME)
    served = [s for p, s in L.served if p.endswith('/PLAYLIST/%s.mpls' % DISC_NAME)]
    if rc or served[:1] != [b]:
        return fail('%s: stock refuses the original or reads other bytes (%#x)' % (tag, rc))
    rc, v = read_playlist(L.st, table, b)
    if rc:
        return fail('%s: stock misreads the original (%#x)' % (tag, rc))
    return v


def helper_load(L, tag, ob, cb, first):
    """With injection enabled, the IFO open hook composes the playlist for the stock loader. Return 0 and the view, or a failure."""
    L.host.reset(first, 1)
    on_disc(L.host, ob)
    rc, _, table = L.mpls(DISC_NAME)
    main = [s for p, s in L.served if p == '/mnt/odd/BDMV/PLAYLIST/%s.mpls' % DISC_NAME]
    if main[:1] != [cb] or L.host.first() != first:
        what = 'nothing' if not main else 'clip_test\'s composition' if main[0] == cb else '%d other bytes' % len(main[0])
        fail('%s: the IFO open hook served %s, the current load\'s first name is %d (want clip_test\'s composition, %d); stock %#x'
             % (tag, what, L.host.first(), first, rc))
        return None
    if rc:
        fail('%s: stock refuses the composition (%#x)' % (tag, rc))
        return None
    rc, v = read_playlist(L.st, table, cb)
    if rc:
        fail('%s: stock misreads the composition (%#x)' % (tag, rc))
        return None
    return v


def helper_clpi(L, tag, clip, want=None):
    """Load the named clip through the IFO open hook and the stock loader. Return its table or 0."""
    rc, _, table = L.clpi(clip)
    got = [s for p, s in L.served if p == '/mnt/odd/BDMV/CLIPINF/%05d.clpi' % clip]
    if not got or (want is not None and got[0] != want):
        fail('%s: the IFO open hook served %s for clip %05d' % (tag, 'nothing' if not got else '%d other bytes' % len(got[0]), clip))
        return 0
    if rc:
        fail('%s: stock refuses the clip information %05d (%#x)' % (tag, clip, rc))
        return 0
    return table


def corpus_files(dirs):
    """[(path, the 'folder/name' tags of every recorded copy with these bytes)], one per distinct playlist"""
    seen, out = {}, []
    for d in dirs:
        for p in sorted(Path(d).rglob('*')):
            if p.suffix.lower() != '.mpls' or p.name.lower() == 'loader.mkv':
                continue
            h = hashlib.sha256(p.read_bytes()).digest()
            if h not in seen:
                seen[h] = []
                out.append((p, seen[h]))
            seen[h].append('%s/%s' % (p.parent.name, p.name))
    return out


R_NO_AUDIO = 10       # E7, mpls.h's UB_CLIP_R_NO_AUDIO
# recorded playlists with a known result, from each corpus folder's named.json
NAMED = {k: v for d in sys.argv[6:] if (Path(d) / 'named.json').is_file()
         for k, v in json.loads((Path(d) / 'named.json').read_text(encoding='utf-8')).items()}


def named_outcome(tags, outcome, named):
    """Every recorded copy carrying a named label is judged where its bytes are (copies with other bytes in other
    roots too): each must have the named result; named collects the labels seen."""
    for t in tags:
        if t in NAMED:
            if outcome != NAMED[t]:
                fail('%s: %s, want %s' % (t, outcome, NAMED[t]))
            named[t] = outcome


def stock_audio_counts(st, table):
    """Each PlayItem's primary audio count as stock reads the playlist it loaded (0xe3428, 0xe4c9c), or None."""
    o = st.out()
    if st.call(0xe3428, table, o):
        return None
    n_pi = struct.unpack('<H', st.rb(o + 0x24, 2))[0]
    counts = []
    for k in range(n_pi):
        c = st.out(16)
        if st.call(0xe4c9c, table, k, c):
            return None
        counts.append(st.rb(c, 8)[1])
    return counts if counts else None


def case_synthetic(env):
    n = 0
    for ver, L in env['loaders'].items():
        for name, ob, cb, first in env['syn']:
            tag = '%s %s' % (ver, name)
            orig = stock_view(L, tag, ob)
            comp = helper_load(L, tag, ob, cb, first) if orig else None
            if not comp:
                continue
            check_composition(tag, orig, comp, first)
            P = orig['n_pi']
            for _, k, inp, outp, units, segs in [c for c in env['clpis'] if c[0] == name]:
                want = (env['work'] / ('%s_%d.clpi' % (name, k))).read_bytes()
                for r in range(2):
                    table = helper_clpi(L, tag, first + r * P + k, want)
                    if table:
                        check_clpi(L.st, '%s clip %d reserve %d' % (tag, k, r), table, inp, outp, units, segs)
            n += 1
    return '%d synthetic compositions and %d clip information files on each version' % (n // 2, 2 * len(env['clpis']))


def case_corpus(env):
    clip_test, work = env['clip_test'], env['work']
    L0 = env['loaders']['1.82']
    composed, refused, own, stock_bad, nd0, named = [], {}, 0, 0, 0, {}
    for i, (p, tags) in enumerate(env['corpus']):
        b = p.read_bytes()
        L0.host.reset(90000, 0)
        on_disc(L0.host, b)
        rc, _, table = L0.mpls(DISC_NAME)
        if rc:
            stock_bad += 1                # stock itself refuses it: not a playlist that plays
            named_outcome(tags, 'refused by stock (%#x)' % rc, named)
            continue
        counts = stock_audio_counts(L0.st, table)
        out = work / ('disc%d.composed' % i)
        first = 90000 + (i * 7) % 9000
        r = subprocess.run([clip_test, '--compose', str(p), str(out), str(first)], stdin=subprocess.DEVNULL,
                           capture_output=True, text=True)
        words = r.stdout.split()
        tag = '%s/%s' % (p.parent.name, p.name)
        if counts is None:
            fail('%s: stock\'s STN counts unreadable' % tag)
            named_outcome(tags, 'STN counts unreadable', named)
            continue
        no_audio = not any(counts)
        nd0 += no_audio
        outcome = None
        if r.returncode or not words:
            fail('%s: clip_test --compose failed: %s' % (tag, r.stdout[-500:]))
        elif words[0] == 'refused':
            reason = int(words[1])
            outcome = 'E7' if reason == R_NO_AUDIO else 'refused %d' % reason
            if reason == 1:
                fail('%s: stock accepts it but our parser calls it malformed' % tag)
            if (reason == R_NO_AUDIO) != no_audio:
                fail('%s: refused for %d, but stock reads primary audio counts %s (E7 is exactly "all 0")' % (tag, reason, counts))
            refused[reason] = refused.get(reason, 0) + 1
            # with injection on it stays stock's own: the IFO open hook serves the disc's bytes and stock accepts them
            L0.host.reset(first, 1)
            rc = L0.mpls(DISC_NAME)[0]
            if rc or [s for q, s in L0.served if q.endswith('/PLAYLIST/%s.mpls' % DISC_NAME)][:1] != [b]:
                fail('%s: ineligible, but with injection on stock refuses it or reads other bytes (%#x)' % (tag, rc))
            own += 1
        else:
            outcome = 'composed'
            if no_audio:
                fail('%s: composed, but stock reads no primary audio in any PlayItem (E7)' % tag)
            composed.append((tag, b, out.read_bytes(), first))
        named_outcome(tags, outcome, named)
    if not composed:
        fail('no recorded disc playlist was composed (corpus: %d files)' % len(env['corpus']))
    for t in sorted(set(NAMED) - set(named)):
        fail('%s: not in the corpus, want %s' % (t, NAMED[t]))
    n = 0
    for ver, L in env['loaders'].items():
        for tag, ob, cb, first in composed:
            tag = '%s %s' % (ver, tag)
            orig = stock_view(L, tag, ob)
            comp = helper_load(L, tag, ob, cb, first) if orig else None
            if not comp:
                continue
            check_composition(tag, orig, comp, first)
            # the load's last name: the whole block resolves, and its size reaches stock
            helper_clpi(L, tag, first + 2 * orig['n_pi'] - 1)
            n += 1
    return ('%d disc playlists composed and read back by stock (1.82 and 1.85), their last clip information loaded; '
            '%d ineligible stay stock\'s with injection on (reasons %s; E7 = %d, exactly the %d with no primary audio '
            'by stock\'s reading); named: %s; %d the stock parser itself refuses'
            % (n // 2, own, dict(sorted(refused.items())), R_NO_AUDIO, nd0,
               ', '.join('%s %s' % (t, named.get(t)) for t in sorted(NAMED)), stock_bad))


def case_controls(env):
    """Helper without the size hook (the disc's stat answers 0xd13b8): stock must refuse, so a size path that does not reach
    stock cannot pass the other cases."""
    name, ob, cb, first = env['syn'][1]
    for ver, L in env['loaders'].items():
        L.disc_size = True
        try:
            L.host.reset(first, 1)
            on_disc(L.host, ob)
            rc, obj, _ = L.mpls(DISC_NAME)
            flags = L.st.u32(obj + 0x43c)
            if (rc, flags & 0x80) != (7, 0x80):
                fail('%s %s sized by the disc: stock answers %#x, flags %#x (want 7 and the flag 0x80)' % (ver, name, rc, flags))
            # our file was served and stock asked the disc for its size (no such file: -1), then refused it
            rc, cpath = L.clpi(first)[0], '/mnt/odd/BDMV/CLIPINF/%05d.clpi' % first
            if rc != 0xd or not any(p == cpath for p, _ in L.served) or (cpath, -1) not in L.sized:
                fail('%s clip %05d sized by the disc: stock answers %#x (want 0xd), served %s, sized %s'
                     % (ver, first, rc, [p for p, _ in L.served], L.sized))
        finally:
            L.disc_size = False
    return 'without the size hook stock refuses the composition (7, flag 0x80) and the clip information (0xd)'


# loader_reads: recorded playlists (each with disc audio, so the IFO open hook composes it) whose clips give every request shape
# stock's Loader 1 makes: PlayItems of 1 s or less (disc-000832 00202 and 00208: a
# 2-segment first read at IN), 3-segment first reads in the last EP segment that run past the clip's end (00208,
# navigation 00006), trick play (7-8 segments), partial last reads
LOADER_READS = ('batman-begins-001019/00013.mpls', 'disc-000832/00202.mpls', 'disc-000832/00208.mpls', 'navigation/00006.mpls')
LR_PROVIDER = {'1.82': 0x8c7838, '1.85': 0x8c7928}     # the EP map provider pointer 0xcede8 is reached through
LR_FREE = {'1.82': 0x928998, '1.85': 0x928a88}         # Loader 1's free segment count (0x14692c: 0x928968 + 0x30, 1.85 +0xf0)
SEG = 0xc0000
LR_STEADY = 3                                          # reads after the first, 0x1000 packets each (0x132d3e)


class LoaderReads:
    """Stock's Loader 1 around one element of ours: 0x12f0cc, 0x14692c and 0x1460a4 run whole under Unicorn; FsAvRead
    0x104210 is Helper's read hook (Host.h6_read). Stubbed: the EP map provider 0xcede8 (our clip's CLPI table through stock's
    own EP readers 0xe0244/0xdf9fc/0xe0a44), the division helper 0x3c564, the mutex wrappers 0x143cb4/0x143cd0 and
    0x104b58 (CacheReleaseAll's device call)."""

    def __init__(self, ver, path, host):
        from unicorn import UC_HOOK_CODE
        st = self.st = Stock(path)
        A, uc = st.A, st.uc
        self.ver, self.host, self.L = ver, host, Loader(st, host, ver)
        self.tables, self.reqs, self.fd, self.npk = {}, [], 0, 0
        R = uc.reg_read

        def ret(v):
            uc.reg_write(A.UC_ARM_REG_R0, v & 0xffffffff)
            uc.reg_write(A.UC_ARM_REG_PC, R(A.UC_ARM_REG_LR))

        def provider(uc_, addr, size, user):
            clip, pid, mode = R(A.UC_ARM_REG_R1), R(A.UC_ARM_REG_R2), R(A.UC_ARM_REG_R3)
            sp = R(A.UC_ARM_REG_SP)
            a5, a6, a7, o = struct.unpack('<4I', st.rb(sp, 16))
            tb, fn = self.tables.get(clip), {0: 0xe0244, 1: 0xdf9fc, 3: 0xe0a44}.get(mode)
            if tb is None or fn is None:
                return ret(0xc)
            for r, v in zip((A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3),
                            (tb, pid, a6, a5) if mode == 0 else (tb, 0, pid, a5)):
                uc.reg_write(r, v)
            st.w32(sp, o)
            uc.reg_write(A.UC_ARM_REG_PC, fn | 1)
        uc.hook_add(UC_HOOK_CODE, provider, begin=0xcede8, end=0xcede8)
        st.w32(LR_PROVIDER[ver], 0xcede9)
        st.w32(LR_PROVIDER[ver] - 4, 0)
        uc.hook_add(UC_HOOK_CODE, lambda u, a, s, x: ret(R(A.UC_ARM_REG_R0) // R(A.UC_ARM_REG_R1) if R(A.UC_ARM_REG_R1) else 0),
                    begin=0x3c564, end=0x3c564)
        for a in (0x143cb4, 0x143cd0, 0x104b58):
            uc.hook_add(UC_HOOK_CODE, lambda u, ad, s, x: ret(0), begin=a, end=a)

        def fsavread(uc_, addr, size, user):
            n, fd, sz, hi = (R(r) for r in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3))
            seq, unit, retp, held = struct.unpack('<4I', st.rb(R(A.UC_ARM_REG_SP), 16))
            rc, got, copies, bad = host.h6_read(n, fd, sz, hi, seq, unit, held)
            self.reqs.append(dict(n=n, fd=fd, size=sz, hi=hi, seq=seq, unit=unit, held=held, rc=rc, ret=got, copies=copies,
                                  bad=bad, n_pk=self.npk))
            st.uc.mem_write(retp, struct.pack('<Q', got))
            ret(rc)
        uc.hook_add(UC_HOOK_CODE, fsavread, begin=0x104210, end=0x104210)

    def clip(self, clip):
        """Our clip's CLPI loaded by stock (through the IFO open hook): (N_k packets, [(EP PTS, EP SPN)]), or None."""
        st = self.st
        rc, _, table = self.L.clpi(clip)               # resets the emulated heap: one clip at a time
        if rc:
            return None
        self.tables = {clip: table}
        o = st.out(); st.call(0xdc044, table, o); n_pk = st.u32(o + 12)
        o = st.out(); st.call(0xdf854, table, 0, 0, 0x1100, o); n_ep = st.u32(o + 12)
        eps = []
        for s in range(n_ep):
            q = st.out(); st.call(0xdf9fc, table, 0, 0x1100, s, q); eps.append((st.u32(q + 0x10), st.u32(q + 0x14)))
        self.heap_mark = st.heap
        return n_pk, eps

    def start(self, tag, clip, k, pin, pout, n_pk, cur, trick=None):
        """One start request on Loader 1's element of clip: CacheReleaseAll, then the first read and the steady reads.
        Every read scheduled must reach the read hook and succeed with progress (after CacheReleaseAll nothing is cached), else
        the case fails: a read that never reached the read hook proves nothing."""
        st = self.st
        st.heap = self.heap_mark
        e = st.alloc(0x100)
        for off, v in ((8, 7), (0x1c, pin), (0x20, pout), (0x24, pin), (0x28, pout), (0x2c, 0), (0x30, n_pk), (0x50, clip),
                       (0x54, 1), (0x58, self.fd), (0x5c, 0x30000 + k)):
            st.w32(e + off, v)
        st.call(0x14692c, 1, e)
        if trick is None:
            o = st.alloc(16); st.w32(o, 0xa5a5a5a5)
            size = max(st.u32(o) if st.call(0x12f0cc, e, 0x1100, cur, 0x1000, o) == 0 else 0x1000, 0x1000)
        else:
            cur, size = trick
            size = max(size, 0x1000)
        self.npk = n_pk
        for j in range(1 + (LR_STEADY if trick is None else 0)):
            if cur >= n_pk:
                break
            want = size if j == 0 else 0x1000
            last = n_pk <= cur + want
            if last:
                want = n_pk - cur
            o = st.alloc(16)
            st.w32(o, 0)
            before = len(self.reqs)
            crc = st.call(0x1460a4, 1, 0, e, cur, want * 192, o, 1 if last else 0)
            if crc or not st.u32(o) or len(self.reqs) == before:
                fail('%s %s clip %d at packet %d: CacheRead of %d packets answered %#x, advanced %d, with %d FsAvRead requests'
                     % (self.ver, tag, clip, cur, want, crc, st.u32(o), len(self.reqs) - before))
                break
            cur += st.u32(o)


def lr_judge(tag, q):
    """Every request served whole, in chunks at absolute 4096-packet boundaries: the reason it was not, or None."""
    if q['rc'] or q['ret'] != q['size']:
        return 'rc %#x ret %d' % (q['rc'], q['ret'])
    if q['bad']:
        return '%d copies without both stock mutexes, or a return without the loader mutex' % q['bad']
    at, left, want = q['unit'], q['size'], []
    while left:
        n = min((((at >> 12) + 1) << 12) - at, left // 192)
        want.append((at, n * 192))
        at, left = at + n, left - n * 192
    return None if q['copies'] == want else 'copies %s, want %s' % (q['copies'][:4], want[:4])


def case_loader_reads(env):
    host = env['host']
    by_tag = {}
    for p, tags in env['corpus']:
        for t in tags:
            by_tag.setdefault(t, p)
    said, n_starts = [], 0
    for ver, path in env['fws'].items():
        E = LoaderReads(ver, path, host)
        sizes, past, n_req = {}, 0, 0                 # each firmware must show every shape on its own
        for tag in LOADER_READS:
            if tag not in by_tag:
                fail('%s: not in the corpus' % tag)
                continue
            b = by_tag[tag].read_bytes()
            on_disc(host, b)
            host.reset(90000, 1)
            rc, _, table = E.L.mpls(DISC_NAME)
            first = host.first()
            if rc or not first or host.h6_begin():
                fail('%s %s: not composed by the IFO open hook and loaded by stock (%#x), or no binding' % (ver, tag, rc))
                continue
            st = E.st
            o = st.out(); st.call(0xe3428, table, o)
            pis = []
            for k in range(struct.unpack('<H', st.rb(o + 0x24, 2))[0]):
                o = st.out(); st.call(0xe4254, table, 0, k, 0, o)
                pis.append(struct.unpack('<II', st.rb(o + 0x1c, 8)))
            for k, (pin, pout) in enumerate(pis):
                E.fd = host.h6_open(k)
                cl = E.clip(first + k) if E.fd else None
                if cl is None:
                    fail('%s %s PlayItem %d: no reader of ours or stock refuses its clip information' % (ver, tag, k))
                    continue
                n_pk, eps = cl
                pick = sorted(set(list(range(1, len(eps)))[:3] + list(range(1, len(eps)))[-3:]))
                starts = [0] + [eps[s][1] for s in pick] + [eps[s][1] - 32 for s in pick if eps[s][1] >= 32]
                for cur in starts:
                    E.start(tag, first + k, k, pin, pout, n_pk, cur)
                for s in sorted(set(list(range(len(eps)))[:3] + list(range(len(eps)))[-3:])):
                    a = eps[s][1] & ~0xfff
                    nxt = eps[s + 1][1] if s + 1 < len(eps) else n_pk
                    E.start(tag, first + k, k, pin, pout, n_pk, a, trick=(a, ((nxt + 0xfff) & ~0xfff) - a))
                n_starts += len(starts) + min(len(eps), 6)
            for q in E.reqs:
                why = lr_judge(tag, q)
                if why:
                    fail('%s %s: FsAvRead size %#x unit %d not served whole by the read hook: %s' % (ver, tag, q['size'], q['unit'], why))
                seg = q['size'] // SEG if q['size'] % SEG == 0 else 'tail'
                sizes[seg] = sizes.get(seg, 0) + 1
                past += q['unit'] * 192 + q['size'] > ((q['n_pk'] + 31) // 32) * 32 * 192
            n_req += len(E.reqs)
            E.reqs = []
        if E.st.unknown - {'dbg_output'}:                 # dbg_output: the firmware's debug print, no effect
            fail('%s: stock called imports the case does not model: %s' % (ver, sorted(E.st.unknown)))
        have = set(sizes)
        if not ({1, 2, 3, 'tail'} <= have and have & {7, 8} and past):
            fail('%s: the requests lost a shape stock makes: sizes in segments %s, %d past the clip\'s end' % (ver, sizes, past))
        said.append('%s %d (sizes in segments %s, %d past the clip\'s end)' % (ver, n_req, dict(sorted(sizes.items(), key=str)), past))
    return ('FsAvRead requests of stock\'s Loader 1 (%d starts) served whole by Helper\'s read hook in chunks at 4096-packet '
            'boundaries: %s' % (n_starts, '; '.join(said)))


# refusals: how LoaderReadMedia handles read errors (code equal in 1.82 and 1.85), instruction by instruction
STOCK_REACTIONS = (
    ('ABORT 0xa0040002', 0x132d04, r'^movs r2, #2$'), ('ABORT', 0x132d06, r'^movt r2, #0xa004$'),
    ('ABORT', 0x132d0a, r'^cmp r5, r2$'), ('ABORT goes back to the loop head', 0x132d0c, r'^beq(\.w)? #0x132558$'),
    ('the head unlocks the loader mutex', 0x13255e, r'^bl #0x143cd0$'),
    ('and reads running (+0x74)', 0x132562, r'^ldrb\.w r3, \[r4, #0x74\]$'),
    ('running: sched_yield, then the same request again', 0x132568, r'^bne #0x1325ec$'), ('sched_yield', 0x1325ec, r'^blx #0x3ca98$'),
    ('not running: wait for the next loader event', 0x13256c, r'^bl #0x143b3c$'),
    ('another error in state 0x10', 0x132d16, r'^cmp r0, #0x10$'), ('goes to 0x1332da', 0x132d18, r'^beq\.w #0x1332da$'),
    ('else wakes [loader+0x70]+8', 0x132d20, r'^bl #0x143c6c$'), ('running := 0', 0x132d2e, r'^movs r0, #0$'),
    ('running := 0', 0x132d32, r'^strb(\.w)? r0, \[r2, #0x74\]$'), ('back to the loop head', 0x132d3c, r'^b #0x132558$'))


def case_change_loop(env):
    from unicorn import UC_HOOK_CODE
    calls = []
    for (ver, path), data in zip(env['fws'].items(), (0, 0xf0)):
        for quick, want in ((None, None), (0, 51), (1, 11)):      # the first busy answer starts the time, 100 ms a call
            st = Stock(path); uc = st.uc; A = st.A
            s = {'n': 0, 'held': 0, 'told': 0, 'end': 'stopped'}
            real = ((0x119dc4, 0x11a48a), (0x115ebc, 0x116500), (0x10bdf8, 0x10bed0))
            def code(uc, a, size, _):
                if a == 0x119e94 and not s['n']:                   # awake with the mutex: the audio change is due
                    st.w32(0xb3a590 + data, 1 << 28); st.w32(0xb3a510 + data, 2)
                    uc.reg_write(A.UC_ARM_REG_PC, 0x11a10c | 1); return
                if a == 0x11607c:
                    s['n'] += 1
                    if quick is not None:
                        uc.reg_write(A.UC_ARM_REG_R0, env['host'].lib.ifo_host_change(quick, uc.reg_read(A.UC_ARM_REG_R0)))
                    if s['n'] > 2000: s['end'] = 'endless'; uc.emu_stop(); return
                if any(lo <= a < hi for lo, hi in real) or a >= TRAP or a < 0x50000: return
                s['held'] += (a == 0x143cb4) - (a == 0x143cd0)
                s['told'] += a == 0xff510
                if a == 0x143cd0 and s['n']: s['end'] = 'released'; uc.emu_stop(); return
                uc.reg_write(A.UC_ARM_REG_R0, 4 if a == 0x10b8c4 else 0)
                uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
            uc.hook_add(UC_HOOK_CODE, code)
            uc.reg_write(A.UC_ARM_REG_SP, STACK - 0x100); uc.reg_write(A.UC_ARM_REG_LR, RET | 1)
            uc.emu_start(0x119dc4 | 1, RET, count=5_000_000)
            got = (s['end'], s['held'], s['told'], s['n'] if want else None)
            if got != (('released', 0, 1, want) if want else ('endless', 1, 0, None)):
                fail('%s quick=%s: %s' % (ver, quick, s))
            calls.append(s['n'])
    return 'libavd always busy: endless with the mutex held without Helper, ended after %d and %d calls with it' % (calls[1], calls[2])


NONE, MAIN, OK, ERRNO = 0xffff, 0x100, 0xa0010000, STACK + 0x8000
HOOKS, ORIGINAL = 0x01000000, 0x5d000000
# stock's functions that run themselves; every other one answers 0 and is noted
SOUND_OWN = (0x115ebc, 0x1100f0, 0x11235c, 0x115a0c, 0x10fec8, 0x12c30c, 0x12c410, 0x10bdf8, 0x109578, 0x10b8c4, 0x10d3ec, 0x10ca08,
             0x12c2b8, 0x11e140, 0x1066f8, 0x1066b0, 0x10681c, 0x12614c)
CODING = {0: 0x83, 1: 0x81, 2: 0x83, 3: 0x83}   # the disc's tracks: TrueHD and AC-3; 2 and 3 are ours, on SubPaths 3 and 4, declared TrueHD
CORE, LAYER_STOPS, TELLS, LOADER1_STOPS, WRITER1_STOPS = 0x106b84, 0x109a78, 0x125fa0, 0x12d630, 0x12e338
SUBTITLES, MENU, CHANGES = 0x1092f4, 0x109280, 0x10bdf8


@functools.lru_cache(maxsize=3)
def hook_image(image):
    from elftools.elf.elffile import ELFFile
    elf = ELFFile(io.BytesIO(image if isinstance(image, bytes) else Path(image).read_bytes()))
    segments = tuple((s['p_vaddr'], s['p_memsz'], s.data()) for s in elf.iter_segments() if s['p_type'] == 'PT_LOAD')
    symbols = list(elf.get_section_by_name('.dynsym').iter_symbols())
    exports = {s.name: s['st_value'] for s in symbols if s.name and s['st_shndx'] != 'SHN_UNDEF'}
    relocs = tuple((r['r_offset'], r['r_info_type'], symbols[r['r_info_sym']].name)
                   for sec in ('.rel.dyn', '.rel.plt') for r in elf.get_section_by_name(sec).iter_relocations())
    return segments, exports, relocs


class Sound(Stock):
    """Stock's change (0x115ebc) and START (0x10d3ec) of the main audio in one firmware, with the compiled hooks (hooks) or without."""

    trace_calls = True
    sites = ('ub_hook_aud_unmixed', 'ub_hook_aud_kinds', 'ub_hook_aud_getter')

    def __init__(self, ver, path, so, manifest, hooks=True, ready=1):
        from unicorn import UC_PROT_ALL, UC_HOOK_CODE
        super().__init__(path)
        self.g, self.said, self.last, self.passing = 0xf0 if ver == '1.85' else 0, [], -1, None
        self.redirect, self.originals, self.locks, self.dec = {}, {}, 0, 0
        uc = self.uc
        uc.mem_map(ORIGINAL, 0x1000, UC_PROT_ALL); uc.mem_map(HOOKS, 0x40000, UC_PROT_ALL)
        for a in range(ORIGINAL, ORIGINAL + 0x40, 4): uc.mem_write(a, b'\x00\xbf\x00\xbf')       # nop: the code hook goes on from here
        # For the release comparison load the embedded payload itself first.
        # Only the test's state setters come from the separate fixture.
        sym = {}
        self.at = sym.__getitem__
        n_trap = len(self.imports)
        for base, image in ((HOOKS, so),) if isinstance(so, (str, Path)) else so:
            if base != HOOKS:
                uc.mem_map(base, 0x40000, UC_PROT_ALL)
            segments, exports, relocs = hook_image(image)
            for addr, size, data in segments:
                assert addr + size <= 0x40000
                uc.mem_write(base + addr, data)
            sym.update((name, base+addr) for name, addr in exports.items() if base == HOOKS or name.startswith('stock_'))
            for offset, kind, name in relocs:
                where = base + offset
                if kind == 23:
                    self.w32(where, base + self.u32(where))
                    continue
                if name in sym:
                    to = self.at(name)
                else:
                    to = TRAP + 4 * n_trap
                    n_trap += 1
                    self.imports[to] = name
                    uc.mem_write(to, b'\x1e\xff\x2f\xe1')
                self.w32(where, to + (self.u32(where) if kind == 2 else 0))
        variant = next((v for v in manifest['variants'] if v['firmware'] == ver), None)
        address = lambda kind, name, own: int(variant[kind][name] if variant else own, 0)
        for b in manifest['bindings']:
            if b['symbol'] in sym: self.w32(self.at(b['symbol']), address('bindings', b['symbol'], b['value']))
        for i, h in enumerate(manifest['hooks']):
            if h['replacement'] not in self.sites: continue
            target = address('hooks', h['replacement'], h['target'])
            self.originals[ORIGINAL + 4 * len(self.originals)] = target
            self.w32(self.at(h['original_pointer']), max(self.originals) | 1)
            if hooks: self.redirect[target] = self.at(h['replacement'])
        if self.trace_calls:
            uc.hook_add(UC_HOOK_CODE, self._step)
        else:
            for a in (*self.redirect, *self.originals):
                uc.hook_add(UC_HOOK_CODE, self._step, begin=a, end=a)
        self.call(self.at('stock_sound'), 2, ready)
        self.said, self.locks = [], 0
        for a, v in ((0xb3b708, 0), (0xb3a450, 0), (0xb3a454, 100), (0xb3a5a4, 0x20), (0x9224e8, 0), (0xb3a5b8, 0)): self.w(a, v)

    def a(self, x): return x + self.g if x >= 0x89e5dc else x
    def w(self, x, v, n=4): self.uc.mem_write(self.a(x), (v & (1 << 8 * n) - 1).to_bytes(n, 'little'))
    def r(self, x, n=4): return int.from_bytes(self.rb(self.a(x), n), 'little')

    def _trap(self, uc, addr, size, user):
        name = self.imports.get(addr, '?')
        self.locks += name == 'pthread_mutex_lock'
        if name in ('pthread_mutex_lock', 'pthread_mutex_unlock', 'dbg_output'): r0 = 0
        elif name == '__errno_location': r0 = ERRNO
        elif name.startswith('AVD_'):
            if name in ('AVD_ControlAudio','AVD_Start'):
                self.decoder = (name, self.u32(uc.reg_read(self.A.UC_ARM_REG_R2)+4))
            r0 = OK
        else: return super()._trap(uc, addr, size, user)
        uc.reg_write(self.A.UC_ARM_REG_R0, r0)

    def _step(self, uc, pc, size, user):
        A = self.A
        if pc in self.originals: self.passing = self.originals[pc]; uc.reg_write(A.UC_ARM_REG_PC, self.passing | 1); return
        if pc >= HOOKS or pc < 0x50000: return
        lr = uc.reg_read(A.UC_ARM_REG_LR) & ~1
        if pc in self.redirect and self.passing != pc: uc.reg_write(A.UC_ARM_REG_PC, self.redirect[pc] | 1); return
        if self.passing == pc or (pc != self.last and lr == self.last):           # a function's entry, by a call
            self.passing = None
            args = [uc.reg_read(x) for x in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1)]
            self.said.append((pc, args[0], lr))
            if pc not in SOUND_OWN:
                self.last = lr
                uc.reg_write(A.UC_ARM_REG_R0, self.answer(pc, args) & 0xffffffff)
                uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR)); return
        self.last = pc + size

    def answer(self, pc, args):
        if pc == 0x101170:                                                         # the getter's original: the stream's attributes
            self.uc.mem_write(args[1], struct.pack('<HHIIII', 0x1100, 0, 0, CODING[args[0]], 6, 1)); return 0
        if pc == CORE: self.w(0x9224e8, args[0], 1)
        if pc == TELLS: self.told = struct.unpack('<2H', self.rb(args[0], 4))
        return 0

    def run(self, fn, *args):
        self.said, self.last, self.locks = [], -2, 0
        self.call(fn, *args)
        if self.unknown: fail('stock or the hooks called %s' % sorted(self.unknown)); self.unknown.clear()

    def entry(self, at, sub=NONE, index=0, type=0, kind=None):
        """One stream of the record as 0xfe9e4 writes it: where it comes from (1 the main path, 2 a SubPath with a clip of its own, 3 one in the
        main stream, 0xff absent), the SubPath's number (0x100 the main path, 0xffff absent), its type, and the stream's index."""
        kind = kind or {NONE: 0xff, MAIN: 1}.get(sub, 2)
        for off, v, n in ((0, kind, 4), (4, sub, 2), (6, type, 2), (8, 0x8000 if sub == NONE else 0, 2), (10, NONE if sub == NONE else index, 2)):
            self.w(at + off, v, n)

    def record(self, base, track, layer, sub=None, graphics=MAIN):
        """The film's video, this track, the menu and the subtitles; no secondary audio, no PiP. The number of the track's SubPath, or none."""
        sub = sub or {2: 3, 3: 4}.get(track, MAIN)
        for k in range(0, 0x78, 12): self.entry(base + k)
        self.entry(base, MAIN); self.entry(base + 0x18, sub, track, 5 if sub != MAIN else 0)
        self.entry(base + 0x48, graphics); self.entry(base + 0x54, graphics)
        if self.r(0xb3b708)==1: self.entry(base + 0x24, MAIN)   # authored commentary
        if layer: self.entry(base + 0x3c, 0, 0, 10, 3)
        return NONE if sub == MAIN else sub

    def start(self, track):
        """A START of this track, the only way 0x9224e8 is cleared first (0x10d3ec's caller stops all decoders)."""
        self.record(0xb3b674, track, False); self.w(0xb3b6f0, 0x00010001); self.w(0xb3a5c4, 5 if track > 1 else 0, 2); self.w(0x9224e8, 0, 1)
        self.run(0x10d3ec, 0, 0, 0)
        if 0x10ca08 not in self.calls(): fail('the START did not reach 0x10ca08')

    def change(self, old, new, layer=True, graphics=MAIN, sub=None):
        """The change from old to new in play; sub: old, a track of the disc, comes from a SubPath of the disc's own; graphics: where the
        subtitles and the menu come from."""
        was = self.record(0xb3b674, old, layer, sub, graphics); to = self.record(0xb3a498, new, layer, graphics=graphics)
        used = 1 if was != NONE else 2
        for a, v, n in ((0xb3b66c, was, 2), (0xb3a484, to, 2), (0xb3a486, 5 if to != NONE else 0, 2), (0xb3a5c4, 5 if was != NONE else 0, 2),
                        (0xb3a5b0, 0 if layer else NONE, 2), (0xb3a488, 0 if layer else NONE, 2), (0xb3a510, 2, 4), (0xb3a590, 0x10000000, 4),
                        (0xb3a744, 0x144, 4), (0xb3a750, 1, 4), (0xb3a754, 1 if layer else 2, 4), (0xb3a77c, 1, 4), (0xb3a550, 1, 4),
                        (0xb3a780, used, 4), (0xb3a554, used, 4)): self.w(a, v, n)
        self.run(0x115ebc)

    def calls(self): return [x[0] for x in self.said]
    def core(self): return self.r(0x9224e8, 1)
    def words(self): return self.r(0xb3a780), self.r(0xb3a554)
    def again(self): return (LAYER_STOPS in self.calls(), bool(self.r(0xb3a590) & 0x400000), SUBTITLES in self.calls(), MENU in self.calls())


GOES_ON, STOPS = (False,) * 4, (True, True, False, False)


def s_return(E, fire, layer):
    """Ours to the disc's TrueHD. Stock takes the empty PiP entry for one from "no SubPath" and stops the second channel, and with it the
    layer. With the hooks only the sound changes, Loader 1 stops, and the disc's track gets its decoder. Subtitles and menu go on in both."""
    for hooks in (False, True):
        x = E(hooks); x.start(2); x.change(2, 0, layer)
        fire('the picture, subtitles and menu', x.again(), GOES_ON if hooks else (True, layer, False, False))
        fire('the change, Loader 1, its writer', [x.calls().count(f) for f in (CHANGES, LOADER1_STOPS, WRITER1_STOPS)], [1, 1, 1])
        fire('the two words', x.words(), (2, 2)); fire('the second decoder', x.core(), 1)


def s_reserves(E, fire):
    """Ours to ours: as without the hooks, but no decoder that nothing feeds."""
    a, b = E(False), E(True)
    for x in (a, b): x.start(2); x.change(2, 3)
    for x in (a, b): fire('the picture', x.again(), GOES_ON); fire('Loader 1 starts anew', (x.words(), bool(x.r(0xb3a590) & 0x20000)), ((0, 0), True))
    fire('the second decoder', (a.core(), b.core()), (1, 0))


def s_pick(E, fire):
    """The disc's TrueHD to ours: the decoder that runs for the disc ends, none starts."""
    x = E(True); x.start(0); fire('for the disc', x.core(), 1)
    x.change(0, 2); fire('for ours', x.core(), 0); fire('the picture', x.again(), GOES_ON)


def s_disc_sub_path(E, fire):
    """The disc's own track on a SubPath ends: stock's way, with and without the hooks."""
    for hooks in (False, True):
        x = E(hooks); x.start(1); x.change(1, 0, sub=3); fire('hooks %s' % hooks, x.again(), STOPS)


def s_next_sub_path(E, fire):
    """The next SubPath also carries the subtitles and the menu shown: they start anew, as stock wants it. No playlist of ours has them there;
    the row holds the hook to "no SubPath"."""
    got = []
    for hooks in (False, True):
        x = E(hooks); x.start(2); x.change(2, 3, graphics=4); got.append((x.again(), x.words()))
    fire('with the hooks as without', got[1], got[0]); fire('subtitles and menu', got[0][0], (False, False, True, True))


def s_start(E, fire):
    """A START of each track, over and over: the second decoder runs for the disc's TrueHD alone."""
    x = E(True)
    for track, want in ((2, 0), (0, 1), (3, 0), (1, 0), (0, 1), (2, 0)): x.start(track); fire('track %d' % track, x.core(), want)
    x = E(False); x.start(2); fire('ours without the hooks', x.core(), 1)


def s_slide_show(E, fire):
    """The start call of a slide show's sound is one we do not note: the record names another track than the last start call."""
    x = E(True); x.start(2); x.record(0xb3b674, 0, False); x.w(0xb3b6f0, 0x00010001); x.w(0xb3a5c4, 2, 2)
    x.run(0x10bdf8, 1); fire('the disc\'s TrueHD', x.core(), 1)


def s_mixing(E, fire):
    """Another caller of 0x11e140 tells the output stage whether stock mixes, also while ours plays. It takes no lock of ours."""
    x = E(True); x.start(2); x.run(0x12614c); fire('the output stage', x.told, (0x32, 0)); fire('locks', x.locks, 0)
    x.w(0xb3b708, 1); x.run(0x12614c); fire('while stock mixes', x.told, (0x32, 2)); x.start(0); fire('and the disc\'s TrueHD', x.core(), 0)


def s_commentary(E, fire):
    """Stock 0x109578 selects the main decoder separately from the mixed commentary."""
    x = E(True)
    x.w(0xb3b708, 1)
    for coding, codec in ((0x80,11), (0x81,0), (0x84,17), (0x82,5), (0x85,14), (0x86,16), (0x83,6)):
        x.call(x.at('stock_coding'), coding)
        x.start(2)
        fire('main START', (x.decoder, x.core()), (('AVD_Start',codec),0))
        x.change(1,2,False)
        fire('main change', (x.decoder, x.core()), (('AVD_ControlAudio',codec),0))
        fire('secondary decoder unchanged', [ch for a,ch,_ in x.said if a == CHANGES], [0])


def s_other_calls(E, fire):
    """0x10fec8 at a START (0x1190e0) with the same record: the two words stay. It takes no lock of ours."""
    x = E(True); x.start(2); x.w(0xb3b66c, NONE, 2); x.w(0xb3a780, 1); x.w(0xb3a554, 1)
    for site in (0x1194ba, 0x1196a2, 0x1198ca, 0x119a0e, 0x119ada, 0x119c0c, 0x119d3e):
        x.said, x.last, x.locks = [], -2, 0
        x.uc.emu_start(site | 1, site + 4, count=2000)
        fire('at %#x' % site, (x.calls(), x.words(), x.locks), ([0x10fec8], (1, 1), 0))


def s_unknown(E, fire):
    """The feature is off, or no start call has come since the playlist was loaded: stock's way."""
    x = E(True, 0); x.start(2); fire('off: the decoder', x.core(), 1); x.change(2, 0); fire('off: the return', x.again(), STOPS)
    x = E(True); x.change(2, 0); fire('no start call: the return', x.again(), STOPS)


SOUND_ROWS = {'s_return_layer': lambda E, f: s_return(E, f, True), 's_return': lambda E, f: s_return(E, f, False), 's_reserves': s_reserves,
              's_pick': s_pick, 's_disc_sub_path': s_disc_sub_path, 's_next_sub_path': s_next_sub_path, 's_start': s_start,
              's_slide_show': s_slide_show, 's_mixing': s_mixing, 's_commentary': s_commentary, 's_other_calls': s_other_calls, 's_unknown': s_unknown}


def sound_case(row):
    def case(env):
        for ver, path in env['fws'].items():
            def fire(what, got, want):
                if got != want: fail('%s %s: %s, want %s' % (ver, what, got, want))
            SOUND_ROWS[row](lambda hooks, ready=1: Sound(ver, path, env['hooks'], env['manifest'], hooks, ready), fire)
        return 'ok'
    return case



class Disc(Sound):
    """Run the same selection on authored and composed lists. Stock parses
    both. Supply clip status and capabilities, trap AVL and Java at enqueue."""
    trace_calls = False
    sites = tuple('ub_hook_aud_' + x for x in 'list count rows sub attr pce_change pb set mm play'.split())

    def _step(self, uc, pc, size, user):
        if pc in self.originals:
            self.passing = self.originals[pc]
            uc.reg_write(self.A.UC_ARM_REG_PC, self.passing | 1)
        elif pc == self.passing:
            self.passing = None
        else:
            uc.reg_write(self.A.UC_ARM_REG_PC, self.redirect[pc] | 1)

    def __init__(self, env, ver, hooks):
        super().__init__(ver, env['fws'][ver], env['hooks'], env['manifest'], hooks)
        self.hooks, self.L = hooks, Loader(self, env['host'], ver)
        self.mm, self.java, self.avl, self.ints = [], [], [], []
        self.delayed = False
        OTHER = ORIGINAL + 0x80
        self.uc.mem_write(OTHER, b'\x70\x47'*8)
        A = self.A
        def ret(v):
            def f(uc, a, s, u): uc.reg_write(A.UC_ARM_REG_R0, v & 0xffffffff); uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
            return f
        def fn(h):
            def f(uc, a, s, u):
                r = [uc.reg_read(x) for x in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)]
                uc.reg_write(A.UC_ARM_REG_R0, (h(*r) or 0) & 0xffffffff); uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
            return f
        for a in (0xd1c7c, 0xe9fe0, 0xa3024, 0x1710c0, 0x17d068, 0x260bb0, 0x89be4, 0xb6f04): self.at_(a, ret(0))
        for a in (0xb8c28, 0xc28c8, 0xbe978):self.at_(a,ret(0))
        self.at_(0xb8c08, fn(lambda p, *_: self.uc.mem_write(p, bytes(24))))
        self.at_(0xb52f4, ret(1)); self.at_(0xb7414, ret(0))
        self.at_(0xf8150, fn(self.avl_change))
        self.at_(0xbfae0, fn(lambda pi,p,*_: self.w32(p,0)))
        self.at_(0xc1470,ret(0)); self.at_(0xb8dec,ret(0));self.w(0x8af14c,0)
        self.w(0x8af82c,0);self.retry=0
        # One parsed playlist, supported output, no clip error. Observe real AVL requests and Java events.
        self.at_(0xf1440, fn(self.table))
        self.at_(0xc4bc0, ret(1))
        self.at_(0xc25b4, fn(lambda out,*_:self.w32(out,0)))
        self.at_(0x96784, ret(0))
        self.at_(0xbf398, ret(1))
        self.at_(0xbfdec, ret(1))
        self.at_(0xc5430, ret(0))
        self.at_(0xa2fa8, ret(0))
        self.at_(0xea888, ret(0))
        self.w(0xb35b98, 0x00080000)
        self.at_(0x187990, fn(lambda b, p, v, *_: self.ints.append(v)))
        self.at_(0x187854, fn(self.queued))
        self.at_(OTHER, fn(self.other))
        self.at_(0x25cb98, fn(lambda rc, *_: rc))
        self.w(0xb35b20,1); self.w(0xb35b54,255); self.w(0x89e5ac,0xffffffff); self.w(0x89e5b0,0xffffffff)
        self.at_(OTHER+8, fn(self.play_info))
        self.w(0xb35a60, OTHER+9)
        self.w(0xb35a64, 0)
        self.w(0x89e594, 6)
        self.w(0xb35b5c, 0x00656e67)
        self.w(0x89e5a0, 2)
        self.w(0x89e5a4, 1)
        self.w(0xadfc68, 1)
        self.w(0xadfc6c, 5)
        self.w(0x89ef70, 2, 1); self.w(0xaf5948, 2); self.w(0xb35a8c, OTHER | 1); self.w(0xb35a94, 0x175755)
        self.w(0xb35b58, 0xffffffff)                                # the player decodes every sound
        self.w(0xb35b30, 0)
        self.w(0xb35b34, 0)                    # PSR5, PSR6 as the queue snapshot reads them

    def a(self, x): return x + self.g if x >= 0x89e000 else x

    def table(self, core, pl, out, *_):
        assert pl == self.pl
        self.w32(out, self.obj)

    def load(self, pl, fixture):
        _, original, composed, _ = fixture
        self.pl = pl
        self.L.host.reset(90000, 0)
        self.L.host.disc({'BDMV/PLAYLIST/%05d.mpls' % pl: composed if self.hooks else original})
        rc, self.obj, table = self.L.mpls('%05d' % pl)
        assert not rc, hex(rc)
        self.scratch = self.alloc(0x1000)
        self.w(0x89e5a8, pl)
        if self.hooks:
            raw = self.alloc(len(original))
            self.uc.mem_write(raw, original)
            assert self.call(self.at('stock_playlist'), pl, raw, len(original)) < 4
        self.start(pl)

    def select(self, stream):
        self.call(self.at('stock_permit'), self.r(0x8b788c), stream)
        rc = self.change(3, stream)
        self.call(self.at('stock_permit'), 0, 0)
        return rc

    def at_(self, a, f):
        from unicorn import UC_HOOK_CODE
        self.uc.hook_add(UC_HOOK_CODE, f, begin=a, end=a)

    def _trap(self, uc, addr, size, user):
        if self.imports.get(addr, '?') in ('pthread_mutex_trylock','pthread_mutex_lock', 'pthread_mutex_unlock', 'pthread_cond_signal', 'dbg_output', 'fprintf', 'fwrite', 'fputc'):
            uc.reg_write(self.A.UC_ARM_REG_R0, 0); return
        super()._trap(uc, addr, size, user)

    def avl_change(self, handle,p,*_):
        v=struct.unpack('<7h',self.rb(p,14));self.avl.append((v[1],v[3]));return self.retry

    def queued(self, *_):
        if self.ints[2] == 2:
            assert self.ints[3]&255==self.psr1(),(self.ints,self.psr1())
            self.java.append(self.ints[3])
        elif self.ints[2] in (11,): self.java.append(('second',) + tuple(self.ints[3:5]))
        self.ints = []; return 0

    def play_info(self, pl, p, *_):
        self.info = (self.u32(p+0x2f0), self.rb(p+0x56,3), self.rb(p+0x98,3), self.u32(p+0x9c))

    def other(self, t, v, lang, coding):
        self.notice = (t, v, lang, coding)
        if t == 2:
            self.mm.append(v & 0xff)
            self.declared = lang, coding & 0xffffff
        return 0

    def drain(self):
        if self.delayed: return
        while self.r(0x8af14c):
            e=self.r(0x8af14c);assert self.u32(e)==0x400000
            self.call(0xaedac,e);self.w(0x8af14c,self.u32(e+0xf4))

    def events(self):
        out, self.java = self.java, []; return out

    def psr1(self): return self.r(0xb35b20, 1)

    def read(self, pce):
        self.w32(self.scratch + 0x200, 0xdeadbeef)
        rc = self.call(0x8c180, pce, 1, self.scratch + 0x200)
        return rc, self.u32(self.scratch + 0x200) & 0xff

    def second(self, pce):
        self.w32(self.scratch + 0x200, 0xdeadbeef)
        rc = self.call(0x8c180, pce, 14, self.scratch + 0x200)
        return rc, self.u32(self.scratch + 0x200)

    def ask_second(self, pce, on, m): rc = self.call(0x8b7e8, pce, 2, 0xffffffff, on, m, 2); self.drain(); return rc

    def java_subpath(self, pl, i):
        for k in range(11): self.w(0xadfcc8 + k, 0, 1)
        q, c = self.scratch + 0x300, self.scratch + 0x340
        self.uc.mem_write(q, struct.pack('<HHBBHIIhhh', 0, 0, 1, 0x32, 0, 0, 0, pl, -1, i))
        self.uc.mem_write(c, struct.pack('<IIII', 0x100, 0, 0, 0))
        rc = self.call(0x25e050, q, c); row = struct.unpack('<h', self.rb(q + 2, 2))[0]
        return rc, row >= 0 and self.rb(self.r(0xadfce0 + 4 * row), 2).hex()

    def change(self, pce, s):
        rc = self.call(0x8b18c, pce, s)
        self.drain()
        return rc

    def start(self, pl, pi=0):
        """stock's choice as a playlist (or its next PlayItem) starts, then what it writes and posts"""
        assert self.r(0x89e5a8)==pl; self.w(0x8af82c,pi); where, out, fl = self.scratch + 0x240, self.scratch + 0x280, self.scratch + 0x2c0
        self.uc.mem_write(where, struct.pack('<4I', 0, 0, pi, 0))
        self.uc.mem_write(out, b'\0' * 64)
        self.uc.mem_write(fl, b'\0' * 16)
        rc = self.call(0xab714, pl, where, out)
        assert not rc, (self.hooks,pl,hex(rc),self.unknown,self.player_count(),self.r(0x89e5a8))
        self.call(0xc51a4, self.r(0x89e5a8), 1, pi, 0, fl)
        a = self.u32(out); second = self.scratch + 0x2d0; self.w32(second, 0xff)       # stock's next choice of the same start (0xa927c)
        assert not self.call(0xac460, pl, where, 1, a, a, second)
        self.call(0xc5030,a,0,0,self.u32(second),0,0,0,0,0,0)
        self.call(0xa6c60, fl, out)
        if self.u32(second) & 0xff != self.r(0xb35b54, 1):
            self.w(0xb35b54, self.u32(second), 1)
            self.call(0xb3658, 11)
        self.drain()

    def java_list(self, pl, pi=0):
        """the audio part of the PlayItem record Java's title information is built from (stock's SI library)"""
        for k in range(11): self.w(0xadfcc8 + k, 0, 1)
        q, c = self.scratch + 0x300, self.scratch + 0x340
        self.uc.mem_write(q, struct.pack('<HHBBHIIhhh', 0, 0, 0, 0x31, 0, 0, 0, pl, pi, 0))
        self.uc.mem_write(c, struct.pack('<IIII', 0x100, 0, 0, 0))
        rc = self.call(0x25e89c, q, c)
        if rc: return hex(rc), 0, ()
        rec = self.r(0xadfce0 + 4 * struct.unpack('<h', self.rb(q + 2, 2))[0])
        if not HEAP <= rec < HEAP + HEAP_SIZE: raise RuntimeError('SI record %#x q %s c %s flags %s' % (rec, self.rb(q, 24).hex(), self.rb(c, 16).hex(), self.rb(self.a(0xadfcc8), 11).hex()))
        n = self.rb(rec + 0x3d, 1)[0]; p = self.u32(rec + 0x48)
        if n and not HEAP <= p < HEAP + HEAP_SIZE: raise RuntimeError('SI rec %s' % self.rb(rec, 0x5c).hex())
        return rc, n, tuple(self.rb(p + 0xe * i, 0xe) for i in range(min(n, 32)))

    def player_count(self, pi=0):
        b = self.scratch + 0x2e0
        assert not self.call(0xc51a4, self.pl, 1, pi, 0, b)
        return self.rb(b, 8)[1]

class Film(Disc):
    """The native selection, SI, save and playback records for one film."""
    def _trap(self, uc, addr, size, user):
        if self.imports.get(addr) in ('printf', 'putchar', 'pthread_self'):
            uc.reg_write(self.A.UC_ARM_REG_R0, 0)
            return
        super()._trap(uc, addr, size, user)

    def avl_change(self, handle, p, *_):
        self.avl.append(struct.unpack('<7h', self.rb(p, 14)))
        return self.retry

    def queued(self, *_):
        if self.ints[2] not in (2, 11):
            self.java.append(('other', self.ints[2], *self.ints[3:5]))
        return super().queued(*_)

    def snapshot(self):
        p = self.scratch + 0x800
        self.call(0xb7540, 0, p)
        result = (self.read(1), self.read(2), self.second(1), self.second(2), self.r(0x8b788c),
                  self.r(0x8b789c), self.r(0x8b7898), self.rb(p, 14).hex(), self.events(), self.avl[:], self.mm[:])
        self.avl.clear()
        self.mm.clear()
        return result

    def bulk(self, op):
        for i in range(11):
            self.w(0xadfcc8 + i, 0, 1)
        q, c = self.scratch + 0x300, self.scratch + 0x340
        self.uc.mem_write(q, struct.pack('<HHBBHIIhhh', 0, 0, 0, op, 0, 0, 0, self.pl, -1, -1))
        self.uc.mem_write(c, struct.pack('<IIII', 0x100, 0, 0, 0))
        rc = self.call({0x31: 0x25e89c, 0x32: 0x25e050, 0x37: 0x25da2c}[op], q, c)
        key = struct.unpack('<h', self.rb(q + 2, 2))[0]
        if rc or key < 0:
            return hex(rc), key
        p, n = self.r(0xadfce0 + 4*key), self.r(0xadfc9c + 4*key)
        if not HEAP <= p < HEAP + HEAP_SIZE or n > 1000:
            raise RuntimeError('invalid SI result')
        if op == 0x31:
            return rc, n, tuple(self.rb(p + 92*i + 61, 1)[0] for i in range(n))
        stride = 8 if op == 0x32 else 20
        return rc, n, tuple(self.rb(p + stride*i, 4).hex() for i in range(n))

    def save(self):
        a, b = self.alloc(0x5400), self.alloc(0x5400)
        return self.call(0x8f3d8, 3, a), self.call(0x9a83c, 3, b), self.u32(a+12)&255, self.u32(b+12)&255

    def resume(self, n):
        self.w(0x89e594, 5)
        image = [0] * (0x52d8 // 4)
        image[1], image[6], image[14], image[15], image[16], image[31] = n, self.pl, 255, 0xffffffff, 0x656e67, 0x80000
        rc = self.call(0x8f4c4, 3, 0, 0, 0, *image)
        self.w(0x89e594, 6)
        return rc, self.psr1()

    def observations(self):
        result = [('start', self.snapshot(), self.bulk(0x31), self.bulk(0x32), self.bulk(0x37))]
        rc, parts, tracks = result[0][2]
        assert not rc and parts and len(set(tracks)) == 1
        n, last = tracks[0], parts-1
        def step(name, fn, *args):
            result.append((name, fn(*args), self.snapshot()))
        step('disc', self.change, 3, n)
        step('pick', self.select, n+1)
        step('prog', self.change, 2, 1)
        step('edit', self.select, n+2)
        step('seamless', self.call, 0xa5358)
        step('jump', self.start, 1, last)
        step('save', self.save)
        self.w(0x89e594, 7)
        step('paused-return', self.select, 1)
        self.w(0x89e594, 6)
        step('play', self.start, 1, 0)
        step('pick2', self.select, n+1)
        step('viewer', self.change, 3, n)
        step('pick3', self.select, n+2)
        step('end-return', self.select, n)
        self.w(0xaf5948, 1)
        self.w(0x89e594, 5)
        step('stopped', self.change, 1, 2)
        step('restore', self.resume, n)
        self.w(0xaf5948, 2)
        step('restart', self.start, 1)
        return result

    def setup(self, k, first=0):
        # Enter the real count call with the setup caller's LR, then register
        # the rows with stock 1.82/1.85 0xb9476. Read them back at 0x100a18.
        p, sp, A = self.scratch + 0x800, STACK - 0x2000, self.A
        self.call(0x100814)
        for path in (first, first+1):
            for item in range(5):
                self.uc.mem_write(p, struct.pack('<II', path, item) + bytes(60))
                assert not self.call(0x100194, 5, 0, p)
        self.call(0x100700)
        self.w32(sp, p)
        for reg, value in zip((A.UC_ARM_REG_SP, A.UC_ARM_REG_LR, A.UC_ARM_REG_R0, A.UC_ARM_REG_R1,
                               A.UC_ARM_REG_R2, A.UC_ARM_REG_R3), (sp, 0xb9453, 1, 1, k, 0)):
            self.uc.reg_write(reg, value)
        self.uc.emu_start(0xc0751, 0xb9452, count=200000)
        assert self.uc.reg_read(A.UC_ARM_REG_PC) == 0xb9452 and not self.uc.reg_read(A.UC_ARM_REG_R0)
        self.w32(sp+0x14, 1)
        self.w32(sp+0x18, p)
        self.w32(sp+0x1c, k)
        self.uc.reg_write(A.UC_ARM_REG_R10, sp+0x80)
        self.uc.reg_write(A.UC_ARM_REG_R11, sp+0x200)
        self.uc.emu_start(0xb9477, 0xb948c, count=900000)
        assert self.uc.reg_read(A.UC_ARM_REG_PC) == 0xb948c
        return [i for i in range(32) if not self.call(0x100a18, 1, i, p+32, p+36, p+40, p+44)]


def served(env, first_only=False):
    """255 disc playlists with equal audio counts must compose and answer exactly as recorded.
    Per playlist: SHA256.mpls, .composed (the composition, first name 90000) and .1.82/.1.85
    (repr of the 17 observations with the hooks that made the recording)."""
    from concurrent.futures import ProcessPoolExecutor
    if 'UB820_AUDIO_SERVED' not in os.environ:
        return 'missing release fixtures (incomplete)'
    files = sorted(Path(os.environ['UB820_AUDIO_SERVED']).glob('*.mpls'))
    if len(files) != 255 or not __debug__:
        raise RuntimeError('need 255 release fixtures and enabled assertions')
    payload = next(line for line in Path('generated/payloads.c').read_text().splitlines()
                   if ' external_subtitles_precision_source_elf[]={' in line)
    blob = bytes.fromhex(payload.split('{')[1].split('}')[0].replace('0x','').replace(',',''))
    # The short mutation target runs the freshly compiled hooks. The complete
    # comparison uses the linked payload emitted by the production build.
    if first_only:
        compare_release(env, files[:1])
        return 'first release fixture'
    # Independent players and IFO folders. Every shard runs both firmware
    # images and every assertion, including the complete ARM composition.
    linked = dict(fws=env['fws'], manifest=env['manifest'], hooks=((HOOKS, blob), (HOOKS + 0x40000, env['hooks'])))
    jobs = int(os.environ.get('UB820_SERVED_JOBS', '1'))
    with ProcessPoolExecutor(jobs) as pool:
        shards = [pool.submit(release_batch, linked, files[i::jobs], sys.argv[2]) for i in range(jobs)]
        assert sum(job.result() for job in shards) == 255
    return '255 release compositions and 17 answers each on 1.82 and 1.85'


def release_batch(linked, files, host_so):
    import tempfile
    with tempfile.TemporaryDirectory() as disc:
        compare_release(dict(linked, host=Host(host_so, disc)), files)
    return len(files)


def compare_release(linked, files):
    import gc
    before = len(fails)
    for path in files:
        original = path.read_bytes()
        assert hashlib.sha256(original).hexdigest() == path.stem
        expected = path.with_suffix('.composed').read_bytes()
        for ver in linked['fws']:
            film = Film(linked, ver, True)
            film.reset_heap()
            raw, parsed = film.alloc(len(original)), film.alloc(0x2000)
            out, size = film.alloc(614400), film.alloc(4)
            film.uc.mem_write(raw, original)
            assert not film.call(film.at('ub_clip_mpls_parse'), raw, len(original), parsed)
            assert not film.call(film.at('ub_clip_mpls_compose'), raw, parsed, 90000, out, 614400, size)
            assert film.u32(size) == len(expected) and film.rb(out, len(expected)) == expected, path.stem
            film.load(1, (None, original, expected, 90000))
            answers = film.observations()
            assert not film.unknown and len(answers) == 17, (ver, path.stem, film.unknown)
            assert repr(answers) == path.with_suffix('.'+ver).read_text(), (ver, path.stem)
            del film
        assert len(fails) == before, fails[before:]
        gc.collect()


def picture(env):
    if not __debug__:
        raise RuntimeError('picture requires enabled assertions')
    for ver in env['fws']:
        for index in (7,8):
            for file_first in (True, False):
                h, o = (Film(env, ver, flag) for flag in (True, False))
                for w in h,o:
                    w.load(1,env['syn'][index])
                def second(w, who, on):
                    w.w(0xaf5948,who if who < 3 else 2)
                    rc = w.call(0x8b7e8,who,on,1,2,0xffffffff,2)
                    w.drain()
                    if index == 8:
                        rc = (rc, w.ask_second(who,on,1))
                    w.w(0xaf5948,2)
                    return rc, w.second(1), w.r(0x8b789c), w.r(0x8b7898)
                for w in h,o:
                    assert not w.change(3,2)
                if file_first:
                    assert not h.select(4)
                assert second(h,3,1) == second(o,3,1)
                if not file_first:
                    assert not h.select(4)
                seen = set()
                for k in (0,1,2,4):
                    for w in h,o:
                        w.start(1,k)
                    assert h.setup(k,1) == list(range(5))
                    for who in (1,2,3):
                        for on in (0,1):
                            state = second(h,who,on)
                            assert state == second(o,who,on), (ver,k,who,on)
                            seen.add(state[2:])
                            assert h.r(0x8b788c) == 4
                assert any(pic == 1 for pic, audio in seen), seen
                assert any(audio == 1 for pic, audio in seen) == (index == 8), (index,seen)
                assert not h.select(5) and not h.select(1) and h.r(0x8b788c) == 1
                assert not h.unknown and not o.unknown
    return 'in-stream picture with and without commentary, both orders'


def stopped_audio(env):
    """From the last authored number the MM walk must skip every extra row, even after STOP."""
    if not __debug__:
        raise RuntimeError('stopped_audio requires enabled assertions')
    for ver in env['fws']:
        for k, last in ((0,6), (1,2)):
            for hooks in (False, True):
                w = Film(env,ver,hooks)
                w.load(1,env['syn'][6])
                w.start(1,k)
                assert not w.change(3,last) and w.psr1() == last
                w.w(0x89e594,5)
                for x in range(last+1, 9 if hooks else last+1):
                    assert w.change(3,x) == 0xb0010006 and w.psr1() == last, (ver,k,x,w.psr1())
                assert not w.change(3,1) and w.psr1() == 1
                for who in (1,2):
                    w.w(0xaf5948,who)
                    assert not w.change(who,7) and w.psr1() == 7
                assert not w.unknown
    return 'stopped viewer skips padding and reserves, programs set next language'


def film_parts(env):
    if not __debug__:
        raise RuntimeError('film_parts requires enabled assertions')
    for ver in env['fws']:
        h, o = (Film(env, ver, flag) for flag in (True, False))
        for w in h, o:
            w.load(1, env['syn'][6])
        assert h.bulk(0x31) == o.bulk(0x31) == (0, 5, (6, 2, 0, 6, 0))
        for k, n in enumerate((6, 2, 0, 6, 0)):
            for w in h, o:
                w.start(1, k)
            assert h.java_list(1,k) == o.java_list(1,k)
            for kind, a, b in ((1,k,0), (2,k,0), (3,k*140000,0)):
                def count(w):
                    rc = w.call(0xc51a4,1,kind,a,b,w.scratch)
                    return rc, w.rb(w.scratch+1,1) if not rc else None
                assert count(o) == count(h), (ver,k,kind)
            for row in (0, n, 6):
                def lookup(w):
                    return w.call(0xc51bc,1,1,k,0,1,row,w.scratch)
                assert lookup(h) == lookup(o), (ver,k,row)
            for who in (1,2):
                for x in (n+1, 0x80000007):
                    assert h.change(who,x) == o.change(who,x), (ver,k,who,x)
            if n:
                assert h.change(3,n+1) == 0xb0010006
        # Mark 6 names item 1, and film time 4s is also in item 1.
        for kind, a, b in ((2,6,0), (3,180000,0)):
            for w in h,o:
                assert not w.call(0xc51a4,1,kind,a,b,w.scratch)
                assert w.rb(w.scratch+1,1)[0] == 2, (ver,kind,w.rb(w.scratch+1,1))
        h.start(1,1)
        # 0x98fe4 reads two counts. Check the first at its actual return
        # and the later copy into the MM record independently.
        totals = []
        def counted(uc, pc, size, user):
            ptr = h.u32(uc.reg_read(h.A.UC_ARM_REG_SP))
            totals.append(h.rb(ptr+1,1)[0])
        h.at_(0x99020, counted)
        assert not h.call(0x98fe4,3,1,1,h.scratch)
        assert totals == [8] and h.rb(h.scratch+10,1)[0] == 8, (ver,totals)
        h.start(1,2)
        # Querying another part cannot determine the table to register.
        assert h.player_count(0) == 6 and not h.setup(2) and h.r(0x8b788c) == 0
        for caller in (2,3):
            assert not h.call(0x98fe4,caller,1,2,h.scratch)
            assert not h.rb(h.scratch+10,1)[0] and h.rb(h.scratch+6,3) == bytes(3)
        for current in (0,255):
            h.w(0x8b788c,current)
            assert h.change(3,1) == 0xb0010002
        h.start(1,0)
        assert not h.select(7)
        h.start(1,2)
        assert h.setup(2) == list(range(8)) and h.r(0x8b788c) == 7
        assert not h.change(3,1) and not h.select(8)
        assert h.r(0x8b788c) == 8
        for w in h,o:
            w.w(0xaf5948,1)
            w.w(0x89e594,5)
        assert h.change(1,5) == o.change(1,5) == 0
        assert h.psr1() == o.psr1() == 5
        assert not h.unknown and not o.unknown
    return '6/2/0/6/0 authored choices, setup, USB and STOP'


def disc_tracks(env):
    if not __debug__:
        raise RuntimeError('disc_tracks requires enabled assertions')
    try:
        return compare_tracks(env)
    except AssertionError as error:
        import traceback
        frame = traceback.extract_tb(error.__traceback__)[-1]
        fail('line %d %s %s' % (frame.lineno, frame.line, error))
        return 'mismatch'

def compare_tracks(env):
    for ver in env['fws']:
        h, o = (Disc(env, ver, flag) for flag in (True, False))
        def check(action, output):
            for who in (1, 2):
                assert h.read(who) == o.read(who) and h.second(who) == o.second(who), (action, who)
            events = o.events()
            for e in h.events():
                if events and events[0] == e:
                    events.pop(0)
                else:
                    assert e == o.psr1(), (action, e)
            assert not events and not h.unknown and not o.unknown, (action, events, h.unknown, o.unknown)
            assert h.r(0x8b788c) == output, (action, h.r(0x8b788c), output)
            assert h.r(0x8b7898) == o.r(0x8b7898), action
            assert [b for a,b in h.avl if b != -2] == [b for a,b in o.avl if b != -2], action
            if h.mm:
                assert h.mm[-1] == output, (action,h.mm)
            h.avl.clear(); o.avl.clear(); h.mm.clear()

        def load(i):
            for w in h,o:
                w.load(i+1, env['syn'][i])
            check('load', o.psr1())
            assert h.player_count() == o.player_count()+2
            assert h.java_list(i+1) == o.java_list(i+1)
            for k in range(4):
                assert h.java_subpath(i+1,k) == o.java_subpath(i+1,k)
            for w in h,o:
                assert not w.call(0x98fe4,2,i+1,0,w.scratch)
            assert h.rb(h.scratch+10,1) == o.rb(o.scratch+10,1)

        load(5)
        for w in h,o:
            assert not w.change(3,2) and not w.ask_second(2,1,1)
        check('commentary',2)
        assert h.second(2)[1] & 255 == 1
        assert h.change(3,7)==0xb0010006
        for x in (7, 0x80000008):
            assert h.change(2,x) == o.change(2,x)
        check('absent',2)
        assert not h.select(7) and h.mm==[7] and h.avl==[(6,-2)]
        check('external',7)
        assert not h.change(3,7) and not h.avl
        assert h.declared == (0x756e64,0x010383)
        for w in h,o:
            w.uc.mem_write(w.scratch, struct.pack('<4I',4,1,0xffffff,0))
            w.call(0xad808,w.scratch)
        assert h.notice == o.notice
        h.w32(h.scratch,6)
        h.call(0xae158,6,h.scratch)
        assert h.info == (7,b'\x83\x03\x01',b'\x83\x03\x01',0x756e64)
        for w in h,o:
            assert not w.change(2,5)
        check('held',7)
        assert h.second(2)[1] & 255 == 255 and not h.select(8)
        check('edit',8)
        for w in h,o:
            w.start(6,1)
        check('part',8)
        for w in h,o:
            assert not w.change(2,2)
        check('program',8)
        h.retry = 2
        assert h.select(2) and h.r(0x8b788c)==8
        h.retry = 0
        # The return was already sent when the viewer paused.
        for w in h,o:
            w.w(0x89e594,7)
        assert h.select(2) == o.change(3,2) == 0
        check('paused Off',2)
        for w in h,o:
            w.w(0x89e594,6)
        assert not h.select(7)
        check('reselect',7)
        for w in h,o:
            w.delayed = True
            assert not w.change(2,5) and not w.change(2,2)
            w.delayed = False
            w.drain()
        check('two requests',7)
        load(4)
        assert h.psr1()==2
        load(0)
        assert h.psr1()==1
        # Stopped SetStream selects the next title's language after a one-track bonus.
        for w in h,o:
            w.w(0xaf5948,1)
            w.w(0x89e594,5)
        assert h.change(1,3) == o.change(1,3) == 0
        check('stopped SetStream',1)
        for w in h,o:
            w.w(0x89e594,6)
            w.w(0xaf5948,2)
        load(5)
        assert h.psr1()==3
    return 'disc selection and physical output'

def case_refusals(env):
    """ABORT makes Loader 1 repeat the same request at once (so the read hook answers it only for a real stop); any other error
    stops Loader 1 until its next event (the read hook's ERROR): both read from each firmware's own bytes."""
    import re
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    for ver, L in env['loaders'].items():
        for what, a, rx in STOCK_REACTIONS:
            ins = next(md.disasm(L.st.rb(a, 4), a, 1), None)
            txt = '%s %s' % (ins.mnemonic, ins.op_str) if ins else '?'
            if not re.match(rx, txt):
                fail('%s %#x reads "%s", want %s (%s)' % (ver, a, txt, rx, what))
    return '%d instructions of LoaderReadMedia\'s ABORT and error reactions on 1.82 and 1.85' % len(STOCK_REACTIONS)


CASES = (('synthetic', case_synthetic), ('corpus', case_corpus), ('controls', case_controls),
         ('picture', picture), ('stopped_audio', stopped_audio), ('film_parts', film_parts), ('served_first', lambda e: served(e, True)), ('served', served), ('disc_tracks', disc_tracks), ('loader_reads', case_loader_reads), ('change_loop', case_change_loop), ('refusals', case_refusals), *((row, sound_case(row)) for row in SOUND_ROWS))


def main():
    clip_test, host_so, work = sys.argv[1], sys.argv[2], Path(sys.argv[4])
    fws = {'1.82': Path(sys.argv[5]) / 'apl_bdv', '1.85': Path(sys.argv[6]) / 'apl_bdv'}
    want = [c for c in (os.environ.get('UB820_TEST_CASE') or '').split(',') if c]
    failfast = os.environ.get('UB820_TEST_FAILFAST') == '1'
    if any(c not in dict(CASES) for c in want):
        print('FAIL clip_stock_parse: the filter names no case of this test: %s' % ','.join(want))
        return 1
    work.mkdir(parents=True, exist_ok=True)
    dump = subprocess.run([clip_test, '--dump', str(work)], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if dump.returncode:
        print('FAIL clip_stock_parse: clip_test --dump: ' + dump.stdout[-2000:] + dump.stderr[-2000:])
        return 1
    syn, clpis = [], []
    for line in dump.stdout.splitlines():
        f = line.split()
        if f[0].startswith('syn'):
            syn.append((f[0], int(f[4])))
        elif f[0] == 'clpi':
            clpis.append((f[1], int(f[2]), *map(int, f[3:7])))
    if len(syn) != 9 or len(clpis) < 6:
        print('FAIL clip_stock_parse: the dump named %d playlists and %d clips' % (len(syn), len(clpis)))
        return 1
    disc = work / 'disc'
    disc.mkdir(exist_ok=True)
    host = Host(host_so, disc)
    env = {'clip_test': clip_test, 'work': work, 'clpis': clpis, 'corpus': corpus_files(sys.argv[7:]),
           'syn': [(n, (work / (n + '.mpls')).read_bytes(), (work / (n + '.composed')).read_bytes(), first) for n, first in syn]}
    env['loaders'] = {ver: Loader(Stock(path), host, ver) for ver, path in fws.items()}
    env['host'], env['fws'], env['hooks'] = host, fws, sys.argv[3]
    env['manifest'] = json.loads((next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file()) / 'hosts/bdv/precision_source_hooks.json').read_text())
    said = []
    for name, fn in CASES:
        if want and name not in want:
            continue
        CASE[0] = name
        before = len(fails)
        said.append('%s: %s' % (name, fn(env)))
        for ver, L in env['loaders'].items():
            if L.st.unknown:
                fail('%s: stock called imports the test does not model: %s' % (ver, sorted(L.st.unknown)))
                L.st.unknown.clear()
        if len(fails) > before and failfast:
            break
    if fails:
        print('clip_stock_parse FAILED: %d problems' % len(fails))
        return 1
    print('clip_stock_parse passed: stock 1.82 and 1.85 load through their own IFO readers with Helper\'s IFO open and size hooks; '
          + '; '.join(said))
    return 0


if __name__ == '__main__':
    sys.exit(main())
