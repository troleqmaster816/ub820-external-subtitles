"""Where the audio tests find sample media that is not part of this repository, and their copy on WSL's own disk:
    python3 samples.py FOLDER      brings the copy up to date and prints its path"""
import json, os, sys
from hashlib import sha1
from pathlib import Path

STORE = '/var/tmp/ub820-samples'     # kept when WSL restarts, unlike /tmp
PIECE = 28 << 10


def index(folder):
    file = Path(folder, 'samples.json')
    return json.loads(file.read_text(encoding='utf-8')) if file.is_file() else {}


def sample(folder, name):
    """The sample called name in a media folder (UB820_AUDIO_CORPUS, UB820_PCM_CORPUS, UB820_CIN_CORPUS): the file of that name,
    or the path that the folder's optional samples.json gives for it, relative to the folder."""
    if str(folder).startswith('/mnt/'):
        raise OSError(f'{folder}: samples are read from their copy (samples.local), not through /mnt')
    return Path(folder, index(folder).get(name, name))


def local(folder, store=STORE):
    """The copy of a media folder on WSL's own disk, for every program that reads samples: one for all jobs and checkouts.
    For each read through /mnt the kernel takes one contiguous block as large as the answer. Above 32 KiB it refuses
    (ENOMEM) when free memory lies scattered, however much there is. So the files cross once, in smaller pieces, and
    again only when their size or time changes."""
    import fcntl
    paths = index(folder) or {p.name: p.name for p in Path(folder).iterdir() if p.name.lower() != 'loader.mkv'}
    files = {name: Path(folder, path) for name, path in paths.items() if Path(folder, path).is_file()}
    copy = Path(store, sha1(str(folder).encode()).hexdigest()[:16])
    copy.mkdir(parents=True, exist_ok=True)
    with open(f'{copy}.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        for name, file in files.items():
            now, out, part = file.stat(), copy / name, Path(f'{copy}.part')
            if out.is_file() and (out.stat().st_size, out.stat().st_mtime_ns) == (now.st_size, now.st_mtime_ns):
                continue
            with open(file, 'rb', buffering=0) as src, open(part, 'wb') as dst:
                while piece := os.read(src.fileno(), PIECE):
                    dst.write(piece)
            if part.stat().st_size != now.st_size:
                raise OSError(f'{file}: copied {part.stat().st_size} of {now.st_size} bytes')
            os.utime(part, ns=(now.st_atime_ns, now.st_mtime_ns))
            os.replace(part, out)            # a job that reads the old one keeps it
        for old in copy.iterdir():
            if old.name not in files:
                old.unlink()
    return copy


if __name__ == '__main__':
    print(local(sys.argv[1]))
