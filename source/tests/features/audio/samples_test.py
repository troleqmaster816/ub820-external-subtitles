"""samples.local: the samples' copy on WSL's own disk."""
import errno, os, sys, tempfile
from pathlib import Path
import samples

real = os.read


def kernel(fd, n):
    """Every read that the kernel may refuse through /mnt is refused."""
    if n >= 32 << 10:                        # the answer's header comes on top
        raise OSError(errno.ENOMEM, os.strerror(errno.ENOMEM))
    return real(fd, n)


def folder(t):
    f = Path(t, 'media')
    f.mkdir()
    Path(t, 'film.bin').write_bytes(os.urandom(200001))
    (f / 'samples.json').write_text('{"film.mkv": "../film.bin", "gone.mkv": "../gone.bin"}')
    return f, Path(t, 'film.bin')


def copies(t):
    f, film = folder(t)
    c = samples.local(f, t + '/store')
    assert (c / 'film.mkv').read_bytes() == film.read_bytes()
    assert samples.sample(c, 'film.mkv') == c / 'film.mkv'
    assert sorted(p.name for p in c.iterdir()) == ['film.mkv']


def renewed(t):
    f, film = folder(t)
    c = samples.local(f, t + '/store')
    first = (c / 'film.mkv').stat().st_ino
    samples.local(f, t + '/store')
    assert (c / 'film.mkv').stat().st_ino == first, 'an unchanged file is copied again'
    was = film.stat().st_mtime_ns
    film.write_bytes(os.urandom(200001))     # the same size
    os.utime(film, ns=(was, was + 10**9))
    samples.local(f, t + '/store')
    assert (c / 'film.mkv').read_bytes() == film.read_bytes(), 'a changed file of the same size keeps its old copy'
    film.unlink()
    samples.local(f, t + '/store')
    assert not list(c.iterdir()), 'a removed file keeps its copy'


def whole_or_nothing(t):
    f, film = folder(t)
    c = samples.local(f, t + '/store')
    old = film.read_bytes()
    film.write_bytes(os.urandom(300001))
    left = [3]

    def fails(fd, n):
        left[0] -= 1
        if left[0] < 0:
            raise OSError(errno.EIO, os.strerror(errno.EIO))
        return kernel(fd, n)
    os.read = fails
    try:
        samples.local(f, t + '/store')
        raise AssertionError('a failed copy is not reported')
    except OSError as e:
        assert e.errno == errno.EIO
    assert (c / 'film.mkv').read_bytes() == old, 'a failed copy is given to the readers'


def not_through_mnt(t):
    try:
        samples.sample('/mnt/c/media', 'film.mkv')
    except OSError:
        return
    raise AssertionError('a sample is read through /mnt')


wanted = set(os.environ.get('UB820_TEST_CASE', '').split(',')) - {''}
bad = 0
for case in (copies, renewed, whole_or_nothing, not_through_mnt):
    if wanted and case.__name__ not in wanted:
        continue
    os.read = kernel
    try:
        with tempfile.TemporaryDirectory() as t:
            case(t)
    except Exception as e:
        bad += 1
        print(f'FAIL samples_test: case {case.__name__}: {e}')
        if os.environ.get('UB820_TEST_FAILFAST') == '1':
            break
print('samples_test FAILED' if bad else 'samples_test passed')
sys.exit(bool(bad))
