"""The one stick store and the ufs v3 tool, run by tests/run_tests.py.

Every command runs in the job's own bubblewrap sandbox (a private /tmp): the store and the tool use
the fixed paths /tmp/.ub820/store/..., the tests their worlds under /tmp (store_core_test's sysfs
/tmp/w with a FIFO for /dev/sdX, the fake stick /tmp/fake). Without the sandbox they run under the
suite's fixture lock.

  store_volume_test   H: platform/store/volume.c (partition tables, the FAT32 walk, extents), address,
                      undefined and alignment sanitizers
  store_ufs3_test     H: the real ufs v3 tool (-DUB_UFS_TOOL) against a fake libufs: identity, tie,
                      write and read sequences, every call boundary, records, descriptors
  store_ufs3_exfat    H: the same test with the fake stick an exFAT volume (-DUB_FAKE_STICK_EXFAT): every
                      case again on exFAT (XU1), XU2 a mount's marks, XU4's STRUCT case
  store_grammar_test  H: platform/store/ufs_grammar.h against every trace the tool emits and every
                      single-record mutation of them
  engage_loop_test    H: engage's loop (platform/supervisor/engage_bus.c) with the real store on the
                      scripted tool, the real bus server and a client, the SYSTEM and CONFIG owners
  store_core_test     H: platform/store/store.c through its pull API with the scripted tool
                      store_fake_ufs (built next to it: the test reads it beside its own binary);
                      O1 takes the stick destinations from the headers that define them, hostkey.h's
                      through the compiler's macro dump (that header compiles only inside its module)
  store_exfat_test    H: platform/store/volume.c's exFAT implementation and the one acceptance path against
                      exfat_image.h's images (the conformance matrix rows XV1-XV13, XE1-XE3, XE6)
  exfat_stock_oracle  H+Q: the player's stock libufs (the 1.82 and 1.85 extracts under qemu-arm, their own
                      libc) writes, renames (a replacing one too), unlinks and mkdirs on mkfs.exfat images of
                      every allocation layout, MBR-partitioned too; every native code, fsck.exfat clean; the
                      reader (volume.c) then locates each volume, keeps its digest across the mount and reads
                      every file byte-exact; a NoFatChain control file read by both (tests/platform/store/stock/;
                      needs UB820_V182 with v185 beside it and exfatprogs: missing = gate skip)
  exfat_image_fsck    H: the store_exfat_test images fsck.exfat must call clean (exfatprogs: UB820_FSCK_EXFAT,
                      else ~/ub-tools/exfatprogs/root/usr/sbin/fsck.exfat, else PATH; missing = gate skip)
  volume_statics      B: volume.c compiled -fPIC for the host and for ARM has no mutable static (objdump -t:
                      no object in .bss, .data or common): a payload thread owns its scratch
  store_volume_arm    Q: store_volume_test static for ARMv7 Thumb under qemu-arm -cpu cortex-a9
  store_exfat_arm     Q: store_exfat_test the same (the parser's 32-bit ABI)
  store_ufs3_arm      Q: store_ufs3_test the same (the player's struct layouts, the kernel stat64
                      call, 32-bit longs; the grammar header runs inside it for every record)
  store_ufs3_exfat_arm Q: store_ufs3_exfat the same
  audmem_test         H: platform/supervisor/audmem.c, the audio memory file's grammar and projection
  audmem_arm          Q: audmem_test static for ARMv7 Thumb under qemu-arm (rows at odd offsets)
  storage_set_test    H: platform/store/storage_set.c, the storage set of the running player:
                      every transition of the whole-row match, the kernel notes parser, the generated
                      storage_sets.h well-formed
  storage_set_arm     Q: storage_set_test static for ARMv7 Thumb under qemu-arm -cpu cortex-a9
  storage_set_extracts H: storage_set_test with the 1.82 and 1.85 extracts (UB820_V182 and its sibling
                      v185): each firmware's 7 files at their player paths hash to its generated row, and
                      both are set 1 (a gate test)
  submem_cover_test   H: K14 on the REAL bus (server.c, client.c over AF_UNIX, one session slot) and
                      the real store: a deferred COMMIT frozen, its producer process killed (GONE), the session
                      kept until the store settles the ref, the value on the stick, the slot free again
  ufs3_arm_link       L: tests/platform/store/ufs3_arm_link.sh, the tool linked for the player as
                      build.py links it (against the 1.82 libc 2.20 and libufs.so): GLIBC_2.4
                      only, the pinned imports, linux44_check; needs UB820_V182 (a gate test)
  ufs3_exit_scan      S: tests/platform/store/ufs3_exit_scan.py --self-test, the tool's exit funnel on
                      its source with its negative controls
"""
import shlex
import subprocess
import sys
from pathlib import Path

# the host build with ASan, UBSan and alignment checks; the ARM build static for the player's 32-bit ABI
HOST_SAN = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O1 -g -fsanitize=address,undefined,alignment '
            '-fno-sanitize-recover=all -fno-omit-frame-pointer -DUB_HOST_TEST')
ARM_STATIC = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O1 -g -static -mthumb -march=armv7-a -mfpu=neon '
              '-mfloat-abi=hard -DUB_HOST_TEST')
TOOL = ['tools/ufs/ufs3.c', 'tools/ufs/ufs3_disk.c','platform/store/tie.c','platform/store/raw.c', 'tools/ufs/ufs3_os.c', 'platform/store/volume.c', 'platform/store/ident.c']
TESTS = {
    'store_writer_test': (['tests/platform/store/store_writer_test.c', 'platform/store/volume.c'], ''),
    'store_volume_test': (['tests/platform/store/store_volume_test.c', 'platform/store/volume.c'], ''),
    'store_exfat_test': (['tests/platform/store/store_exfat_test.c', 'platform/store/volume.c'], ''),
    'store_ufs3_test': (['tests/platform/store/store_ufs3_test.c', *TOOL], '-DUB_UFS_TOOL'),
    # the same test on an exFAT fake stick (fake_stick.h's exFAT world)
    'store_ufs3_exfat': (['tests/platform/store/store_ufs3_test.c', *TOOL], '-DUB_UFS_TOOL -DUB_FAKE_STICK_EXFAT'),
    'store_grammar_test': (['tests/platform/store/store_grammar_test.c', *TOOL], '-DUB_UFS_TOOL'),
    'store_core_test': (['tests/platform/store/store_core_test.c', 'platform/store/store.c', 'platform/store/ident.c',
                         'platform/bus/json.c', 'platform/bus/sys.c', 'platform/store/volume.c'], ''),
    # engage's loop with the real store, bus, SYSTEM and CONFIG owners
    'engage_loop_test': (['tests/platform/supervisor/engage_loop_test.c', 'platform/supervisor/engage_bus.c',
                          'platform/supervisor/audmem.c', 'features/audio/clip/geometry.c', 'features/audio/format/lpcm.c', 'features/audio/format/qual.c',
                          'tests/platform/supervisor/engage_audio_stubs.c',
                          'platform/supervisor/system.c', 'platform/supervisor/config.c', 'platform/store/storage_set.c', 'platform/store/engage_cfg.c', 'platform/store/store.c',
                          'platform/store/ident.c', 'platform/bus/server.c', 'platform/bus/client.c', 'platform/bus/link.c',
                          'platform/bus/json.c', 'platform/bus/sys.c', 'platform/bus/dirs.c', 'platform/bus/blob.c',
                          'platform/bus/blob_reap.c', 'platform/os/sys.c', 'platform/os/fs.c', 'platform/log/log.c', 'platform/log/line.c'], ''),
    'storage_set_test': (['tests/platform/store/storage_set_test.c', 'platform/store/storage_set.c'], ''),
    # the audio memory file's grammar and projection alone (host alignment checks, ARM under qemu)
    'audmem_test': (['tests/platform/supervisor/audmem_test.c', 'platform/supervisor/audmem.c'], ''),
    # engage's audio owner and memory overlay on the real store (its bus boundary stubbed in the test)
    'audio_memory_test': (['tests/platform/supervisor/audio_memory_test.c', 'platform/supervisor/audmem.c', 'platform/store/store.c',
                           'features/audio/clip/geometry.c', 'features/audio/format/lpcm.c', 'features/audio/format/qual.c',
                           'platform/store/ident.c', 'platform/store/volume.c', 'platform/bus/json.c', 'platform/bus/sys.c',
                           'platform/os/sys.c', 'platform/os/fs.c', 'platform/log/log.c', 'platform/log/line.c'],
                          '-ffunction-sections -fdata-sections -Wl,--gc-sections'),
    # K14: the real bus server and client (the bus tests' SERVICE sources) with the real store;
    # UB_BUS_ROOT is added per binary below, as bus_jobs.py does
    'submem_cover_test': (['tests/platform/store/submem_cover_test.c', 'platform/store/store.c', 'platform/store/ident.c',
                           'platform/bus/sys.c', 'platform/bus/link.c', 'platform/bus/json.c', 'platform/bus/server.c',
                           'platform/bus/client.c', 'platform/bus/report.c', 'platform/bus/blob.c', 'platform/bus/blob_reap.c'],
                          '-pthread'),
}
FAKE_UFS = ['tests/platform/store/store_fake_ufs.c']


def jobs(R):
    root = Path(R.ROOT)

    def link_cmd(out, cc, flags, sources, extra):
        src = [R.linux(root / p) for p in sources]
        return R.cc_link(cc, f'{flags} {extra} {R.INCLUDE}', src, out, f'{flags} {extra}')

    def run(name, base, arm, args=''):
        sources, extra = TESTS[base]
        cc, flags, runner = ('arm-linux-gnueabihf-gcc', ARM_STATIC, 'qemu-arm -cpu cortex-a9 ') if arm else ('gcc', HOST_SAN, '')
        if base == 'store_core_test':
            # O1: hostkey.h's destination macros, as the preprocessor defines them
            ssh = R.linux(root / 'features' / 'ssh')
            dump = (f'gcc -std=gnu11 -dM -E {R.INCLUDE} -I{shlex.quote(ssh)} -include {shlex.quote(R.linux(root / "platform/store/ufs_abi.h"))} '
                    f'{shlex.quote(ssh + "/hostkey.h")} | grep -E "^#define STICK_HOSTKEY(_BAD)? " > {R.TMP}/o1_hostkey.h')
            extra = f'{extra} -include {R.TMP}/o1_hostkey.h'
        # a test that reads store_fake_ufs beside its own binary gets a directory of its own: two such
        # jobs can run at once, and relinking a shared copy could interrupt the other job's read
        if base == 'submem_cover_test':
            extra = f"{extra} '-DUB_BUS_ROOT=\"{R.TMP}/{name}.bus\"'"
        fake = base in ('store_core_test', 'engage_loop_test', 'submem_cover_test', 'audio_memory_test')
        exe = f'{R.TMP}/{name}.d/{name}' if fake else f'{R.TMP}/{name}'
        cmd = (f'mkdir -p {R.TMP}/{name}.d && ' if fake else '') + link_cmd(exe, cc, flags, sources, extra)
        if base == 'store_core_test':
            cmd = dump + ' && ' + cmd
        if fake:
            cmd += ' && ' + link_cmd(f'{R.TMP}/{name}.d/store_fake_ufs', 'gcc', HOST_SAN, FAKE_UFS, '')
        rc, out = R.sh(cmd)
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        # from the run directory: the tests leave nothing in source/
        rc, out = R.sh(f'cd {R.TMP} && {R.FIXTURE_LOCK} {runner}{exe}{args}')
        line = [l for l in out.splitlines() if l.startswith(base + ' ')]
        good = not rc and bool(line) and ' passed' in line[-1]
        print(line[-1].replace(base, name, 1) if good else f'{name} FAILED' + chr(10) + out[-6000:])
        return good

    def arm_link():
        import os
        v182 = os.environ.get('UB820_V182')
        if not (v182 and (Path(v182) / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()):
            if R.QUICK:
                print('ufs3_arm_link skipped (--quick, no firmware tree)')
            else:
                R.gate_skip('ufs3_arm_link', 'set UB820_V182 to the v182 extract')
            return True
        rc, out = R.sh(f'sh tests/platform/store/ufs3_arm_link.sh . {shlex.quote(R.linux(v182))} {R.TMP}/ufs3_link')
        line = [l for l in out.splitlines() if l.startswith('ufs3 ARM link: ')]
        good = not rc and bool(line)
        print(line[-1].replace('ufs3 ARM link: ', 'ufs3_arm_link passed: ', 1) if good else 'ufs3_arm_link FAILED' + chr(10) + out[-6000:])
        return good

    def extracts():
        import os
        v182 = os.environ.get('UB820_V182')
        v185 = v182 and Path(v182).parent / 'v185'
        if not (v182 and (Path(v182) / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()
                and (v185 / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()):
            if R.QUICK:
                print('storage_set_extracts skipped (--quick, no firmware trees)')
            else:
                R.gate_skip('storage_set_extracts', 'set UB820_V182 to the v182 extract (with v185 beside it)')
            return True
        return run('storage_set_extracts', 'storage_set_test', False,
                   f' {shlex.quote(R.linux(v182))} {shlex.quote(R.linux(str(v185)))}')

    def exfat_fsck():
        import os
        fsck = os.environ.get('UB820_FSCK_EXFAT') or '$HOME/ub-tools/exfatprogs/root/usr/sbin/fsck.exfat'
        rc, out = R.sh(f'f={fsck}; [ -x "$f" ] || f=$(command -v fsck.exfat); [ -x "$f" ] && echo "$f"')
        path = out.strip().splitlines()[-1] if not rc and out.strip() else ''
        if not path:
            if R.QUICK:
                print('exfat_image_fsck skipped (--quick, no fsck.exfat)')
            else:
                R.gate_skip('exfat_image_fsck', 'no fsck.exfat: set UB820_FSCK_EXFAT (exfatprogs)')
            return True
        sources, extra = TESTS['store_exfat_test']
        exe = f'{R.TMP}/exfat_image_fsck'
        rc, out = R.sh(link_cmd(exe, 'gcc', HOST_SAN, sources, extra))
        if rc:
            print('exfat_image_fsck BUILD FAILED' + chr(10) + out[-6000:])
            return False
        rc, out = R.sh(f'cd {R.TMP} && rm -rf xfsck && mkdir xfsck && {exe} --save {R.TMP}/xfsck > xfsck/log 2>&1; n=0; bad=0; '
                       f'for i in xfsck/*.img; do n=$((n+1)); {shlex.quote(path)} -n "$i" > "$i.fsck" 2>&1 || {{ bad=1; echo "$i:"; cat "$i.fsck"; }}; done; '
                       f'[ $n -ge 6 ] || {{ echo "only $n images"; bad=1; }}; echo "images=$n"; exit $bad')
        line = [l for l in out.splitlines() if l.startswith('images=')]
        good = not rc and bool(line)
        print(f'exfat_image_fsck passed: {line[-1][7:]} images clean under {path}' if good else 'exfat_image_fsck FAILED' + chr(10) + out[-6000:])
        return good

    def stock_oracle():
        # the player's stock libufs (both extracts) writes, the reader reads (tests/platform/store/stock/)
        import os
        v182 = os.environ.get('UB820_V182')
        v185 = v182 and Path(v182).parent / 'v185'
        if R.QUICK:
            print('exfat_stock_oracle skipped (--quick)')
            return True
        if not (v182 and (Path(v182) / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()
                and (v185 / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()):
            R.gate_skip('exfat_stock_oracle', 'set UB820_V182 to the v182 extract (with v185 beside it)')
            return True
        tools = {}
        for t, env in (('mkfs.exfat', 'UB820_MKFS_EXFAT'), ('fsck.exfat', 'UB820_FSCK_EXFAT')):
            given = os.environ.get(env) or f'$HOME/ub-tools/exfatprogs/root/usr/sbin/{t}'
            rc, out = R.sh(f'f={given}; [ -x "$f" ] || f=$(command -v {t}); [ -x "$f" ] && echo "$f"')
            tools[t] = out.strip().splitlines()[-1] if not rc and out.strip() else ''
        if not all(tools.values()):
            R.gate_skip('exfat_stock_oracle', 'no mkfs.exfat/fsck.exfat: set UB820_MKFS_EXFAT and UB820_FSCK_EXFAT (exfatprogs)')
            return True
        stock = R.linux(root / 'tests/platform/store/stock')
        exe = f'{R.TMP}/exfat_oracle_reader'
        rc, out = R.sh(link_cmd(exe, 'gcc', HOST_SAN, ['tests/platform/store/stock/exfat_oracle_reader.c', 'platform/store/volume.c'], ''))
        if rc:
            print('exfat_stock_oracle BUILD FAILED' + chr(10) + out[-6000:])
            return False
        rc, out = R.sh(f'cd {R.TMP} && python3 {shlex.quote(stock)}/exfat_stock_oracle.py --stock {shlex.quote(stock)} --reader {exe} '
                       f'--mkfs {shlex.quote(tools["mkfs.exfat"])} --fsck {shlex.quote(tools["fsck.exfat"])} --work {R.TMP}/xoracle '
                       f'{shlex.quote(R.linux(v182))} {shlex.quote(R.linux(str(v185)))}')
        line = [l for l in out.splitlines() if l.startswith('exfat_stock_oracle passed')]
        good = not rc and bool(line)
        print(line[-1] if good else 'exfat_stock_oracle FAILED' + chr(10) + out[-8000:])
        return good

    def volume_statics():
        # the mutable-static gate: volume.c compiled position-independent (as a payload links it) for the
        # host and for ARM; no object symbol in a writable section (.bss*, .data, .data.* other than
        # .data.rel.ro*, common). Const tables holding pointers sit in .data.rel.ro: read-only after relocation.
        src = R.linux(root / 'platform/store/volume.c')
        res = []
        for cc, flags in (('gcc', '-std=gnu11 -O2 -Wall -Werror -fPIC'),
                          ('arm-linux-gnueabihf-gcc', '-std=gnu11 -O2 -Wall -Werror -fPIC -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard')):
            obj = f'{R.TMP}/volume_statics_{cc}.o'
            od = 'objdump' if cc == 'gcc' else 'arm-linux-gnueabihf-objdump'
            rc, out = R.sh(f'{cc} {flags} {R.INCLUDE} -c {shlex.quote(src)} -o {obj} && {od} -t {obj}')
            if rc:
                print('volume_statics BUILD FAILED' + chr(10) + out[-4000:])
                return False
            syms = [l.split() for l in out.splitlines() if '	' in l or ' O ' in l]
            bad, seen = [], False
            for l in out.splitlines():
                f = l.split()
                if len(f) < 4:
                    continue
                if f[-1] == 'ub_vol_locate':
                    seen = True
                sec = next((x for x in f if x.startswith('.') or x == '*COM*'), '')
                writable = sec.startswith('.bss') or sec == '.data' or sec == '*COM*' or                     (sec.startswith('.data.') and not sec.startswith('.data.rel.ro'))
                if writable and ' O ' in f' {l} ':
                    bad.append(f'{f[-1]} in {sec}')
            if bad or not seen:
                print('volume_statics FAILED: ' + cc + ' ' + '; '.join(bad or ['ub_vol_locate missing']))
                return False
            res.append(cc)
        print('volume_statics passed: no object in a writable section of volume.o (' + ', '.join(res) + ')')
        return True

    def exit_scan():
        r = subprocess.run([sys.executable, str(root / 'tests/platform/store/ufs3_exit_scan.py'), '--self-test', str(root)],
                           capture_output=True, text=True)
        print((r.stdout + r.stderr).strip() or 'ufs3_exit_scan FAILED (no output)')
        return not r.returncode

    return [*[(n, lambda n=n: run(n, n, False)) for n in TESTS],
            ('store_writer_arm', lambda: run('store_writer_arm', 'store_writer_test', True)),
            ('store_volume_arm', lambda: run('store_volume_arm', 'store_volume_test', True)),
            ('store_exfat_arm', lambda: run('store_exfat_arm', 'store_exfat_test', True)),
            ('exfat_image_fsck', exfat_fsck),
            ('volume_statics', volume_statics),
            ('store_ufs3_arm', lambda: run('store_ufs3_arm', 'store_ufs3_test', True)),
            ('store_ufs3_exfat_arm', lambda: run('store_ufs3_exfat_arm', 'store_ufs3_exfat', True)),
            ('exfat_stock_oracle', stock_oracle),
            ('storage_set_arm', lambda: run('storage_set_arm', 'storage_set_test', True)),
            ('audmem_arm', lambda: run('audmem_arm', 'audmem_test', True)),
            ('storage_set_extracts', extracts),
            ('ufs3_arm_link', arm_link), ('ufs3_exit_scan', exit_scan)]
