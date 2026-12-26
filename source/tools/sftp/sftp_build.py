"""The SFTP server's build recipe and its link gates (tools/sftp/ub-sftp-ufs.c), one place for build.py (the program
engage embeds as ub_tool_sftp) and tests/run_tests.py (its ARM link check).

Linked against the player's own ld, libc 2.20 and libufs.so (the extract), with its own _start (no start files of the
build machine's libc) and BIND_NOW; the library path of the store's tool (tools/ufs: libufs and its libraries live in
the player's /usr/dtvrec/lib). Runs as the SFTP-only Dropbear's session child, from UB_BUS_SFTP_TOOL."""
import re

SOURCES = ['tools/sftp/ub-sftp-ufs.c', 'platform/store/writer.c', 'platform/store/block_io.c',
           'platform/store/raw.c', 'platform/store/volume.c', 'platform/store/ident.c', 'platform/bus/client.c', 'platform/bus/link.c',
           'platform/bus/sys.c']
LIBC = 'libc-2.20-2014.11.so'
# everything it may import from the player's libc and libufs (update the list when adding an import)
IMPORTS = {'UFS_Close', 'UFS_CloseDir', 'UFS_GetMediaInfo', 'UFS_Init', 'UFS_MkDir', 'UFS_Open', 'UFS_OpenDir', 'UFS_Read', 'UFS_ReadDir', 'UFS_Rename', 'UFS_RmDir', 'UFS_Seek', 'UFS_Stat', 'UFS_SyncMedia', 'UFS_Unlink', 'UFS_Write', '__errno_location', '__libc_start_main', '__memcpy_chk', '__memmove_chk', '__read_chk', '__snprintf_chk', 'clock_gettime', 'close', 'connect', 'flock', 'geteuid', 'getsockopt', 'memcmp', 'memcpy', 'memmove', 'memset', 'nanosleep', 'open', 'ppoll', 'raise', 'pread64', 'pwrite64', 'readlink', 'recv', 'send', 'sigaddset', 'sigdelset', 'sigemptyset', 'signal', 'sigprocmask', 'snprintf', 'socket', 'strlen', 'syscall', '__sprintf_chk', 'dl_iterate_phdr', 'mprotect', 'strcmp', 'strrchr'}
NEEDED = {'libc.so.6', 'libufs.so', 'ld-linux-armhf.so.3'}
CFLAGS = ['-std=gnu11', '-fno-pie', '-fno-stack-protector', '-U_FILE_OFFSET_BITS', '-U_TIME_BITS', '-fno-strict-aliasing']
LDFLAGS = ['-no-pie', '-nostdlib', '-nostartfiles', '-Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3', '-Wl,--disable-new-dtags',
           '-Wl,-rpath=/usr/X11R6/lib:/usr/dtvrec/lib:/lib:/usr/lib:/usr/local/lib', '-Wl,-z,now', '-Wl,-z,noexecstack',
           '-Wl,--hash-style=sysv', '-Wl,--build-id=none', '-Wl,--allow-shlib-undefined']


def link_args(cflags, includes, sources, libc_dir, libufs, out):
    """The compiler's argument list (cflags: the project's ARM flags; libc_dir: the player's lib; libufs: its path)."""
    return ['arm-linux-gnueabihf-gcc', *cflags, *CFLAGS, *includes, *sources, *LDFLAGS, libc_dir + '/' + LIBC, libufs,
            '-lgcc', '-o', out]


def imports_of(readelf_syms):
    return {f[7].split('@')[0] for f in (l.split() for l in readelf_syms.splitlines()) if len(f) >= 8 and f[6] == 'UND' and f[7]}


def check_elf(readelf_dyn, readelf_syms, readelf_versions, readelf_headers, target_versions, imports=None):
    """The link gates on readelf output of the built program. Returns a list of failures.
    1. DT_NEEDED only libc.so.6, libufs.so and ld-linux-armhf.so.3;
    2. BIND_NOW, no TEXTREL;
    3. every GLIBC_x.y requirement at most 2.20 and defined by the player's libc;
    4. its imports exactly `imports` (when given);
    5. no writable and executable segment, stack not executable."""
    bad = []
    needed = set(re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', readelf_dyn))
    if not needed <= NEEDED:
        bad.append('NEEDED: %s' % sorted(needed))
    if not re.search(r'\(BIND_NOW\)|\(FLAGS\)\s+.*BIND_NOW|FLAGS_1\)\s+Flags:.*NOW', readelf_dyn):
        bad.append('BIND_NOW missing')
    if 'TEXTREL' in readelf_dyn:
        bad.append('dynamic tag TEXTREL')
    for v in set(re.findall(r'Name: (GLIBC_[0-9.]+)', readelf_versions)):
        major, minor = (int(x) for x in v[6:].split('.')[:2])
        if (major, minor) > (2, 20) or v not in target_versions:
            bad.append('needs ' + v)
    exports = {f[7] for f in (line.split() for line in readelf_syms.splitlines())
               if len(f) >= 8 and f[3:6] == ['FUNC', 'GLOBAL', 'DEFAULT'] and f[6] != 'UND'}
    missing = {'read', 'write', 'fsync'} - exports
    if missing:
        bad.append('missing transfer exports: %s' % sorted(missing))
    got = imports_of(readelf_syms)
    if imports is not None and got != imports:
        bad.append('imports: extra %s, missing %s' % (sorted(got - imports), sorted(imports - got)))
    segs = re.findall(r'^\s*(LOAD|GNU_STACK)\s+(?:0x[0-9a-fA-F]+\s+){5}([RWE ]+?)\s+0x', readelf_headers, re.M)
    if not any(k == 'GNU_STACK' for k, _ in segs):
        bad.append('no GNU_STACK header')
    for kind, flags in segs:
        if kind == 'LOAD' and 'W' in flags and 'E' in flags:
            bad.append('writable and executable LOAD segment')
        if kind == 'GNU_STACK' and 'E' in flags:
            bad.append('executable stack')
    return bad
