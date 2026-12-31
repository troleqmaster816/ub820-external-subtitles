"""External audio's jobs for tests/run_tests.py (features/audio):

  clip_test          tests/features/audio/clip_test.c on the host with ASan, UBSan and the alignment sanitizer
  clip_arm           the same test static for ARMv7 Thumb (the payloads' flags) under qemu-arm (the ARM parser
                     test), and every clip source compiled as payload code (-ffreestanding -nostdlib -fPIC): no
                     import beyond memcpy/memset/memmove, no division helper
  clip_stock_parse   tests/features/audio/clip_stock_test.py: compositions and clip information loaded by stock
                     apl_bdv 1.82 and 1.85 under Unicorn through stock's own IFO readers, with Helper's IFO hooks
                     (tests/hosts/bdv/audio_ifo_host.c, a host library) answering the open and the size, over
                     synthetic and recorded playlists (synthetic, corpus, controls, loader_reads, refusals), and stock's
                     changes and STARTs of a sound with the payload's own ARM hooks inside (s_...)

  audio_test         tests/hosts/bdv/audio_test.c: apl_bdv's native core and hooks (hosts/bdv/audio.c,
                     audio_hooks.c) on the host with ASan, UBSan and the alignment sanitizer
  audio_tsan         the same test's threaded case (a real worker, canceller, closer and getter beside the
                     reader) under TSan
  audio_arm          audio_test static for ARMv7 Thumb (the payloads' flags) under qemu-arm
  audio_ctl, audio_ctl_arm   playback transitions, including recorded pauses, seeks and stalls
  audio_walk         walk/walk.py: the whole chain (reader, worker, controller, engage, page client, decoder child) through directed and
                     random evenings of a viewer in virtual time, over generated tracks
  samples_test       tests/features/audio/samples.py: the samples' one copy on WSL's own disk, from which every job reads them
  wav_test, wav_arm           WAV grammar with FFmpeg input
  cbr_test, cbr_arm           native LPCM layout, coded frame checks and silence generation

clip_stock_parse requires both firmware extracts (UB820_FIRMWARE_DIR = the 1.82
appfs/dtvrec/bin, 1.85 next to it, or UB820_FIRMWARE_DIR_185) and the recorded disc playlists (UB820_MPLS_CORPUS,
a list of folders separated by os.pathsep). The served case needs UB820_AUDIO_SERVED, the folder with
its reference set (described at served in clip_stock_test.py). Missing inputs make the run
INCOMPLETE."""
import os
import re
import shlex
from pathlib import Path

from samples import sample

CLIP_SOURCES = ['features/audio/clip/geometry.c', 'features/audio/clip/grammar.c', 'features/audio/clip/mpls.c',
                'features/audio/clip/clpi.c', 'features/audio/clip/ts.c', 'features/audio/format/cbr.c',
                'features/audio/format/lpcm.c', 'features/audio/format/frame.c', 'features/audio/format/silence.c', 'features/audio/format/qual.c',
                'features/audio/model/damage.c']
IO_SOURCES = ['platform/store/volume.c', 'platform/store/ident.c', 'platform/os/fs.c', 'features/subtitles/helper/disc_id.c']
TEST = 'tests/features/audio/clip_test.c'
IFO_HOST = 'tests/hosts/bdv/audio_ifo_host.c'      # Helper's IFO open and size hooks as a host library for clip_stock_parse
STOCK_HOOKS = ['hosts/bdv/audio.c', 'hosts/bdv/audio_hooks.c', 'tests/hosts/bdv/audio_stock_arm.c', *CLIP_SOURCES[:3]]   # the payload's own hooks for ARM, and their state
ARMF = '-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing'


def jobs(R):
    root = Path(R.ROOT)

    def srcs(*extra):
        return [R.linux(root / s) for s in (*extra, *CLIP_SOURCES)]

    def clip_test():
        flags = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -O1 -g '
                 '-fsanitize=address,undefined,alignment,pointer-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer')
        rc, out = R.sh(R.cc_link('gcc', f'{flags} {R.INCLUDE}', srcs(TEST), f'{R.TMP}/clip_test', flags) + f' && {R.TMP}/clip_test')
        line = [l for l in out.splitlines() if l.startswith('clip_test passed')]
        print(line[-1] if line and not rc else 'clip_test FAILED\n' + out[-6000:])
        return not rc and bool(line)

    def clip_arm():
        good = True
        rc, out = R.sh(R.cc_link('arm-linux-gnueabihf-gcc', f'-std=gnu11 -static {ARMF} -DUB_HOST_TEST {R.INCLUDE}', srcs(TEST),
                                 f'{R.TMP}/clip_test_arm') + f' && qemu-arm -cpu cortex-a9 {R.TMP}/clip_test_arm')
        line = [l for l in out.splitlines() if l.startswith('clip_test passed')]
        if rc or not line:
            print('clip_arm FAILED: clip_test under qemu-arm\n' + out[-4000:])
            good = False
        imports = set()
        for s in CLIP_SOURCES:
            o = f'{R.TMP}/clip_pic_{Path(s).stem}.o'
            rc, out = R.sh(f'arm-linux-gnueabihf-gcc -std=gnu11 {ARMF} -ffreestanding -nostdlib -fPIC -fno-stack-protector {R.INCLUDE} '
                           f'-c {shlex.quote(R.linux(root / s))} -o {o} && arm-linux-gnueabihf-nm -u {o} && arm-linux-gnueabihf-objdump -d {o}')
            if rc:
                print(f'clip_arm FAILED: {s} as payload code\n' + out[-2000:])
                good = False
                continue
            und = set(re.findall(r'^\s+U (\S+)$', out, re.M))
            imports |= {u for u in und if not u.startswith('ub_')}
            if re.search(r'__aeabi_[iu]?l?div|__aeabi_[iu]?l?mod|\b[su]div\b', out):
                print(f'clip_arm FAILED: {s} needs division')
                good = False
        if imports - {'memcpy', 'memset', 'memmove'}:
            print('clip_arm FAILED: payload imports ' + ' '.join(sorted(imports)))
            good = False
        if good:
            print('clip_arm passed: clip_test under qemu-arm (cortex-a9, Thumb, -Os); the clip sources as payload code import '
                  + (' '.join(sorted(imports)) or 'nothing') + ', no division')
        return good

    def clip_stock_parse():
        fw = os.environ.get('UB820_FIRMWARE_DIR')
        f185 = os.environ.get('UB820_FIRMWARE_DIR_185') or (str(Path(fw).parents[3] / 'v185' / 'appfs' / 'dtvrec' / 'bin') if fw else '')
        if not (fw and (Path(fw) / 'apl_bdv').is_file() and (Path(f185) / 'apl_bdv').is_file()):
            R.gate_skip('clip_stock_parse', 'set UB820_FIRMWARE_DIR to the 1.82 appfs/dtvrec/bin directory and UB820_FIRMWARE_DIR_185 to its 1.85 counterpart')
            return True
        corpus = [p for p in (os.environ.get('UB820_MPLS_CORPUS') or '').split(os.pathsep) if p]
        corpus = [c for c in corpus if Path(c).is_dir()]
        if not corpus:
            R.gate_skip('clip_stock_parse', 'no recorded disc playlists; set UB820_MPLS_CORPUS')
            return True
        flags = '-std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST'
        so = f'{flags} -pthread -fPIC'
        arm = ('-shared -fPIC -nostdlib -fno-stack-protector -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror '
               '-Wl,--hash-style=sysv -Wl,--build-id=none')     # the flags of build.py's compile_payloads
        served = os.environ.get('UB820_AUDIO_SERVED')
        if not served and (not os.environ.get('UB820_TEST_CASE') or {'served', 'served_first'} & set(os.environ['UB820_TEST_CASE'].split(','))):
            R.gate_skip('served', 'set UB820_AUDIO_SERVED to the 255 release fixtures')
        reference = 'UB820_AUDIO_SERVED=' + shlex.quote(R.linux(served)) if served else ''
        args = ' '.join(shlex.quote(R.linux(x)) for x in (fw, f185, *corpus))
        rc, out = R.sh(R.cc_link('gcc', f'{flags} {R.INCLUDE}', srcs(TEST), f'{R.TMP}/clip_dump', flags) + ' && '
                       + R.cc_link('gcc', f'{so} {R.INCLUDE}', srcs(IFO_HOST, *with_bus), f'{R.TMP}/audio_ifo_host.so', f'{so} -shared -Wl,--no-undefined') + ' && '
                       + R.cc_link('arm-linux-gnueabihf-gcc', f'{arm} {R.INCLUDE}', [R.linux(root / s) for s in STOCK_HOOKS], f'{R.TMP}/audio_stock_arm.so', arm)
                       + f' && {reference} UB820_SERVED_JOBS={min(5,R.JOBS)} python3 tests/features/audio/clip_stock_test.py {R.TMP}/clip_dump {R.TMP}/audio_ifo_host.so {R.TMP}/audio_stock_arm.so {R.TMP}/clip_stock {args}')
        line = [l for l in out.splitlines() if l.startswith('clip_stock_parse passed')]
        print(line[-1] if line and not rc else 'clip_stock_parse FAILED\n' + out[-6000:])
        return not rc and bool(line)

    def libavd_identity():
        # The libavd identity features/audio/module.c pins for each verified apl_bdv build (the filter's caller image)
        # equals the sha256 of that firmware's libavd.so in the extracts. One case, "digests" (UB820_TEST_CASE).
        import hashlib, re
        case = [c for c in os.environ.get('UB820_TEST_CASE', '').split(',') if c]
        if case and 'digests' not in case:
            print('libavd_identity FAILED: UB820_TEST_CASE names no case'); return False
        fw = os.environ.get('UB820_FIRMWARE_DIR')
        f185 = os.environ.get('UB820_FIRMWARE_DIR_185') or (str(Path(fw).parents[3] / 'v185' / 'appfs' / 'dtvrec' / 'bin') if fw else '')
        libs = {'1.82': Path(fw) / '..' / 'lib' / 'libavd.so' if fw else None, '1.85': Path(f185) / '..' / 'lib' / 'libavd.so' if f185 else None}
        if not all(l and l.is_file() for l in libs.values()):
            R.gate_skip('libavd_identity', 'set UB820_FIRMWARE_DIR to the 1.82 appfs/dtvrec/bin directory and UB820_FIRMWARE_DIR_185 to its 1.85 counterpart')
            return True
        pinned = dict(re.findall(r'firmware,"(1\.8[0-9])"\)\s*\?\s*"([0-9a-f]{64})"', (root / 'features/audio/module.c').read_text()))
        real = {k: hashlib.sha256(l.read_bytes()).hexdigest() for k, l in libs.items()}
        good = pinned == real
        print('libavd_identity passed: the pinned libavd digests equal the 1.82 and 1.85 extracts' if good
              else 'libavd_identity FAILED: case digests: pinned %r, extracts %r' % (pinned, real))
        return good

    AUD = 'tests/hosts/bdv/audio_test.c'

    # Exercise decoder observations through the real serialized controller.
    native = [*IO_SOURCES, 'hosts/bdv/audio_host.c', 'hosts/bdv/audio_ctl.c', 'features/audio/model/identity.c']

    with_bus = native + ['platform/bus/client.c', 'platform/bus/link.c', 'platform/bus/sys.c']

    def run_audio(name, cc, flags, out, cmd, want, test=AUD, extra=with_bus):
        rc, text = R.sh(R.cc_link(cc, f'{flags} {R.INCLUDE}', srcs(test, *extra), f'{R.TMP}/{out}', flags) + f' && {cmd}')
        line = [l for l in text.splitlines() if l.startswith(want)]
        for value in text.splitlines():
            if value.startswith(('carry memory ', 'Run A wired:', 'large exFAT ', 'index budget ')):
                print(name, value)
        print(line[-1] if line and not rc else f'{name} FAILED' + chr(10) + text[-6000:])
        return not rc and bool(line)

    def audio_test():
        flags = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -pthread -O1 -g '
                 '-fsanitize=address,undefined,alignment,pointer-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer')
        return host_replay('audio_test', 'gcc', flags, '')

    def host_replay(name, cc, flags, prefix):
        cases = os.environ.get('UB820_TEST_CASE', '').split(',')
        exe = f'{R.TMP}/{name}'
        cmd = prefix + exe
        if not cases[0] or 'host_run_a' in cases:
            path = os.environ.get('UB820_AUDIO_RUN_A')
            if not path or Path(path).name.casefold() != 'probe.log' or not Path(path).is_file():
                R.gate_skip(name, 'missing audio replay, set UB820_AUDIO_RUN_A')
                return True
            cmd = f'python3 tests/hosts/bdv/audio_ctl_trace.py {shlex.quote(R.linux(path))} {exe}.trace && {cmd} {exe}.trace'
        return run_audio(name, cc, flags, name, cmd, 'audio_test passed')

    def audio_tsan():
        flags = '-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -Wno-tsan -DUB_HOST_TEST -pthread -O1 -g -fsanitize=thread'
        name = 'audio_tsan'
        return run_audio(name, 'gcc', flags, name, f'env TSAN_OPTIONS=halt_on_error=1:exitcode=66 setarch "$(uname -m)" -R {R.TMP}/{name} --threads',
                         'audio_test passed (threads)')

    def audio_arm():
        return host_replay('audio_arm', 'arm-linux-gnueabihf-gcc', f'-std=gnu11 -static -pthread {ARMF} -DUB_HOST_TEST',
                           'qemu-arm -cpu cortex-a9 ')

    CBR = 'tests/features/audio/cbr_test.c'
    TOOLF = ('-std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -fsanitize=address,undefined '
             '-fno-sanitize-recover=all')

    def cbr_test():
        flags = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -O1 -g '
                 '-fsanitize=address,undefined,alignment,pointer-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer')
        return run_audio('cbr_test', 'gcc', flags, 'cbr_test', f'{R.TMP}/cbr_test', 'cbr_test passed', CBR, [])

    def cbr_arm():
        return run_audio('cbr_arm', 'arm-linux-gnueabihf-gcc', f'-std=gnu11 -static {ARMF} -DUB_HOST_TEST', 'cbr_test_arm',
                         f'qemu-arm -cpu cortex-a9 {R.TMP}/cbr_test_arm', 'cbr_test passed', CBR, [])

    def wav(arm):
        name = 'wav_arm' if arm else 'wav_test'
        exe = f'{R.TMP}/{name}'
        flags = ('-std=gnu11 -static ' + ARMF if arm else TOOLF + ' -fsanitize=alignment,pointer-overflow')
        cc = 'arm-linux-gnueabihf-gcc' if arm else 'gcc'
        run = ('qemu-arm -cpu cortex-a9 ' if arm else '') + exe
        cases = os.environ.get('UB820_TEST_CASE', '').split(',')
        fixtures = ''
        if not cases[0] or 'wav_real' in cases or 'wav_decoded' in cases:
            gen = 'ffmpeg -nostdin -loglevel error -f lavfi -i sine=sample_rate=48000:duration=0.1 -ac 2'
            g44 = gen.replace('sample_rate=48000', 'sample_rate=44100')
            fixtures = (f'{gen} -c:a pcm_f32le {exe}.wav && {gen} -c:a pcm_s24le {exe}.w64 && '
                        f'{g44} -c:a pcm_s16le {exe}-44.wav && {g44} -c:a pcm_f32le {exe}-44f.w64 && ')
        return run_audio(name, cc, flags, name, fixtures + f'{run} {exe}.wav {exe}.w64 {exe}-44.wav {exe}-44f.w64',
                         'wav_test passed', 'tests/features/audio/wav_test.c', [])

    def controller(arm):
        name = 'audio_ctl_arm' if arm else 'audio_ctl'
        cc = 'arm-linux-gnueabihf-gcc' if arm else 'gcc'
        flags = ('-std=gnu11 -static ' + ARMF if arm else TOOLF + ' -fsanitize=alignment,pointer-overflow')
        files = ['tests/hosts/bdv/audio_ctl_test.c', 'hosts/bdv/audio_ctl.c']
        exe = f'{R.TMP}/{name}'
        run = ('qemu-arm -cpu cortex-a9 ' if arm else '') + exe
        want = 'audio_ctl_test passed'
        cases = os.environ.get('UB820_TEST_CASE', '').split(',')
        fixture = 'true'
        if not cases[0] or set(cases) & {'healthy_ac3_tail', 'run_a_starved_legs', 'pause_no_stall', 'seek_restart_no_stall'}:
            path = os.environ.get('UB820_AUDIO_RUN_A')
            if not path or Path(path).name.casefold() != 'probe.log' or not Path(path).is_file():
                R.gate_skip(name, 'missing audio replay, set UB820_AUDIO_RUN_A')
                return True
            fixture = f'python3 tests/hosts/bdv/audio_ctl_trace.py {shlex.quote(R.linux(path))} {exe}.bin'
        rc, out = R.sh(R.cc_link(cc, f'{flags} {R.INCLUDE}', [R.linux(root / s) for s in files], exe, flags)
                       + f' && {fixture} && {run} {exe}.bin')
        good = not rc and want in out.splitlines()
        if good:
            print('\n'.join(line for line in out.splitlines() if line.startswith('Run A ')))
        print(name + (' passed' if good else ' FAILED\n' + out[-6000:]))
        return good

    def media(var, folder):
        # The samples' copy on WSL's own disk (samples.py); the job stops here when it cannot be made.
        return f' && {var}=$(python3 tests/features/audio/samples.py {shlex.quote(R.linux(folder))}) && export {var}'

    def samples_test():
        rc, out = R.sh('python3 tests/features/audio/samples_test.py')
        print(out[-3000:].rstrip())
        return not rc and 'samples_test passed' in out.splitlines()

    def flac(arm):
        name='flac_arm' if arm else 'flac_test'
        ff=R.ffmpeg_prefix('arm' if arm else 'host')
        exe=f'{R.TMP}/{name}'
        flags=('-std=gnu11 -static '+ARMF+' -DUB_HOST_TEST' if arm else TOOLF+' -fsanitize=alignment -no-pie')
        cc='arm-linux-gnueabihf-gcc' if arm else 'gcc'
        flags+=f' -pthread -I{ff}/include -ffunction-sections -fdata-sections'
        cmd=R.cc_link(cc,flags+' '+R.INCLUDE,srcs('tests/hosts/bdv/flac_test.c','tests/features/audio/flac_child.c',
                     'platform/os/sys.c',*with_bus),exe,flags+' -Wl,--gc-sections',
                      libs=f'-L{ff}/lib -lavformat -lavcodec -lswresample -lavutil -lm')
        # The synthetic burst needs no recording. Tests of real channel layouts
        # require UB820_AUDIO_CORPUS. Missing inputs make the run INCOMPLETE.
        corpus=os.environ.get('UB820_AUDIO_CORPUS','')
        cases=os.environ.get('UB820_TEST_CASE','').split(',')
        env=''
        if corpus and sample(corpus,'ac3-5.0.ac3').is_file():
            env=media('UB820_AUDIO_CORPUS',corpus)
        elif not cases[0] or set(cases)&{'resume_crash','resume_anth','resume_stereo','resume_spheres','tempo_movie','real_ac3','pcm_lead','real_dts','real_thd','thd_join','thd_resume','real_dtsx','real_ddp','named_coded',
                                       'raw_pcm_seek','raw_switch_both_ways','raw_damage_then_jump','raw_junk_head_pcm','scan_real_child','keep_real_child','keep_real_ends',
                                       'auto_outputs','auto_not_asked','cuts_play_pcm','recall_auto_pcm'}:
            R.gate_skip(name+' real layouts','set UB820_AUDIO_CORPUS (the files flac_fixture.py names)')
        # A real FAAC stream for the raw resync cases, as pcm_source finds it.
        pcm=os.environ.get('UB820_PCM_CORPUS')
        if pcm and sample(pcm,'faac.aac').is_file():
            env+=media('UB820_PCM_CORPUS',pcm)
        elif not cases[0] or set(cases)&{'seek_index','raw_reader'}:
            R.gate_skip(name+' FAAC resync','set UB820_PCM_CORPUS (faac.aac)')
        cin=os.environ.get('UB820_CIN_CORPUS')
        if cin and sample(cin,'multi.mkv').is_file() and sample(cin,'long.mkv').is_file():
            env+=media('UB820_CIN_CORPUS',cin)
        elif not cases[0] or 'cold_chase' in cases:
            R.gate_skip(name+' cold chase','set UB820_CIN_CORPUS (multi.mkv, long.mkv)')
        cmd+=env+f' && python3 tests/features/audio/flac_fixture.py {exe} && '+('qemu-arm -cpu cortex-a9 ' if arm else '')+exe+' '+exe
        rc,out=R.sh(cmd+'; exit $?')
        if rc: print(name, 'exit code',rc)
        if rc and 'error:' in out:
            print(name+' BUILD FAILED')
        print(name,out)
        return not rc and 'flac_test passed' in out.splitlines()

    def pcm_source(arm):
        name='pcm_source_arm' if arm else 'pcm_source'
        arch='arm' if arm else 'host'
        ff=R.ffmpeg_prefix(arch)
        exe=f'{R.TMP}/{name}'
        flags=('-std=gnu11 -static '+ARMF+' -DUB_HOST_TEST' if arm else TOOLF+' -fsanitize=alignment -no-pie')
        cc='arm-linux-gnueabihf-gcc' if arm else 'gcc'
        flags+=f' -pthread -I{ff}/include -ffunction-sections -fdata-sections'
        cmd=R.cc_link(cc,flags+' '+R.INCLUDE,[R.linux(root / f) for f in ('tests/features/audio/pcm_source.c',
                      'features/audio/format/frame.c','features/audio/clip/geometry.c','platform/os/sys.c','platform/os/fs.c','platform/bus/sys.c')],exe,flags+' -Wl,--gc-sections',
                      libs=f'-L{ff}/lib -lavformat -lavcodec -lswresample -lavutil -lm')
        corpus=Path(os.environ.get('UB820_PCM_CORPUS') or 'missing')
        cases=os.environ.get('UB820_TEST_CASE','').split(',')
        select=''
        if (not cases[0] or set(cases)&{'programme','aac','alac','cinema','movie','tracks','origins','m4a'}) and not corpus.is_dir():
            R.gate_skip(name+' corpus','set UB820_PCM_CORPUS for AAC, ALAC and cinema samples')
            local=[case for case in ('layouts','rates','lossy') if not cases[0] or case in cases]
            if not local: return True
            select='UB820_TEST_CASE='+','.join(local)+' '
        cmd+=media('UB820_PCM_CORPUS',corpus) if corpus.is_dir() else ' && UB820_PCM_CORPUS=missing'
        rc,out=R.sh(cmd+' && '+select+'python3 tests/features/audio/pcm_source.py '+exe+' '+arch+' "$UB820_PCM_CORPUS"; exit $?')
        if rc and 'error:' in out: print(name+' BUILD FAILED')
        print(name,out)
        return not rc and 'pcm_source passed' in out.splitlines()

    def audio_walk():
        # UB820_WALK_SEEDS=FROM-TO: another range of random walks
        seeds = os.environ.get('UB820_WALK_SEEDS')
        rc, out = R.sh(f"python3 tests/features/audio/walk/walk.py --ffmpeg {R.ffmpeg_prefix('host')}" + (' --seeds ' + shlex.quote(seeds) if seeds else ''))
        print(out[-9000:].rstrip())
        return not rc and 'audio_walk passed' in out

    return [('samples_test', samples_test), ('audio_walk', audio_walk), ('pcm_source',lambda: pcm_source(False)),('pcm_source_arm',lambda: pcm_source(True)),
            ('flac_test',lambda: flac(False)),('flac_arm',lambda: flac(True)),
            ('audio_ctl', lambda: controller(False)), ('audio_ctl_arm', lambda: controller(True)),
            ('wav_test', lambda: wav(False)), ('wav_arm', lambda: wav(True)),
            ('clip_test', clip_test), ('clip_arm', clip_arm), ('clip_stock_parse', clip_stock_parse),
            ('libavd_identity', libavd_identity),
            ('audio_test', audio_test), ('audio_tsan', audio_tsan), ('audio_arm', audio_arm),
            ('cbr_test', cbr_test), ('cbr_arm', cbr_arm)]
