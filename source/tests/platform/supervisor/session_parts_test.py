"""No part of a per-session process is guarded by the circuit breaker (core.c).

apl_bdv, apl_meda_bdplay and apl_meda_dvdv end normally between discs and on HOME; the breaker cannot tell that
from a crash, so a guarded part there would be switched off until a power cycle by an ordinary exit. Every
`struct ub_part` table in features/ and platform/ is read (designated or positional initializers; `guarded` is the
fifth positional field, platform/supervisor/ub.h). The reader proves itself on parts known to be guarded in
long-lived processes. Case: session_parts_unguarded. Run by tests/run_tests.py (job session_parts_test)."""
import os
import re
import sys
from pathlib import Path

SRC = next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())
SESSION = {'apl_bdv', 'apl_meda_bdplay', 'apl_meda_dvdv'}
TABLE = re.compile(r'struct ub_part\s+\w+\[\d*\]\s*=\s*\{')


def entries(body):
    """The top-level {...} entries of a table body, then the top-level comma fields of each."""
    out, depth, start = [], 0, None
    for i, c in enumerate(body):
        if c == '{':
            depth += 1
            if depth == 1:
                start = i + 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                out.append(body[start:i])
            if depth < 0:
                break
    fields = []
    for e in out:
        f, d, cur = [], 0, ''
        for c in e:
            d += c in '{(' and 1 or c in '})' and -1 or 0
            if c == ',' and d == 0:
                f.append(cur.strip()); cur = ''
            else:
                cur += c
        f.append(cur.strip())
        fields.append(f)
    return fields


def parts():
    found = []
    for path in sorted([*SRC.glob('features/**/*.c'), *SRC.glob('platform/**/*.c')]):
        text = re.sub(r'/\*.*?\*/', '', path.read_text(encoding='utf-8'), flags=re.S)
        for m in TABLE.finditer(text):
            for f in entries(text[m.end():]):
                named = {k: v for k, v in (re.match(r'\.(\w+)\s*=\s*(.*)', x).groups() for x in f if x.startswith('.'))}
                if named:
                    process, guarded = named.get('process', '0'), named.get('guarded', '0')
                else:
                    process, guarded = (f[1] if len(f) > 1 else '0'), (f[4] if len(f) > 4 else '0')
                found.append((path.relative_to(SRC).as_posix(), f[0] if not named else named.get('name', '?'),
                              process.strip('"'), guarded != '0'))
    return found


def main():
    case = os.environ.get('UB820_TEST_CASE', '')
    if case and 'session_parts_unguarded' not in case.split(','):
        print('session_parts_test: no selected case'); return 0
    found = parts()
    bad = [p for p in found if p[2] in SESSION and p[3]]
    known = {(p[2], p[3]) for p in found}
    ok = not bad and ('apl_medm', True) in known and ('apl_mgr', True) in known and len(found) >= 20
    if ok:
        print(f'session_parts_test passed: {len(found)} parts read, '
              f'{sum(p[3] for p in found)} guarded, none in {", ".join(sorted(SESSION))}')
        return 0
    for p in bad:
        print(f'FAIL session_parts_test: case session_parts_unguarded: {p[0]} part {p[1]} of {p[2]} is guarded')
    if not bad:
        print(f'FAIL session_parts_test: case session_parts_unguarded: the reader did not find the known guarded parts ({len(found)} read)')
    return 1


if __name__ == '__main__':
    sys.exit(main())
