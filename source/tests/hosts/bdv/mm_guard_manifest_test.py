"""The MM guard patch (hosts/bdv/mm_guard_patches.json) against stock apl_bdv 1.82 and 1.85, decoded with Capstone.

Usage: mm_guard_manifest_test.py <1.82 bin dir> <1.85 bin dir>

Cases (UB820_TEST_CASE, comma-separated; empty: all; UB820_TEST_FAILFAST=1 stops at the first failed case):
  guard_manifest      one site, both firmware pins equal to the precision source's manifest, choices stock and
                      guard, the expected bytes equal to both extracts at the site
  guard_site          the site is in mm_thr_set_queue 0x75cd4's ETIMEDOUT branch (cmp r0,#0x6e), right after the
                      call of its first print, with the return code 0x91000124 already in r6; the stock bytes are
                      ldr r3,[r4,#0x54], and between the site and 0x76040 lie both dereferences of the slot and the
                      queued event (ldr from [r3,#4] and [r4,#4]) and nothing else that writes r6
  guard_target        the guard bytes decode to b 0x76040 at the site; 0x76040 is b 0x75e16, the common exit that
                      unlocks the MM mutex (the slot block + 4) and returns r6
  guard_span          no branch of 0x75cd4 (every instruction decoded, both extracts) targets the skipped span
                      0x75ffa-0x7603f
  guard_span_injected the span check finds a branch injected into the span (the check's own fixture)
"""
import json
import os
import struct
import sys
from pathlib import Path

import capstone
from capstone import arm as A
from elftools.elf.elffile import ELFFile

NAME = 'mm_guard_patch_manifest'
SOURCE = Path(__file__).resolve().parents[3]
MANIFEST = SOURCE / 'hosts' / 'bdv' / 'mm_guard_patches.json'
PAYLOAD = SOURCE / 'hosts' / 'bdv' / 'precision_source_hooks.json'
FUNC, FUNC_END = 0x75cd4, 0x76044          # mm_thr_set_queue and its end (the literal pool starts at 0x76044)
EXIT_BRANCH, COMMON_EXIT = 0x76040, 0x75e16
SPAN_LO, SPAN_HI = 0x75ffa, 0x7603f        # skipped by the guard: after the site, before 0x76040
SLOT_BLOCK = {'1.82': 0x8abc18, '1.85': 0x8abd08}   # MM thread block; the slot is +0x54, the MM mutex +4


def image(path):
    data = path.read_bytes()
    elf = ELFFile(open(path, 'rb'))
    segs = [(s['p_vaddr'], s['p_offset'], s['p_filesz']) for s in elf.iter_segments() if s['p_type'] == 'PT_LOAD']

    def read(addr, n):
        for va, off, size in segs:
            if va <= addr and addr + n <= va + size:
                return data[off + addr - va:off + addr - va + n]
        raise ValueError('0x%x not in a PT_LOAD segment' % addr)
    import hashlib
    return read, hashlib.sha256(data).hexdigest()


def thumb():
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
    md.detail = True
    return md


def decode(code, base):
    """Every instruction of [base, base+len(code)), linearly; a gap (undecodable bytes) fails."""
    out, at = [], base
    for ins in thumb().disasm(code, base):
        if ins.address != at:
            break
        out.append(ins)
        at += ins.size
    if at != base + len(code):
        raise AssertionError('undecodable at 0x%x' % at)
    return out


BRANCHES = {A.ARM_INS_B, A.ARM_INS_CBZ, A.ARM_INS_CBNZ, A.ARM_INS_BL, A.ARM_INS_BLX}


def branch_targets(instructions):
    """(source, target) of every direct branch or call; a table branch or an indirect write of PC is refused."""
    found = []
    for ins in instructions:
        if ins.id in (A.ARM_INS_TBB, A.ARM_INS_TBH):
            raise AssertionError('table branch at 0x%x: its targets are data' % ins.address)
        if ins.id in BRANCHES:
            imm = [op.imm for op in ins.operands if op.type == A.ARM_OP_IMM]
            if imm:
                found.append((ins.address, imm[-1]))
            elif ins.id != A.ARM_INS_BLX:
                raise AssertionError('branch without a target at 0x%x: %s %s' % (ins.address, ins.mnemonic, ins.op_str))
    return found


def span_entries(instructions):
    return [(s, t) for s, t in branch_targets(instructions) if SPAN_LO <= t <= SPAN_HI]


def at(instructions, addr):
    return next(i for i in instructions if i.address == addr)


def case_guard_manifest(env):
    m, pay = env['manifest'], json.loads(PAYLOAD.read_text())
    assert m['format'] == 'ub820-patches-v1' and m['program'] == 'apl_bdv' and m['delivery'] == 'premain'
    pins = {m['firmware']: m['sha256'], **{v['firmware']: v['sha256'] for v in m['variants']}}
    assert pins == {pay['firmware']: pay['sha256'], **{v['firmware']: v['sha256'] for v in pay['variants']}}, pins
    assert len(m['sites']) == 1 and m['sites'][0]['name'] == 'mm_guard', m['sites']
    site = m['sites'][0]
    assert set(site['choices']) == {'stock', 'guard'} and site['choices']['stock'] == site['expected'], site['choices']
    for fw, (read, sha) in env['fws'].items():
        addr = env['addr'][fw]
        assert sha == pins[fw], '%s: extract hash %s' % (fw, sha)
        assert read(addr, len(bytes.fromhex(site['expected']))).hex() == site['expected'], \
            '%s: 0x%x holds %s' % (fw, addr, read(addr, 2).hex())


def case_guard_site(env):
    for fw, ins in env['code'].items():
        site = env['addr'][fw]
        s = at(ins, site)
        assert s.mnemonic == 'ldr' and s.op_str == 'r3, [r4, #0x54]', '%s 0x%x: %s %s' % (fw, site, s.mnemonic, s.op_str)
        # the ETIMEDOUT branch: cmp r0,#0x6e; beq <first>, where the first print is set up and called
        cmp = [i for i in ins if i.mnemonic == 'cmp' and i.op_str == 'r0, #0x6e']
        assert len(cmp) == 1, fw
        beq = ins[ins.index(cmp[0]) + 1]
        assert beq.mnemonic == 'beq' and beq.operands[0].imm < site, (fw, beq.mnemonic, beq.op_str)
        branch = [i for i in ins if beq.operands[0].imm <= i.address < site]
        calls = [i for i in branch if i.id in (A.ARM_INS_BL, A.ARM_INS_BLX)]
        assert calls and calls[-1].address + calls[-1].size == site, '%s: the site follows the first print' % fw
        text = [(i.mnemonic, i.op_str) for i in branch]
        assert ('mov.w', 'r6, #0x124') in text and ('movt', 'r6, #0x9100') in text, '%s: r6 = 0x91000124 before the site' % fw
        skipped = [i for i in ins if site < i.address < EXIT_BRANCH]
        loads = {(i.mnemonic, i.op_str) for i in skipped}
        assert ('ldr', 'r2, [r3, #4]') in loads and ('ldr', 'r5, [r4, #4]') in loads, '%s: both dereferences skipped' % fw
        assert not [i for i in skipped if i.op_str.startswith('r6')], '%s: r6 written in the span' % fw


def case_guard_target(env):
    choice = bytes.fromhex(env['manifest']['sites'][0]['choices']['guard'])
    for fw, ins in env['code'].items():
        site = env['addr'][fw]
        g = decode(choice, site)
        assert len(g) == 1 and g[0].id == A.ARM_INS_B and g[0].cc in (A.ARM_CC_AL, A.ARM_CC_INVALID) and \
            g[0].operands[0].imm == EXIT_BRANCH, '%s: guard decodes to %s %s' % (fw, g[0].mnemonic, g[0].op_str)
        e = at(ins, EXIT_BRANCH)
        assert e.id == A.ARM_INS_B and e.operands[0].imm == COMMON_EXIT, '%s 0x76040: %s %s' % (fw, e.mnemonic, e.op_str)
        # the common exit: ldr r0,=<MM mutex>; blx pthread_mutex_unlock; ...; mov r0,r6
        ldr, call = at(ins, COMMON_EXIT), at(ins, COMMON_EXIT + 2)
        assert ldr.mnemonic == 'ldr' and ldr.op_str.startswith('r0, [pc') and call.id == A.ARM_INS_BLX, fw
        lit = ((COMMON_EXIT + 4) & ~3) + ldr.operands[1].mem.disp
        read = env['fws'][fw][0]
        assert struct.unpack('<I', read(lit, 4))[0] == SLOT_BLOCK[fw] + 4, '%s: the exit unlocks 0x%x' % (fw, struct.unpack('<I', read(lit, 4))[0])
        tail = [i for i in ins if COMMON_EXIT < i.address < COMMON_EXIT + 16]
        assert ('mov', 'r0, r6') in [(i.mnemonic, i.op_str) for i in tail], '%s: the exit returns r6' % fw


def case_guard_span(env):
    for fw, ins in env['code'].items():
        bad = span_entries(ins)
        assert not bad, '%s: branches into the skipped span: %s' % (fw, ', '.join('0x%x->0x%x' % b for b in bad))
        assert len(branch_targets(ins)) > 40, '%s: too few branches decoded' % fw


def case_guard_span_injected(env):
    # 0x75fc4 holds `b 0x75e08` (2 bytes) in both builds: the same branch aimed into the span must be found
    for fw, (read, _) in env['fws'].items():
        code = bytearray(read(FUNC, FUNC_END - FUNC))
        off = 0x75fc4 - FUNC
        assert at(env['code'][fw], 0x75fc4).id == A.ARM_INS_B, fw
        code[off:off + 2] = struct.pack('<H', 0xe000 | ((0x76000 - 0x75fc4 - 4) >> 1))
        bad = span_entries(decode(bytes(code), FUNC))
        assert bad == [(0x75fc4, 0x76000)], '%s: injected branch not found: %s' % (fw, bad)


CASES = (('guard_manifest', case_guard_manifest), ('guard_site', case_guard_site), ('guard_target', case_guard_target),
         ('guard_span', case_guard_span), ('guard_span_injected', case_guard_span_injected))


def main():
    want = [c for c in (os.environ.get('UB820_TEST_CASE') or '').split(',') if c]
    failfast = os.environ.get('UB820_TEST_FAILFAST') == '1'
    if any(c not in dict(CASES) for c in want):
        print('FAIL %s: the filter names no case of this test: %s' % (NAME, ','.join(want)))
        return 1
    manifest = json.loads(MANIFEST.read_text())
    addr = {manifest['firmware']: int(manifest['sites'][0]['target'], 0)}
    addr.update({v['firmware']: int(v['sites']['mm_guard'], 0) for v in manifest['variants']})
    fws = {'1.82': image(Path(sys.argv[1]) / 'apl_bdv'), '1.85': image(Path(sys.argv[2]) / 'apl_bdv')}
    env = {'manifest': manifest, 'addr': addr, 'fws': fws,
           'code': {fw: decode(read(FUNC, FUNC_END - FUNC), FUNC) for fw, (read, _) in fws.items()}}
    failed = ran = 0
    for name, fn in CASES:
        if want and name not in want:
            continue
        ran += 1
        try:
            fn(env)
        except Exception as e:     # an assertion or a decoding error: the case fails with its reason
            print('FAIL %s: case %s: %s: %s' % (NAME, name, type(e).__name__, e))
            failed += 1
            if failfast:
                break
    if failed:
        return 1
    print('%s passed: %d cases on 1.82 and 1.85 (site 0x%x, %d instructions of 0x%x decoded)' %
          (NAME, ran, addr['1.82'], len(env['code']['1.82']), FUNC))
    return 0


if __name__ == '__main__':
    sys.exit(main())
