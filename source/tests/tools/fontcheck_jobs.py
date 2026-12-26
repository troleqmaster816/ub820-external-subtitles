"""The font checker (tools/fontcheck/fontcheck.c), run by tests/run_tests.py as one job, fontcheck:

  host   tests/tools/fontcheck_test.c with the library linked in (FreeType included), ASan/UBSan/alignment: the
         sandbox's call order and every setup step failing alone (exit 71, no record), the wrong library never
         loaded, a fatal signal 70; verdicts and records for the player's TrueType and CFF fonts, a large CJK font,
         a variable font, truncated and random bytes and 120 corrupted copies, each check drawing its twelve styles
  link   the production program built as build.py builds it (tools/fontcheck/fontcheck_build.py) against the 1.82
         extract's libc and libdl 2.20, its link gates (NEEDED, BIND_NOW, GLIBC <= 2.20, the pinned imports, no
         W+X)
  qemu   the production program under qemu-arm with the extract's own ld, libc and libdl as an unprivileged user:
         exit 71 (its sandbox cannot be made); the NODROP test build (only chroot, setgroups, setres*id and
         RLIMIT_AS left out) with the real libubsubtext.so: a font's record (verdict, size, SHA-256, inode and
         device of the file it was given), random bytes NOT_FONT, a wrong library digest 71, a forced fault 70
         with no core file under an unlimited core size

Needs the 1.82 extract (UB820_V182, a gate test). The large CJK font (at least 10 MiB) and the variable font are
read from UB820_UF_BIG_FONT and UB820_UF_VAR_FONT, by default a Noto Serif JP variable font of the Windows
installation (SIL Open Font License) and Ubuntu's variable Ubuntu font in WSL; missing, the run is INCOMPLETE."""
import hashlib
import os
import shlex
import struct
import sys
from pathlib import Path

BIG_DEFAULT = ('C:/Windows/Fonts/NotoSerifJP-VF.ttf', '/mnt/c/Windows/Fonts/NotoSerifJP-VF.ttf')
VAR_DEFAULT = '/usr/share/fonts/truetype/ubuntu/Ubuntu[wdth,wght].ttf'


def jobs(R):
    root = Path(R.ROOT)
    sys.path.insert(0, str(root / 'tools' / 'fontcheck'))
    import fontcheck_build as FB

    def fontcheck():
        lroot = R.linux(R.ROOT)
        v182 = Path(os.environ.get('UB820_V182', 'missing'))
        fonts = v182 / 'romfs' / 'local' / 'fonts'
        if not (fonts / 'f015003t.ttf').exists():
            R.gate_skip('fontcheck', 'no firmware 1.82 tree; set UB820_V182')
            return True
        ok = True
        tmp = f'{R.TMP}/fontcheck'
        ttf, otf = R.linux(fonts / 'f015003t.ttf'), R.linux(fonts / 'Iwata-ChuuButo-Gothic.otf')
        big = os.environ.get('UB820_UF_BIG_FONT') or next((p for p in BIG_DEFAULT if Path(p).exists()), '')
        big = R.linux(big) if big and Path(big).exists() else ''
        var = os.environ.get('UB820_UF_VAR_FONT') or VAR_DEFAULT
        rc, _ = R.sh(f'test -f {shlex.quote(var)}')
        if rc:
            var = ''
        if not big:
            R.gate_skip('fontcheck large CJK font', 'set UB820_UF_BIG_FONT to a CJK font of 10-16 MiB')
        if not var:
            R.gate_skip('fontcheck variable font', 'set UB820_UF_VAR_FONT')
        # host: the order and the fonts
        san = R.SUBTEXT_SAN
        ftf = R.SB.ft_flags(lroot)
        script, objs = R.SB.host_objects_script(lroot, f'{tmp}-hostft', san, par=R.K.parallel)
        coresrc = [R.linux(root / s) for s in R.SB.CORE_SOURCES]
        args = ' '.join(shlex.quote(a) for a in (ttf, otf, big or '-', var or '-'))
        rc, out = R.sh_script(f'mkdir -p {tmp} && {script} && ' +
                              R.cc_link('gcc', f'-std=gnu11 {R.INCLUDE} -Wall -Wextra -Werror {san} {ftf}',
                                        [R.linux(root / 'tests/tools/fontcheck_test.c'), *coresrc], f'{tmp}/fontcheck_test',
                                        libs=' '.join(objs)) + f' && {tmp}/fontcheck_test {args}')
        lines = [l for l in out.splitlines() if l.startswith(('fontcheck_test', 'order:', 'FAIL'))]
        print('\n'.join(lines) if lines and not rc else 'fontcheck_test FAILED\n' + out[-6000:])
        ok &= not rc
        # link: the program as build.py builds it, its gates
        libc_dir = R.linux(v182 / 'rootfs' / 'lib')
        q = f'{tmp}/qroot'
        cflags = list(R.B.CFLAGS)
        inc = [f'-I{lroot}']
        prod = shlex.join(FB.link_args(cflags, inc, R.linux(root / FB.SOURCE), libc_dir, f'{tmp}/fontcheck'))
        nodrop = shlex.join(FB.link_args(cflags, inc, R.linux(root / FB.SOURCE), libc_dir, f'{tmp}/fontcheck_nodrop',
                                         defines=('UB_FONTCHECK_TEST_NODROP',)))
        so = f'{tmp}/subtext-so'
        rc, out = R.sh_script(
            f'mkdir -p {q}/lib && cp -f {shlex.quote(libc_dir)}/ld-2.20-2014.11.so {shlex.quote(libc_dir)}/{FB.LIBC} '
            f'{shlex.quote(libc_dir)}/{FB.LIBDL} {q}/lib/ && cd {q}/lib && ln -sf ld-2.20-2014.11.so ld-linux-armhf.so.3 && '
            f'ln -sf {FB.LIBC} libc.so.6 && ln -sf {FB.LIBDL} libdl.so.2 && cd - >/dev/null && {prod} && {nodrop} && '
            + R.SB.arm_so_script(lroot, so, libc_dir, par=R.K.parallel))
        if rc:
            print('fontcheck_link FAILED\n' + out[-4000:])
            return False
        reports = [R.sh(f'arm-linux-gnueabihf-readelf {o} {tmp}/fontcheck')[1] for o in ('-dW', '--dyn-syms -W', '-V', '-lW')]
        import re
        target = set(re.findall(r'Name: (GLIBC_[0-9.]+)', R.sh(f'arm-linux-gnueabihf-readelf -V {q}/lib/{FB.LIBC}')[1]))
        gates = FB.check_elf(*reports, target)
        print('fontcheck_link ' + ('passed: NEEDED %s, BIND_NOW, GLIBC_2.4 only, %d pinned imports, no W+X'
                                   % (' '.join(sorted(set(re.findall(r'Shared library: \[([^\]]+)\]', reports[0])))), len(FB.IMPORTS))
                                   if not gates else 'FAILED: ' + '; '.join(gates)))
        ok &= not gates
        # qemu: the extract's ld, libc and libdl
        lib = f'{so}/libubsubtext.so'
        rc, out = R.sh(f'sha256sum {lib}')
        sha = out.split()[0] if not rc and out.split() else '0' * 64
        # the font, and 40,000 pseudo-random bytes (deterministic)
        rc, _ = R.sh(f'cp -f {shlex.quote(ttf)} {tmp}/a.ttf && python3 -c "import sys;sys.stdout.buffer.write('
                     f'bytes(((i*1103515245+12345)>>16)&255 for i in range(40000)))" > {tmp}/r.ttf')
        if rc:
            print('fontcheck_qemu FAILED: no font copies')
            return False

        def run(prog, font, extra='', digest=sha):
            cmd = (f'cd {tmp} && rm -f rep core* qemu_*.core; ulimit -c unlimited; rc=0; '
                   f'qemu-arm -L {q} {tmp}/{prog} v1 {lib} {digest} 7 3 {extra} < {tmp}/{font} > {tmp}/rep || rc=$?; '
                   f'echo "exit $rc"; ls {tmp} | grep -c -E "^(core|qemu_.*\\.core)" || true; stat -c "%i %d %s" {tmp}/{font}; '
                   f'od -An -v -tx1 {tmp}/rep | tr -d " \\n"; echo')
            rc, out = R.sh(cmd)
            lines = out.strip().splitlines()
            try:
                code = int(lines[0].split()[1]); cores = int(lines[1]); ino, dev, size = (int(x) for x in lines[2].split())
                rep = bytes.fromhex(lines[3]) if len(lines) > 3 else b''
            except (ValueError, IndexError):
                return None, out
            return (code, cores, ino, dev, size, rep), out

        def record(rep):
            if len(rep) != 192:
                return None
            magic, k, verdict, detail, seq, size, ino, dev = struct.unpack_from('<IBBHIIII', rep, 0)
            if magic != 0x4b434655 or k != 3 or seq != 7 or any(rep[180:]):
                return None
            return verdict, size, ino, dev, rep[24:56]
        font_sha = hashlib.sha256((fonts / 'f015003t.ttf').read_bytes()).digest()
        checks = []
        got, out = run('fontcheck', 'a.ttf')
        checks.append(('production as an unprivileged user: 71, no record', got and got[0] == 71 and not got[5]))
        got, out = run('fontcheck_nodrop', 'a.ttf')
        rec = record(got[5]) if got else None
        checks.append(('NODROP: a font OK, its size, SHA-256, inode and device', got and got[0] == 0 and rec and rec[0] == 1 and
                       rec[1] == got[4] and rec[4] == font_sha and rec[2] == got[2] & 0xffffffff and rec[3] == got[3] & 0xffffffff))
        got, out2 = run('fontcheck_nodrop', 'r.ttf')
        rec = record(got[5]) if got else None
        checks.append(('NODROP: random bytes NOT_FONT', got and got[0] == 0 and rec and rec[0] == 2))
        got, out3 = run('fontcheck_nodrop', 'a.ttf', 'crash')
        checks.append(('NODROP: a fault ends with 70, no core file', got and got[0] == 70 and got[1] == 0 and not got[5]))
        got, out4 = run('fontcheck_nodrop', 'a.ttf', digest=('1' if sha[0] == '0' else '0') + sha[1:])
        checks.append(('NODROP: another library digest 71', got and got[0] == 71 and not got[5]))
        failed = [n for n, c in checks if not c]
        print('fontcheck_qemu ' + ('passed: ' + '; '.join(n for n, _ in checks) if not failed else
                                   'FAILED: ' + '; '.join(failed) + '\n' + (out + out2 + out3 + out4)[-3000:]))
        ok &= not failed
        return ok
    return [('fontcheck', fontcheck)]
