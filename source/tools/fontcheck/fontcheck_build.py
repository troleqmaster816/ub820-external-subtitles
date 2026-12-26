"""The font checker's build recipe and its link gates (tools/fontcheck/fontcheck.c), one place for build.py (the
program engage embeds) and tests/run_tests.py (the same program, and its test builds, checked under qemu).

The program is linked against the player's own ld, libc and libdl 2.20 (the extract's rootfs/lib), with its own
_start (no start files of the build machine's libc), BIND_NOW, no RPATH: it runs only as engage's child, from
UB_ST_USER_FONT_RAM_DIR, and loads the engine library by descriptor."""
import re

SOURCE = 'tools/fontcheck/fontcheck.c'
LIBC = 'libc-2.20-2014.11.so'
LIBDL = 'libdl-2.20-2014.11.so'
# everything it may import from the player's libc and libdl (update the list when adding an import)
IMPORTS = {'__errno_location', '__fxstat64', '__libc_start_main', '__sprintf_chk', '_exit', 'alarm', 'chdir', 'chroot',
           'close', 'dlopen', 'dlsym', 'free', 'getresgid', 'getresuid', 'malloc', 'memcmp', 'memset', 'mmap', 'open',
           'prctl', 'raise', 'read', 'setgroups', 'setresgid', 'setresuid', 'setrlimit', 'sigaction', 'sigaltstack',
           'sigfillset', 'strcmp', 'strlen', 'write'}
NEEDED = {'libc.so.6', 'libdl.so.2', 'ld-linux-armhf.so.3'}
# the program's own flags: the player's 32-bit off_t and time_t ABI (glibc 2.20 has no 64-bit time_t symbols), a
# fixed address (its _start takes main's address absolutely: no text relocation)
CFLAGS = ['-std=gnu11', '-fno-pie', '-fno-stack-protector', '-U_FILE_OFFSET_BITS', '-U_TIME_BITS', '-fno-strict-aliasing']
LDFLAGS = ['-no-pie', '-nostdlib', '-nostartfiles', '-Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3', '-Wl,--disable-new-dtags',
           '-Wl,-z,now', '-Wl,-z,noexecstack', '-Wl,--hash-style=sysv', '-Wl,--build-id=none', '-Wl,--allow-shlib-undefined']


def link_args(cflags, includes, source, libc_dir, out, defines=()):
    """The compiler's argument list for one program (cflags: the project's ARM flags; libc_dir: the player's lib)."""
    return ['arm-linux-gnueabihf-gcc', *cflags, *CFLAGS, *['-D' + d for d in defines], *includes, source, *LDFLAGS,
            libc_dir + '/' + LIBC, libc_dir + '/' + LIBDL, '-lgcc', '-o', out]


def check_elf(readelf_dyn, readelf_syms, readelf_versions, readelf_headers, target_versions):
    """The link gates on readelf output of the built program. Returns a list of failures.
    1. DT_NEEDED only libc.so.6, libdl.so.2 and ld-linux-armhf.so.3 (no libufs, nothing else of the player's);
    2. BIND_NOW (every symbol bound before the chroot), no RPATH/RUNPATH, no TEXTREL;
    3. every GLIBC_x.y requirement at most 2.20 and defined by the player's libc;
    4. its imports exactly IMPORTS;
    5. no writable and executable segment, stack not executable."""
    bad = []
    needed = set(re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', readelf_dyn))
    if not needed <= NEEDED:
        bad.append('NEEDED: %s' % sorted(needed))
    if not re.search(r'\(BIND_NOW\)|\(FLAGS\)\s+.*BIND_NOW|FLAGS_1\)\s+Flags:.*NOW', readelf_dyn):
        bad.append('BIND_NOW missing')
    for tag in ('(RPATH)', '(RUNPATH)', 'TEXTREL'):
        if tag in readelf_dyn:
            bad.append('dynamic tag ' + tag)
    for v in set(re.findall(r'Name: (GLIBC_[0-9.]+)', readelf_versions)):
        major, minor = (int(x) for x in v[6:].split('.')[:2])
        if (major, minor) > (2, 20) or v not in target_versions:
            bad.append('needs ' + v)
    imports = {f[7].split('@')[0] for f in (l.split() for l in readelf_syms.splitlines()) if len(f) >= 8 and f[6] == 'UND' and f[7]}
    if imports != IMPORTS:
        bad.append('imports: extra %s, missing %s' % (sorted(imports - IMPORTS), sorted(IMPORTS - imports)))
    segs = re.findall(r'^\s*(LOAD|GNU_STACK)\s+(?:0x[0-9a-fA-F]+\s+){5}([RWE ]+?)\s+0x', readelf_headers, re.M)
    if not any(k == 'GNU_STACK' for k, _ in segs):
        bad.append('no GNU_STACK header')
    for kind, flags in segs:
        if kind == 'LOAD' and 'W' in flags and 'E' in flags:
            bad.append('writable and executable LOAD segment')
        if kind == 'GNU_STACK' and 'E' in flags:
            bad.append('executable stack')
    return bad
