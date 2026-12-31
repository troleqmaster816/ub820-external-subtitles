"""audio_walk: External Audio's whole chain through the viewer's ordinary and unlikely evenings, in virtual time (walk.c, sched.c).

A walk is one evening: picks, jumps, pauses, a stick that stands still or is pulled, a decoder that dies. The real reader, I/O worker,
controller, engage, page client and decoder child play it against a modelled stick and stock's side. The directed walks (WALKS) each hold
one rule; the random ones hold what must be true whatever the order (judge). Every track is generated here; nothing private is read.

  python3 tests/features/audio/walk/walk.py                    from source/: directed walks, then the fixed seeds
  python3 tests/features/audio/walk/walk.py --seeds 1-3000 --jobs 14 --kind wide      a larger series, on any Linux machine
  python3 tests/features/audio/walk/walk.py --show 17          one random walk, everything it printed (--show NAME: a directed one)

It needs gcc, ffmpeg and mkvmerge, and the pinned FFmpeg libraries (third_party/ffmpeg/build.py host; --ffmpeg PREFIX names them).
UB820_TEST_CASE selects directed walks by name, and "random"."""
import argparse, collections, concurrent.futures, hashlib, os, random, re, shutil, struct, subprocess, sys, tempfile
from pathlib import Path

HERE = 'tests/features/audio/walk'
SOURCES = [f'{HERE}/{n}.c' for n in ('walk', 'engage', 'page', 'decoder', 'sched')] + '''
 hosts/bdv/audio_host.c hosts/bdv/audio_ctl.c platform/supervisor/engage_bus.c platform/supervisor/audmem.c
 tests/platform/supervisor/engage_audio_stubs.c platform/supervisor/system.c platform/supervisor/config.c platform/bus/json.c
 platform/bus/server.c platform/bus/dirs.c platform/bus/blob_reap.c platform/bus/blob.c platform/bus/report.c platform/store/storage_set.c
 features/audio/clip/geometry.c features/audio/clip/grammar.c features/audio/clip/mpls.c features/audio/clip/clpi.c features/audio/clip/ts.c
 features/audio/format/cbr.c features/audio/format/lpcm.c features/audio/format/frame.c features/audio/format/silence.c
 features/audio/format/qual.c features/audio/model/damage.c features/audio/model/identity.c platform/store/volume.c platform/store/ident.c
 platform/os/fs.c platform/os/sys.c features/subtitles/helper/disc_id.c platform/bus/client.c platform/bus/link.c platform/bus/sys.c'''.split()
WRAPPED = ('clock_gettime nanosleep poll connect recvmsg pthread_mutex_lock pthread_create pthread_detach pthread_join kill waitpid malloc').split()


def build(out, ffmpeg, jobs):
    """The walk program from the sources of the current directory (source/)."""
    flags = ['-std=gnu11', '-O2', '-g', '-Wall', '-Wno-unused-function', '-Werror', '-U_FORTIFY_SOURCE', '-DUB_HOST_TEST', '-DUB_BUS_ROOT="bus"',
             '-pthread', f'-I{ffmpeg}/include', '-I.', '-Igenerated', '-ffunction-sections', '-fdata-sections']
    cc = (['ccache'] if shutil.which('ccache') else []) + ['gcc']
    objects = [f'{out}.{i}.o' for i in range(len(SOURCES))]
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for r in pool.map(lambda p: subprocess.run([*cc, *flags, '-c', p[0], '-o', p[1]], capture_output=True, text=True), zip(SOURCES, objects)):
            if r.returncode: sys.exit('audio_walk BUILD FAILED\n' + r.stderr[-4000:])
    subprocess.run(['gcc', '-pthread', *objects, '-o', out, '-Wl,--gc-sections', *('-Wl,--wrap=' + w for w in WRAPPED), f'-L{ffmpeg}/lib',
                    '-lavformat', '-lavcodec', '-lswresample', '-lavutil', '-lm'], check=True)


# ---- the tracks
def aac_crc(data):
    """CRC-16, polynomial 0x2d, as a TrueHD major sync carries it."""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8): crc = (crc << 1 ^ (0x2d if crc & 0x8000 else 0)) & 0xffff
    return crc


def thd_rated(path):
    """FFmpeg's TrueHD encoder leaves the peak data rate out of its major syncs: 18 Mb/s in each, its checksum anew."""
    data = bytearray(path.read_bytes())
    at = 0
    while at + 32 < len(data):
        if data[at + 4:at + 8] == b'\xf8\x72\x6f\xba':
            ms = at + 4
            size = 28 + (2 + 2 * (data[ms + 26] >> 4) if data[ms + 25] & 1 else 0)
            data[ms + 14:ms + 16] = bytes([data[ms + 14] & 0x80 | 3000 >> 8, 3000 & 255])
            data[ms + size - 2:ms + size] = struct.pack('>H', aac_crc(data[ms:ms + size - 4]) ^ int.from_bytes(data[ms + size - 4:ms + size - 2], 'big'))
        at += 2 * (int.from_bytes(data[at:at + 2], 'big') & 4095)
    path.write_bytes(data)


def tracks(d, wanted):
    """The wanted files in d, 100 s each: the codecs' own encoders over noise, Matroska by mkvmerge."""
    noise = lambda ch, rate: ['ffmpeg', '-v', 'error', '-y', *(x for i in range(ch) for x in ('-f', 'lavfi', '-i', f'anoisesrc=r={rate}:a=0.3:d=100:s={i + 1}')),
                              '-filter_complex', f'amerge=inputs={ch}' + (',aformat=channel_layouts=5.1(side)' if ch == 6 else '')]
    made = {'a.ac3': noise(6, 48000) + ['-c:a', 'ac3', '-b:a', '640k'], 'a.ec3': noise(6, 48000) + ['-c:a', 'eac3', '-b:a', '768k', '-f', 'eac3'],
            'a.dts': noise(6, 48000) + ['-c:a', 'dca', '-strict', '-2', '-b:a', '1509k'],
            'a.thd': noise(6, 48000) + ['-c:a', 'truehd', '-strict', '-2', '-f', 'truehd'],
            'a.flac': noise(2, 48000) + ['-c:a', 'flac'], 'a.mp3': noise(2, 48000) + ['-c:a', 'libmp3lame', '-b:a', '192k'],
            'a.ogg': noise(2, 48000) + ['-c:a', 'libvorbis'], 'a.m4a': noise(2, 48000) + ['-c:a', 'aac', '-b:a', '192k']}
    base = {'minutes.mka': ('a.ac3',), 'multi.mka': ('a.ac3', 'a.dts', 'a.flac'), 'hole.mka': ('a.ac3',), 'gap.mka': ('a.ac3',), 'cut.ac3': ('a.ac3',), 'dam.ac3': ('a.ac3',)}
    need = {b for w in wanted for b in base.get(w, (w,))}
    runs = [subprocess.Popen([*made[n], str(d / n)]) for n in need if n in made]
    if any([r.wait() for r in runs]): sys.exit('audio_walk: a track could not be made')
    if 'a.thd' in need: thd_rated(d / 'a.thd')
    if 'w8.wav' in need:   # 8 channels, 96 kHz, 24 bits: the highest rate of a WAV, 18.4 Mb/s
        second = random.Random(8).randbytes(24 * 96000)
        with open(d / 'w8.wav', 'wb') as f:
            f.write(b'RIFF' + struct.pack('<I', 60 + 60 * len(second)) + b'WAVEfmt ' + struct.pack('<IHHIIHHHHI', 40, 0xfffe, 8, 96000, 2304000, 24, 24, 22, 24, 0x63f)
                    + bytes.fromhex('0100000000001000800000aa00389b71') + b'data' + struct.pack('<I', 60 * len(second)))
            for i in range(60): f.write(second[24 * i:] + second[:24 * i])
    if 'multi.mka' in wanted: subprocess.run(['mkvmerge', '-q', '-o', d / 'multi.mka', *(d / b for b in base['multi.mka'])], check=True)
    for name, gap in (('hole.mka', 16), ('gap.mka', 3), ('minutes.mka', 120)):   # nothing for so many seconds from 40 s on
        if name in wanted: subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', d / 'a.ac3', '-c', 'copy', '-bsf:a',
                                           f"setts=ts='if(gte(N,1250),TS+{gap * 90000},TS)'", d / name], check=True)
    if 'cut.ac3' in wanted: (d / 'cut.ac3').write_bytes((d / 'a.ac3').read_bytes()[:-700])
    if 'dam.ac3' in wanted:
        data = bytearray((d / 'a.ac3').read_bytes())
        data[2560 * 1250:2560 * 1262] = bytes(2560 * 12)   # 0.4 s at 40 s
        (d / 'dam.ac3').write_bytes(data)
    return [d / w for w in wanted]


def stick(root, files):
    """The stick as sysfs, a disc folder and a FAT32 image, each file in fragments of 1.2 MB, and what engage's store would read of it."""
    cluster, start, reserved, sectors, fragment = 32768, 2048, 32, 64, 37
    size = lambda p: p.stat().st_size
    clusters = max(sum((size(p) + cluster - 1) // cluster * (fragment + 1) // fragment + 2 for p in files) + 16, 70000)
    fat_sectors = (clusters + 2 + 127) // 128
    volume = reserved + 2 * fat_sectors + clusters * sectors
    for p in ('dev', 'disc/BDMV', 'sys/block/sda/queue'): (root / p).mkdir(parents=True)
    os.symlink('../../../0:0:0:0', root / 'sys/block/sda/device')
    (root / 'sys/block/sda/size').write_text(f'{start + volume}\n')
    (root / 'sys/block/sda/queue/logical_block_size').write_text('512\n')
    mbr = bytearray(512)
    mbr[446:462] = struct.pack('<BBBBBBBBII', 0, 0, 0, 0, 0xc, 0, 0, 0, start, volume)
    boot = bytearray(512)
    boot[:11] = b'\xeb\x58\x90MSDOS5.0'
    struct.pack_into('<HBHBHHBHHHII', boot, 11, 512, sectors, reserved, 2, 0, 0, 0xf8, 0, 63, 255, start, volume)
    struct.pack_into('<IHHIHH', boot, 36, fat_sectors, 0, 0, 2, 1, 6)
    boot[64:90] = b'\x80\0\x291234UB820      FAT32   '
    info = bytearray(512)
    info[:4], info[484:488] = b'RRaA', b'rrAa'
    struct.pack_into('<II', info, 488, 0xffffffff, 0xffffffff)
    mbr[510:] = boot[510:] = info[510:] = b'\x55\xaa'
    fat, entries, places = [0x0ffffff8, 0x0fffffff, 0x0fffffff], b'', []
    for i, p in enumerate(files):
        first, count, chain = len(fat), (size(p) + cluster - 1) // cluster, []
        for k in range(count): chain.append(first + k + k // fragment)   # one free cluster after each fragment
        fat += [0] * (chain[-1] + 1 - first)
        for a, b in zip(chain, chain[1:] + [0x0fffffff]): fat[a] = b
        short, check = b'F%07dDAT' % i, 0
        for c in short: check = ((check & 1) << 7) + (check >> 1) + c & 255
        name = p.name.encode('utf-16le') + b'\0\0'
        parts = (len(name) + 25) // 26
        name = name.ljust(parts * 26, b'\xff')
        for k in range(parts, 0, -1):
            x = name[(k - 1) * 26:k * 26]
            entries += bytes([k | (0x40 if k == parts else 0)]) + x[:10] + b'\x0f\0' + bytes([check]) + x[10:22] + b'\0\0' + x[22:]
        entries += short + struct.pack('<BBBHHHHHHHI', 0x20, 0, 0, 0, 0, 0, first >> 16, 0, 0, first & 0xffff, size(p))
        places.append((chain, p))
    with open(root / 'dev/sda', 'wb') as f:
        f.truncate((start + volume) * 512)
        f.write(mbr)
        for copy in (0, 6):
            f.seek((start + copy) * 512)
            f.write(boot + info)
        for i in range(2):
            f.seek((start + reserved + i * fat_sectors) * 512)
            f.write(struct.pack(f'<{len(fat)}I', *fat))
        data = (start + reserved + 2 * fat_sectors) * 512
        f.seek(data)
        f.write(entries)
        for chain, p in places:
            with open(p, 'rb') as g:
                for k in range(0, len(chain), fragment):
                    f.seek(data + (chain[k] - 2) * cluster)
                    f.write(g.read(fragment * cluster))
            head = p.read_bytes()[:65536] if size(p) < 1 << 20 else open(p, 'rb').read(65536)
            (root / (p.name + '.head')).write_bytes(head)
            (root / (p.name + '.size')).write_text(str(size(p)))


# ---- the walks: environment, where the film is, the viewer's items "act@seconds to wait after it"
PCM = ('.mp3', '.flac', '.ogg', '.m4a')
SPOILT = ('cut.ac3', 'dam.ac3', 'gap.mka', 'hole.mka')
FILES = ('a.ac3', 'a.ec3', 'a.dts', 'a.thd', 'a.flac', 'a.mp3', 'a.ogg', 'a.m4a', 'w8.wav', 'multi.mka') + SPOILT


def random_walk(seed, kind=''):
    r = random.Random(seed)
    kind = kind or ('ordinary', 'calm', 'wide')[seed % 3]
    env = {'SEGS': r.choice((7, 7, 20)), 'BW': r.choice((26.5, 26.5, 26.5, 8, 4)), 'DEC': r.choice((60, 120, 120, 300)), 'SEL': round(r.uniform(.45, .75), 2)}
    if r.random() < .6: env['THD'] = 1
    film = r.choice((10.3, 20.7, 35.2))
    if r.random() < .35:
        items = ['%.1f%s' % (r.choice((.5, .7, 1.0, 1.4, 6, 25, 40)), r.choice(('', 'n'))) for _ in range(r.randint(1, 5))]
        env['PI'] = '_'.join(['%.1f' % (film + r.uniform(3, 40)), *items, '5400'])
    if kind == 'wide': env['BUSY'] = r.choice((0, 0, 50, 150))
    acts = dict(pick=22, jump=16, pause=8, stall=9, off=4, edit=4, level=2, cancel=6, choose=5, key=4, killdec=2, hangdec=2, engstop=2, pull=2, title=2, rate=3)
    if kind == 'calm': acts = dict(pick=22, jump=18, pause=8, off=3, edit=4, cancel=6, choose=6, key=4, title=1, rate=2)
    if kind == 'wide': acts.update(nomem=4, sleep=5)
    out, paused = [], False
    add = lambda act, wait: out.append('%s@%.2f' % (act, wait))
    gap = lambda: r.choice((r.uniform(.01, .4), r.uniform(.4, 3), r.uniform(3, 9), r.uniform(6, 14)))

    def pick(whole=False):
        f = r.choice([x for x in FILES if not (whole and (x in SPOILT or x in ('multi.mka', 'w8.wav')))])
        return f + (':pcm' if f.endswith(PCM) or r.random() < .45 else '')
    add(pick(kind == 'calm'), gap() + (2 if r.random() < .7 else 0))
    for _ in range(r.randint(4, 13)):
        act, wait = r.choices(list(acts), acts.values())[0], gap()
        if act == 'pick': add(pick(), wait)
        elif act == 'jump': add('%+.1f' % r.choice((r.uniform(-3, 3), r.uniform(-25, -3), r.uniform(3, 25), r.uniform(-40, -20))), wait)
        elif act == 'pause' and not paused:
            add('pause', r.choice((.2, 3, 12, 30)))
            if r.random() < .7: add('play', wait)
            else: paused = True
        elif act == 'stall': add('stall:%d' % r.choice((1, 2, 3, 5, 8, 12, 17, 25, 40)), wait)
        elif act in ('off', 'cancel'): add(act, wait)
        elif act == 'nomem': add('nomem:%d' % r.choice((1, 1, 2)), r.uniform(.01, .3)); add(pick(), wait)
        elif act == 'sleep' and not paused: add('pause', r.choice((12, 30))); add('stall:%d' % r.choice((3, 17)), .01); add('play', r.choice((9, 26)))
        elif act == 'edit': add('edit:%d' % r.choice((-1500, -200, 0, 80, 250, 4000)), wait)
        elif act == 'level': add('level:%d' % r.choice((-6, 0, 6)), wait)
        elif act == 'choose': add('multi.mka', r.uniform(.3, 4)); add('choose:%d%s' % (r.randint(1, 3), r.choice(('', ':pcm'))), wait)
        elif act == 'key': add('key:%d' % r.choice((1, 2, 3)), wait)
        elif act in ('killdec', 'hangdec'): add('%s:%d' % (act, r.randint(1, 2)), wait)
        elif act == 'engstop': add('engstop', r.uniform(.2, 7)); add('engcont', wait)
        elif act == 'pull': add('pull', r.uniform(.2, 5)); add('plug', wait)
        elif act == 'title': add('title', wait + 1)
        elif act == 'rate': add('rate:%s' % r.choice(('0.5', '2', '5')), r.uniform(.3, 5)); add('rate:1', wait)
    if r.random() < .5:   # a film with a second video layer; often our TrueHD as Original runs beside it
        env['LAYER'] = 1
        if r.random() < .5: env['THD'], out[0] = 1, 'a.thd@' + out[0].split('@')[1]
    if paused: add('play', .3)
    add('title', 3)   # a film that has not run past the tracks' 100 s
    slow = env['BW'] < 9 or any(x.startswith('stall') for x in out)
    add(pick(True), 60 if slow else 30)
    return env, film, out, seed


def run(program, root, walk, limit=60):
    """What the walk printed, as (time, text); a program that ended by itself or hung ends with EXIT."""
    env, film, items, seed = walk
    with tempfile.TemporaryDirectory() as d:
        os.mkdir(d + '/stock', 0o755)
        for host in ('apl_bdv', 'apl_dispsrv'): os.symlink(program, f'{d}/stock/{host}')
        e = {**os.environ, **{'WALK_' + k: str(v) for k, v in env.items()}, 'WALK_SEED': str(seed), 'WALK_ROOT': str(root)}
        try:
            r = subprocess.run([program, str(root), str(film), *items], cwd=d, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=limit)
            text, code = r.stdout, r.returncode
        except subprocess.TimeoutExpired as x: text, code = x.stdout or b'', 'timeout'
    out = [(float(m[1]), m[2]) for m in (re.match(r'\s*([\d.]+) (.*)', l) for l in text.decode(errors='replace').splitlines()) if m]
    return out + ([(9e9, f'EXIT {code}')] if code else [])


# ---- what the viewer heard
class Evening:
    def __init__(self, walk, events):
        self.env, self.film, self.items, self.seed = walk
        self.events = events
        texts = [x for _, x in events]
        self.fail = next((x for x in texts if 'WALK FAIL' in x or x.startswith('EXIT')), None) or (None if any(x.startswith('END') for x in texts) else 'no end')
        self.end = events[-1][0] if events else 0
        self.acts = [(t, x.split()[1]) for t, x in events if x.startswith('VIEWER')]
        self.pages = [(t, x[5:]) for t, x in events if x.startswith('PAGE')]
        self.heard = []   # from, to, what
        for t, x in events:
            if x.startswith('HEARD'): p = x.split(); self.heard.append((t - float(p[-2]), t, ' '.join(p[1:-2])))
        m = next((re.search(r'ours ([\d.]+) s, disc ([\d.]+) s, silence ([\d.]+).*rings (\d+)', x) for x in reversed(texts) if x.startswith('END')), None)
        self.ours, self.disc, self.silence, self.rings = (*map(float, m.groups()[:3]), int(m[4])) if m else (0, 0, 0, 0)
        m = next((re.findall(r'\d+', x) for x in texts if x.startswith('PROCESSES')), (0, 0, 0))
        self.decoders, self.zombies, self.left = map(int, m)

    def longest_silence(self, after=0): return max((b - a for a, b, k in self.heard if k == 'SILENCE' and b > after), default=0)
    def last_page(self): return self.pages[-1][1] if self.pages else ''
    def act(self, name): return next(t for t, x in self.acts if x == name)
    def said(self, text): return any(text in x for _, x in self.events)


def judge(e):
    """Breaches of what holds in every walk, whatever the order: (rule, where)."""
    if e.fail: return [('it hangs, spins or stops', e.fail)]
    out, last = [], e.last_page()
    out += [('the film stands', f'{t:.1f} {x[13:]}') for t, x in e.events if x.startswith('FILM STANDS')][:1]
    if e.decoders > 2 or e.rings > 2: out.append(('more than two decoders or rings', f'{e.decoders} decoders, {e.rings} rings'))
    if e.zombies and not any(x == 'engstop' for _, x in e.acts): out.append(('a dead decoder is left', str(e.zombies)))
    # on a CPU with other work a decoder may not keep up: the page goes on saying so, or that pick is refused
    busy, refused = e.env.get('BUSY'), "The player can't keep up with this file."
    behind = busy and (last.startswith(('Preparing', 'Applying')) or last.endswith(refused))
    if e.left > (1 if last.startswith('plays: external') else 2 if behind else 0): out.append(('a decoder is left', f'{e.left} with "{last}"'))
    # what was done to the chain: from when until when a loss or a silence has a reason
    stalls = [(t, t + float(x[6:])) for t, x in e.acts if x.startswith('stall:')]
    blows = [t for t, x in e.acts if x.split(':')[0] in ('nomem', 'killdec', 'hangdec', 'pull', 'engstop', 'title')]
    spoilt = any(any(b in x for b in SPOILT) for _, x in e.acts)
    off, since = [], None   # the film does not play at its speed
    for t, x in e.acts:
        if x == 'pause' or (x.startswith('rate:') and x != 'rate:1'): since = t if since is None else since
        elif x in ('play', 'rate:1', 'title') and since is not None: off.append((since, t)); since = None
    outside = lambda a, b: sum(max(0, min(b, q) - max(a, p)) for p, q in off)
    if behind: pass
    elif not last.startswith('plays: external.'): out.append(('the last pick does not play', last))
    elif e.heard and e.heard[-1][2] == 'SILENCE' and e.end - e.heard[-1][1] < 1: out.append(('the last pick does not play', 'silent at the end'))
    for t, x in e.pages:
        if re.search("Cannot|can't keep up|stopped|format|track limit", x) and not spoilt and not (busy and x.endswith(refused)):
            stood = sum(min(b, t) - a for a, b in stalls if a < t < a + 60)
            if not any(b - a >= 12 and a < t < b + 45 for a, b in stalls) and stood < 15 and not any(0 <= t - c < 45 for c in blows):
                out.append(('a track is lost without a reason', f'{t:.1f} {x}'))
    starts = [t for t, x in e.events if x.startswith('SELECT') or re.match(r'VIEWER [-+k]', x)]
    for a, b, k in e.heard:
        if k == 'SILENCE' and b - a - outside(a, b) > 4 + 2.8 * max(0, sum(a - 1 < t < b for t in starts) - 1) and not spoilt and e.env['BW'] != 4:
            told = any('(percent)' in x and a - 3 < t < b for t, x in e.pages)   # the page says that the file is being read
            if not told and not any(p < b and q + 4 > a for p, q in stalls) and not any(a - 30 < c < b for c in blows):
                out.append(('a long silence without a reason', f'{a:.1f} to {b:.1f}'))
        if k == 'SILENCE' or b - a < 3 or outside(a, b): continue
        page = next((x for t, x in reversed(e.pages) if t <= b - .1), '')
        if page.startswith('plays: disc' if k.startswith('track') else 'plays: external'): out.append(('the page is wrong', f'{b:.1f} heard: {k}, page: {page}'))
    return out


def bytes_given(e):
    """(place, hash) of every whole segment stock was given that depends on nothing but the track and the place: not the first ones
    after a start or a silence, nor a lossy codec's, whose first frame depends on where the decoder began."""
    since, settling = 9, 0
    for _, x in e.events:
        if x.startswith(('SELECT', 'STOCK', 'VIEWER')): since = 0
        m = re.match(r'H (\d+):(\d+) (\d+) (\w+) (\d) (.*)', x)
        if not m: continue
        slow = 'thd' in m[6] or 'mka' in m[6]
        since += 1
        was, settling = settling, (12 if slow else 1) if m[5] == '1' else max(0, settling - 1)
        if was or m[5] == '1' or since < (14 if slow else 4) or m[6][0] == '-' or any(b in m[6] for b in (*SPOILT, '.ogg', '.m4a', '.mp3', '.ac3:1', '.ec3:1', '.dts:1', 'multi.mka:1')): continue
        yield (e.env.get('PI'), m[6], m[1], m[2], m[3]), m[4]


# ---- the directed walks: one rule each. A walk is right when check(evening) is true
def plays(e): return e.last_page() == 'plays: external. '
def quick(e, after=5): return e.longest_silence(after) < 3   # a change takes about 2 s to sound


USUAL = {'SEGS': 7, 'BW': 26.5, 'DEC': 120, 'SEL': .6, 'THD': 1}
WALKS = {}


def walk(name, env, film, items, check, seed=5): WALKS[name] = (({**USUAL, **env}, film, items.split(), seed), check)


# the track that plays goes on until the next one is ready, each has its own decoder and its own memory, and both come back
walk('silent_successor', {'PI': '55_45n_60n', 'SILENT': 1}, 45, 'w8.wav@22 a.dts@22',
     lambda e: plays(e) and e.said('External audio ended') and
     [x for _,x in e.events if x.startswith('SELECT stream')] == ['SELECT stream 4','SELECT stream 5'])
walk('late_settings', {'LATE_SETTINGS': 1}, 10.3, 'a.flac:pcm@10', lambda e: plays(e) and e.ours > 0)
walk('pick_in_play', {}, 10.3, 'a.dts@10 a.flac:pcm@10 a.ogg:pcm@10', lambda e: plays(e) and quick(e) and e.disc < 3 and e.decoders == e.rings == 2)
walk('two_cancelled', {}, 10.3, 'a.flac:pcm@10 a.ogg:pcm@.3 cancel@4 a.mp3:pcm@.3 cancel@4 a.m4a:pcm@14', lambda e: plays(e) and quick(e) and e.disc < 4)
walk('list_read_long', {}, 10.3, 'a.flac:pcm@10 multi.mka@30 choose:3:pcm@10', lambda e: plays(e) and quick(e) and e.disc < 4)
walk('refused_pick', {}, 30.3, 'a.flac:pcm@8 dam.ac3@24', lambda e: e.last_page() == 'plays: external. Cannot read the file.' and quick(e))
walk('jump_with_a_pick', {}, 10.3, 'a.flac:pcm@10 a.ogg:pcm@.5 +20@14', lambda e: plays(e) and quick(e))
walk('pick_over_items', {'PI': '19_0.7n_6_5400'}, 10.3, 'a.flac:pcm@6 a.dts@12', lambda e: plays(e) and quick(e))
walk('slow_decoder', {'DEC': 300}, 20.3, 'a.flac:pcm@10 a.ogg:pcm@25', lambda e: plays(e) and quick(e))
# a slow stick: the pick is begun ahead of the film, as far as it was behind
walk('slow_stick', {'BW': 4}, 10.3, 'a.ac3@12 w8.wav@25', lambda e: plays(e) and quick(e) and e.disc < 4)
# and one that is too slow for it: refused, with the reason, and the track before it plays on
walk('too_slow', {'BW': 1.5}, 10.3, 'a.ac3@12 w8.wav@60', lambda e: e.last_page() == "plays: external. The player can't keep up with this file." and quick(e) and e.disc < 4)
# a film that is wound on overtakes every run, and that says nothing about the file
walk('wound_on', {}, 10.3, 'a.dts@6 a.flac:pcm@.3 rate:16@3 rate:1@20', lambda e: plays(e) and not e.said('keep up'))
# a jump over or into a place where the file has nothing
walk('into_a_gap', {}, 30.3, 'hole.mka@8 +7@32', lambda e: plays(e) and e.ours > 20 and 8 < e.longest_silence() < 15 and not e.said('PCM ready'))
walk('over_a_gap', {}, 20.3, 'gap.mka@8 +40@15', lambda e: plays(e) and quick(e) and e.ours > 18 and e.said('gap.mka:11') and not e.said('PCM ready'))
walk('leave_a_gap', {}, 43, 'minutes.mka@22 pause@3 play@1 -44@10 a.ac3@10',
     lambda e: plays(e) and e.ours>13 and not e.said('PCM ready') and not e.said('Cannot read'))
# what is in memory is heard to its end, then the disc, with the reason
walk('damage', {}, 30.3, 'dam.ac3@20', lambda e: e.last_page() == 'plays: disc. Cannot read the file.' and e.ours > 6)
walk('the_end', {}, 85.3, 'a.flac:pcm@30', lambda e: e.last_page() == 'plays: disc. External audio ended' and e.ours > 9)
walk('decoder_hangs', {}, 20.3, 'a.flac:pcm@10 hangdec:1@40', lambda e: e.last_page() == 'plays: disc. Cannot read the file.' and e.ours > 25)
walk('picks_decoder_hangs', {'DEC': 300, 'BW': 1.2}, 10.3, 'a.dts@14 +20@.8 a.ogg:pcm@.8 hangdec:1@25', lambda e: e.last_page() == 'plays: external. Cannot read the file.' and quick(e, 8))
walk('stick_stands', {}, 10.3, 'a.dts@14 stall:8@20', lambda e: plays(e) and quick(e))
walk('stick_stands_paused', {}, 10.3, 'a.dts@14 pause@30 stall:17@.1 play@26', lambda e: plays(e) and quick(e))
walk('stick_gone', {}, 10.3, 'a.dts@14 stall:90@40', lambda e: e.last_page() == 'plays: disc. Cannot read the file.' and 5 < e.longest_silence(5) < 13)
# a change of stream that waits while its title closes goes with that title; the next one starts with the disc's track, then ours
walk('title_beside_select', {}, 10.3, 'a.flac:pcm@10 a.ogg:pcm@0 select@.05 title@12', lambda e: plays(e) and e.said('CHANGE dropped') and e.longest_silence(15) < 3)

# a film with a second video layer (Dolby Vision): the sound never touches the picture
def moves(e): return plays(e) and not e.said('FILM STANDS')
walk('layer_jump', {'LAYER': 1}, 10.3, 'a.thd@10 +20@20', moves)
walk('layer_pause', {'LAYER': 1}, 10.3, 'a.thd@10 pause@3 play@20', moves)
walk('layer_change', {'LAYER': 1}, 10.3, 'a.thd@30', moves)
walk('layer_return', {'LAYER': 1}, 10.3, 'a.dts@10 key:1@10', lambda e: e.said('LAYER return audio') and not e.said('FILM STANDS'))
walk('layer_others', {'LAYER': 1}, 10.3, 'a.dts@8 +10@8 a.ec3@8 pause@2 play@8 a.flac:pcm@8 +5@10', moves)


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--seeds', default=os.environ.get('UB820_WALK_SEEDS', '1-96'))
    p.add_argument('--kind', default='', choices=('', 'ordinary', 'calm', 'wide'))
    p.add_argument('--jobs', type=int, default=int(os.environ.get('UB820_JOBS') or max(1, (os.cpu_count() or 2) // 4)))
    p.add_argument('--ffmpeg')
    p.add_argument('--program', help='a program built before')
    p.add_argument('--show')
    o = p.parse_args()
    cases = [c for c in os.environ.get('UB820_TEST_CASE', '').split(',') if c]
    if [c for c in cases if c not in WALKS and c != 'random']: sys.exit('audio_walk FAILED: UB820_TEST_CASE names no walk')
    first, _, last = o.seeds.partition('-')
    seeds = range(int(first), int(last or first) + 1)
    if o.show: todo = [(o.show, WALKS[o.show][0] if o.show in WALKS else random_walk(int(o.show), o.kind))]
    else:
        todo = [(n, w) for n, (w, _) in WALKS.items() if not cases or n in cases]
        if not cases or 'random' in cases: todo += [(s, random_walk(s, o.kind)) for s in seeds]
    with tempfile.TemporaryDirectory(prefix='audio-walk-') as d:
        d = Path(d)
        program = o.program or str(d / 'walk')
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            made = pool.submit(lambda: (d.joinpath('files').mkdir(), tracks(d / 'files', sorted({x.split('@')[0].split(':')[0] for _, w in todo for x in w[2]} & (set(FILES) | {'minutes.mka'}))))[1])
            if not o.program:
                ffmpeg = o.ffmpeg or subprocess.run(['python3', 'third_party/ffmpeg/build.py', 'host'], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()
                build(program, ffmpeg, o.jobs)
            stick(d / 'root', made.result())
        shutil.rmtree(d / 'files')
        if o.show:
            for t, x in run(program, d / 'root', todo[0][1]): print('%8.3f %s' % (t, x))
            return 0
        given, bad, segments, sound, hard = {}, [], 0, 0, collections.Counter()
        with concurrent.futures.ThreadPoolExecutor(o.jobs) as pool:
            for (name, w), e in zip(todo, pool.map(lambda x: Evening(x[1], run(program, d / 'root', x[1])), todo)):
                if name in WALKS: breaches = [('it hangs, spins or stops', e.fail)] if e.fail else [] if WALKS[name][1](e) else [('its rule', 'see its check')]
                else: breaches = judge(e)
                for place, value in bytes_given(e):
                    segments += 1
                    seen = given.setdefault(place, (value, name))
                    if seen[0] != value: breaches.append(('other bytes for the same place', f'{place[1:]} against {seen[1]}')); break
                sound += e.ours
                if name not in WALKS: hard.update(x[6:] for _, x in e.events if x.startswith('LAYER '))
                if breaches:
                    bad.append((name, w, e, breaches))
                    if os.environ.get('UB820_TEST_FAILFAST') == '1': break
        for name, w, e, breaches in bad[:12]:
            print(f'audio_walk FAILED: case {name}:', '; '.join(f'{k}: {v}' for k, v in breaches))
            print('   ', ' '.join(f'{k}={v}' for k, v in w[0].items()), 'film', w[1], ' '.join(w[2]))
            for t, x in [z for z in e.events if re.match('PAGE|HEARD|SELECT|WALK|EXIT|END', z[1])][-14:]: print('      %8.3f %s' % (t, x[:150]))
        if hard: print('audio_walk with a second video layer: ' + ', '.join(f'{k} {n}' for k, n in sorted(hard.items())))
        if bad: print(f'audio_walk FAILED: {len(bad)} of {len(todo)} walks'); return 1
        print(f'audio_walk passed: {len(todo)} walks, {segments} segments compared, {sound:.0f} s of our sound')
    return 0


if __name__ == '__main__': sys.exit(main())
