"""Test preparation (run by hand, not by the suite): tsMuxer's BD PES layout for clip_test's generated streams.

    python tests/features/audio/make_pes_golden.py TSMUXER_EXE

Builds clip_test in WSL, writes its generated streams (clip_test --emit-golden: AC-3, DTS, standalone E-AC-3, DD+ with
an AC-3 core, DTS-HD with a synthetic extension substream, LPCM 2.0/48/16 in WAV, AAC-LC in ADTS; our own test data,
no third-party media) to a temporary folder, muxes each with tsMuxer in Blu-ray mode (MUXOPT --no-pcr-on-video-pid
--new-audio-pes --blu-ray --vbr --vbv-len=500) and writes pes_golden.h: the first
GOLDEN_PES PES of each stream on its audio PID (header bytes, payload length, CRC-32 of the payload; the first LPCM
PES with private byte 3's 0x20 bit masked). The m2ts files stay in the temporary folder. tsMuxer
2.7.0 (Apache-2.0) is the reference used; its version banner goes into the header's comment."""
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = HERE.parents[2]
NAMES = ['A', 'D', 'E', 'E2', 'F', 'B', 'G']
FILES = ['A.ac3', 'D.dts', 'E.eac3', 'E2.ec3', 'F.dts', 'B.wav', 'G.aac']
CODECS = ['A_AC3', 'A_DTS', 'A_AC3', 'A_AC3', 'A_DTS', 'A_LPCM', 'A_AAC']
GOLDEN_PES = 48
SOURCES = ['features/audio/clip/geometry.c', 'features/audio/clip/grammar.c', 'features/audio/clip/mpls.c',
           'features/audio/clip/clpi.c', 'features/audio/clip/ts.c', 'features/audio/format/cbr.c',
           'features/audio/format/lpcm.c', 'features/audio/format/frame.c', 'features/audio/format/qual.c', 'tests/features/audio/clip_test.c']


def wsl(p):
    p = str(p).replace('\\', '/')
    return '/mnt/' + p[0].lower() + p[2:] if p[1] == ':' else p


def pes_of(m2ts):
    d = Path(m2ts).read_bytes()
    pkts = [d[i + 4:i + 192] for i in range(0, len(d) - 191, 192)]
    pmt = audio = None
    for p in pkts:
        pid = (p[1] & 0x1f) << 8 | p[2]
        if pid == 0 and pmt is None and p[1] & 0x40:
            sec = p[5 + p[4]:]
            n = ((sec[1] & 0xf) << 8 | sec[2]) - 9
            for j in range(8, 8 + n, 4):
                prog, ppid = struct.unpack('>HH', sec[j:j + 4])
                if prog:
                    pmt = ppid & 0x1fff
        elif pmt is not None and pid == pmt and audio is None and p[1] & 0x40:
            sec = p[5 + p[4]:]
            slen = (sec[1] & 0xf) << 8 | sec[2]
            j = 12 + ((sec[10] & 0xf) << 8 | sec[11])
            while j < 3 + slen - 4:
                st, epid, il = sec[j], (sec[j + 1] & 0x1f) << 8 | sec[j + 2], (sec[j + 3] & 0xf) << 8 | sec[j + 4]
                if st not in (0x1b, 0x02, 0x24, 0x90, 0x91):
                    audio = epid
                j += 5 + il
    out, cur = [], None
    for p in pkts:
        pid = (p[1] & 0x1f) << 8 | p[2]
        if pid != audio:
            continue
        afc = p[3] >> 4 & 3
        off = 5 + p[4] if afc == 3 else 4
        if p[1] & 0x40:
            if cur is not None:
                out.append(bytes(cur))
            cur = bytearray()
        if cur is not None:
            cur += p[off:]
    if cur:
        out.append(bytes(cur))
    return out


def main():
    tsm = sys.argv[1]
    ver = subprocess.run([tsm], capture_output=True, text=True, errors='replace').stdout.splitlines()[:1]
    with tempfile.TemporaryDirectory(prefix='ub820_pes_golden_') as tmp:
        stub = HERE / 'pes_golden.h'
        srcs = ' '.join(f'"{wsl(SRC / s)}"' for s in SOURCES)
        r = subprocess.run(['wsl.exe', '-d', 'Ubuntu', '--', 'bash', '-c',
                            f'gcc -std=gnu11 -O1 -DUB_HOST_TEST -I"{wsl(SRC)}" {srcs} -o /tmp/ub820_golden_emit && '
                            f'/tmp/ub820_golden_emit --emit-golden "{wsl(tmp)}"'], capture_output=True, text=True)
        if r.returncode:
            sys.exit('emit failed\n' + r.stdout + r.stderr)
        rows, pts0 = [], None
        for name, f, codec in zip(NAMES, FILES, CODECS):
            meta = Path(tmp) / f'{name}.meta'
            meta.write_text('MUXOPT --no-pcr-on-video-pid --new-audio-pes --blu-ray --vbr --vbv-len=500\n'
                            f'{codec}, "{Path(tmp) / f}"\n')
            outdir = Path(tmp) / f'{name}_bd'
            r = subprocess.run([tsm, str(meta), str(outdir)], capture_output=True, text=True, errors='replace')
            m2ts = outdir / 'BDMV' / 'STREAM' / '00000.m2ts'
            if not m2ts.is_file():
                sys.exit(f'tsMuxer made nothing for {name}:\n{r.stdout[-3000:]}')
            pes = pes_of(m2ts)
            if len(pes) < GOLDEN_PES + 2:
                sys.exit(f'{name}: only {len(pes)} PES')
            ents = []
            for j, p in enumerate(pes[:GOLDEN_PES]):
                hl = 9 + p[8]
                pay = bytearray(p[hl:])
                if name == 'B' and j == 0:
                    pay[3] &= ~0x20 & 0xff
                if j == 0:
                    pts = (p[9] >> 1 & 7) << 30 | p[10] << 22 | (p[11] >> 1) << 15 | p[12] << 7 | p[13] >> 1
                    if pts0 is None:
                        pts0 = pts
                    elif pts != pts0:
                        sys.exit(f'{name}: first PTS {pts}, others {pts0}')
                ents.append((hl, p[:hl], len(pay), zlib.crc32(bytes(pay))))
            rows.append((name, len(pes), ents))
            print(f'{name}: {len(pes)} PES, first header {pes[0][:9 + pes[0][8]].hex()}')
    lines = ['/* Golden fixture of clip_test pes_golden_tsmuxer, recorded at test preparation by make_pes_golden.py from tsMuxer',
             f' * --blu-ray output of clip_test --emit-golden (our own streams). tsMuxer: {(ver[0] if ver else "?").strip()}. Re-record, never edit. */',
             '#ifndef UB_TEST_PES_GOLDEN_H', '#define UB_TEST_PES_GOLDEN_H', '#include <stdint.h>',
             f'#define GOLDEN_FORMATS {len(rows)}', f'#define GOLDEN_PES {GOLDEN_PES}',
             'struct golden_pes { uint8_t hl; uint8_t h[24]; uint32_t len, crc; };',
             'static const char *const golden_name[GOLDEN_FORMATS] = { ' + ', '.join(f'"{r[0]}"' for r in rows) + ' };',
             f'static const uint32_t golden_pts0 = {pts0}u;',
             'static const uint32_t golden_total[GOLDEN_FORMATS] = { ' + ', '.join(str(r[1]) for r in rows) + ' };',
             'static const struct golden_pes golden[GOLDEN_FORMATS][GOLDEN_PES] = {']
    for name, total, ents in rows:
        lines.append(f' {{ /* {name} */')
        for hl, h, ln, crc in ents:
            lines.append(f'  {{ {hl}, {{ ' + ', '.join(f'0x{b:02x}' for b in h) + f' }}, {ln}u, 0x{crc:08x}u }},')
        lines.append(' },')
    lines += ['};', '#endif', '']
    (HERE / 'pes_golden.h').write_text('\n'.join(lines), newline='\n')
    print('wrote', HERE / 'pes_golden.h')


if __name__ == '__main__':
    main()
