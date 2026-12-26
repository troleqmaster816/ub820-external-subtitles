"""Convert the playback recording to numeric observations for the C replay.
The recorded title position stands in for the missing title clock samples."""
from hashlib import sha256
from pathlib import Path
import re
import sys


def require(ok, label):
    if not ok:
        raise ValueError(label)


def windows(path):
    raw = Path(path).read_bytes()
    require(sha256(raw).hexdigest() == '48b8819764dc23a1bb6601a88131bf9007c489f9c0a6c195f101912fcdd6a0c4',
            'Run A input mismatch')
    samples, events, copies = [], [], set()
    busy = 0
    legs = {}
    lo, hi = 493553350, 511263745
    for line in raw.decode('utf-8', 'replace').splitlines():
        m = re.match(r'^(\d+) (SAMPLE|LEG|BIND|SELECT_BEGIN|START|OFFOK|KEY|COMMIT|RECOMMIT|H6RET) (.*)', line)
        if not m:
            continue
        t, kind, v = int(m[1]), m[2], dict(re.findall(r'(\w+)=(\S+)', m[3]))
        if kind == 'LEG':
            if v['phase'] == 'begin':
                legs[v['name']] = [t, None]
            elif v['phase'] == 'end':
                legs[v['name']][1] = t
        elif kind == 'SAMPLE':
            samples.append((t, v))
        elif kind == 'H6RET':
            if v['copied'] == '1':
                copies.add(t)
        elif kind in ('COMMIT', 'RECOMMIT'):
            if lo <= t < hi and v['reader'] == '2' and v['ticket'] == '245' and v['ok'] == '1':
                busy += 1
        else:
            events.append((t, kind, v))
    samples.sort(key=lambda row: row[0])
    events.sort(key=lambda row: row[0])

    def valid(v, stream):
        return (v['load'], v['mm'], v['pe'], v['cur'], v['pc'], v['pts_rc']) == ('2','1','1',stream,'6:6:6','0')

    tail = [v for t, v in samples if lo <= t < hi]
    require(len(tail) == 1742 and busy == 877 and not any(lo <= t < hi for t in copies) and
            all(valid(v, '10') for v in tail) and int(tail[-1]['pts']) - int(tail[0]['pts']) == 796320 and
            int(tail[-1]['tm']) > int(tail[0]['tm']), 'missing healthy tail')
    for leg in ('L1C','L1A','L4','L5','L6'):
        a, b = legs[leg]
        start = stream = pause = None
        parts = []
        for t, kind, v in events:
            if not a <= t < b:
                continue
            if kind == 'BIND':
                stream = v['stream']
            if kind == 'START' and v['ra_hex'] == '00130178':
                if start is not None:
                    parts.append((start, t, 1))
                start = t
            if kind == 'KEY':
                if v['name'] == 'pause':
                    pause = t
                if v['name'] == 'play':
                    parts.append((pause, t, 0))
                    start = t
                elif start is not None:
                    parts.append((start, t, 1))
                    start = None
            if start is not None and (kind == 'OFFOK' or (kind == 'SELECT_BEGIN' and v['r'] == '-1')):
                parts.append((start, t, 1))
                start = None
        if start is not None:
            parts.append((start, b, 1))
        require([play for _, _, play in parts] == ([1,0,1,1] if leg.startswith('L1') else [1,1]), leg)
        for k, (a, b, play) in enumerate(parts):
            rows = []
            for t, v in samples:
                if a <= t < b:
                    if not play and v['pc'] != '7:7:7':
                        continue
                    rows.append((t, int(v['pts']) if valid(v,stream) else -1,
                                 int(v['tm']) if v['tm'].isdigit() else -1))
            require(len(rows) > 100 and rows[-1][0]-rows[0][0] > 5000000, 'short '+leg)
            yield leg, k, play, rows


if __name__ == '__main__':
    with open(sys.argv[2], 'w', encoding='ascii') as out:
        for leg, part, play, rows in windows(sys.argv[1]):
            print(leg, part, play, len(rows), file=out)
            for row in rows:
                print(*row, file=out)
