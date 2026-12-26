"""Hook prefixes and trampolines (hook_codegen.py): IT-block boundaries, the relocated literal load and
the relocated conditional branch, and the refusals.

  python hook_codegen_test.py                       the unit tests (job hook_codegen_test)
  python hook_codegen_test.py --arm-cases OUT D182 D185
                                                    the cases of the ARM execution test (job
                                                    hook_codegen_arm, hook_trampoline_arm.c), with the
                                                    stock apl_bdv of 1.82 in D182 and of 1.85 in D185"""
import hashlib
import struct
import sys
import unittest
from pathlib import Path
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

# source/: the nearest directory above with build.py (the test's own depth may change)
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())))
from hook_codegen import CONDITIONS, LOAD_PC, MAX_TRAMPOLINE, hook_prefix, hook_trampoline

DISASSEMBLER = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
DISASSEMBLER.detail = True

# B<cond> written by the GNU assembler (binutils 2.42, `b<c>.n .+d` and `b<c>.w .+d`): condition, d = target -
# the branch's own address, bytes. T1 (2 bytes) at +-0x40, T3 (4 bytes) at +-0x40 and +-0xc0000 (S, J1, J2 set).
GAS_BRANCHES = tuple(
    (c, d, h) for c, row in zip(CONDITIONS, (
        ('1ed0', 'ded0', '00f01e80', '3ff4deaf', '3ff0fe8f', '3ff4fe87'),
        ('1ed1', 'ded1', '40f01e80', '7ff4deaf', '7ff0fe8f', '7ff4fe87'),
        ('1ed2', 'ded2', '80f01e80', 'bff4deaf', 'bff0fe8f', 'bff4fe87'),
        ('1ed3', 'ded3', 'c0f01e80', 'fff4deaf', 'fff0fe8f', 'fff4fe87'),
        ('1ed4', 'ded4', '00f11e80', '3ff5deaf', '3ff1fe8f', '3ff5fe87'),
        ('1ed5', 'ded5', '40f11e80', '7ff5deaf', '7ff1fe8f', '7ff5fe87'),
        ('1ed6', 'ded6', '80f11e80', 'bff5deaf', 'bff1fe8f', 'bff5fe87'),
        ('1ed7', 'ded7', 'c0f11e80', 'fff5deaf', 'fff1fe8f', 'fff5fe87'),
        ('1ed8', 'ded8', '00f21e80', '3ff6deaf', '3ff2fe8f', '3ff6fe87'),
        ('1ed9', 'ded9', '40f21e80', '7ff6deaf', '7ff2fe8f', '7ff6fe87'),
        ('1eda', 'deda', '80f21e80', 'bff6deaf', 'bff2fe8f', 'bff6fe87'),
        ('1edb', 'dedb', 'c0f21e80', 'fff6deaf', 'fff2fe8f', 'fff6fe87'),
        ('1edc', 'dedc', '00f31e80', '3ff7deaf', '3ff3fe8f', '3ff7fe87'),
        ('1edd', 'dedd', '40f31e80', '7ff7deaf', '7ff3fe8f', '7ff7fe87'),
    )) for d, h in zip((0x40, -0x40, 0x40, -0x40, 0xc0000, -0xc0000), row))
MOV_R1_R2 = bytes.fromhex('1146')          # mov r1, r2 (T1 MOV register: flags unchanged)
# ConditionPassed (ARM ARM A8.3.1) of each condition, from N, Z, C, V
PASSES = {'eq': lambda n, z, c, v: z, 'ne': lambda n, z, c, v: not z, 'hs': lambda n, z, c, v: c,
          'lo': lambda n, z, c, v: not c, 'mi': lambda n, z, c, v: n, 'pl': lambda n, z, c, v: not n,
          'vs': lambda n, z, c, v: v, 'vc': lambda n, z, c, v: not v, 'hi': lambda n, z, c, v: c and not z,
          'ls': lambda n, z, c, v: not c or z, 'ge': lambda n, z, c, v: n == v, 'lt': lambda n, z, c, v: n != v,
          'gt': lambda n, z, c, v: not z and n == v, 'le': lambda n, z, c, v: z or n != v}
FLAGS = [tuple(bool(k >> b & 1) for b in (3, 2, 1, 0)) for k in range(16)]   # (N, Z, C, V)
# Stock apl_bdv getter at 0x101170 (1.82 and 1.85). Its
# attribute table has 32 entries of 0x1c bytes at 0x915680 (1.82) or 0x915770 (1.85).
H12 = 0x101170
H12_FUNCTION = 0x52   # up to and with its bx lr at 0x1011c0 and the nop after it
STOCK = {'1.82': ('0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d', 0x915680),
         '1.85': ('07f150cf640cf63a91a25994197ae26fb91f755e38b8a8313ee9c00a9280899f', 0x915770)}


def assemble(text):
    from keystone import Ks, KS_ARCH_ARM, KS_MODE_THUMB
    return bytes(Ks(KS_ARCH_ARM, KS_MODE_THUMB).asm(text)[0])


def generate(code, address, minimum=4, read_word=None):
    instructions, _ = hook_prefix(DISASSEMBLER, code, address, minimum=minimum)
    tramp, literals, branches = hook_trampoline(instructions, address, read_word, assemble)
    return instructions, tramp, literals, branches


def follow(tramp, base, flags):
    """Run the trampoline at base under flags (N, Z, C, V), read by Capstone, not by the generator:
    (the absolute address it leaves to, the bytes of every other instruction it ran, in order)."""
    pc, ran = base, []
    for _ in range(32):
        if not base <= pc < base + len(tramp):
            raise AssertionError(f'left the trampoline at {pc:#x} without a jump')
        x = next(DISASSEMBLER.disasm(tramp[pc - base:], pc, 1))
        name = x.mnemonic.split('.')[0]
        if name.startswith('b') and name[1:] in PASSES:
            pc = x.operands[0].imm if PASSES[name[1:]](*flags) else pc + x.size
        elif bytes(x.bytes) == LOAD_PC:
            if pc % 4:
                raise AssertionError(f'ldr.w pc, [pc] at the unaligned {pc:#x}')
            word, = struct.unpack_from('<I', tramp, pc + 4 - base)
            return word, ran
        elif x.mnemonic == 'nop':
            pc += x.size
        else:
            ran.append(bytes(x.bytes))
            pc += x.size
    raise AssertionError('no exit')


def shapes(branch):
    """The prefixes (name, bytes, offset of the branch) one branch of GAS_BRANCHES makes: a T1 branch with
    an instruction after it (only the fall-through runs that one) or before it; a T3 branch alone or after
    an instruction."""
    if len(branch) == 2:
        return (('first', branch + MOV_R1_R2, 0), ('second', MOV_R1_R2 + branch, 2))
    return (('alone', branch, 0), ('second', MOV_R1_R2 + branch, 2))


class HookPrefixTest(unittest.TestCase):
    def decode(self, hex_bytes):
        return hook_prefix(DISASSEMBLER, bytes.fromhex(hex_bytes), 0xd7b80)

    def test_real_settings_prefix_finishes_it(self):
        instructions, conditional = self.decode('002918bf00282de9f0410cbf01240024')
        self.assertEqual([i.mnemonic for i in instructions], ['cmp', 'it', 'cmpne'])
        self.assertEqual(sum(i.size for i in instructions), 6)
        self.assertEqual(conditional, {0xd7b84})

    def test_multi_instruction_it_finishes(self):
        instructions, conditional = self.decode('00291cbf0028012210b5')
        self.assertEqual(sum(i.size for i in instructions), 8)
        self.assertEqual(len(conditional), 2)

    def test_normal_prefix_unchanged(self):
        instructions, conditional = self.decode('10b504460020')
        self.assertEqual(sum(i.size for i in instructions), 4)
        self.assertFalse(conditional)

    def test_following_it_remains_in_original_code(self):
        instructions, conditional = self.decode('0029002818bf0120')
        self.assertEqual(sum(i.size for i in instructions), 4)
        self.assertFalse(conditional)

    def test_truncated_it_is_rejected(self):
        with self.assertRaises(ValueError):
            self.decode('002918bf')

    def test_pc_literal_inside_it_is_rejected(self):
        with self.assertRaises(ValueError):
            self.decode('002918bf0048')

    def test_branch_inside_it_is_rejected(self):
        with self.assertRaises(ValueError):
            self.decode('002918bf00e0')

    def test_pc_write_inside_it_is_rejected(self):
        with self.assertRaises(ValueError):
            self.decode('002918bf00bd')


class HookTrampolineTest(unittest.TestCase):
    def test_h12_prefix(self):
        """Stock getter at 0x101170 (1.82 = 1.85): cmp r0,#31; bls 0x10117e. bhi skips the jump to 0x10117e."""
        instructions, tramp, literals, branches = generate(bytes.fromhex('1f2804d94ff4004302200b607047'), H12)
        self.assertEqual(sum(x.size for x in instructions), 4)
        self.assertEqual(tramp.hex(), '1f28' '03d8' 'dff800f0' '7f111000' 'dff800f0' '75111000')
        self.assertEqual(branches, [{'address': '0x101172', 'condition': 'ls', 'target': '0x10117e'}])
        self.assertEqual(literals, [])

    def test_every_condition_both_directions(self):
        """Each B<cond> of GAS_BRANCHES in each shape, run under all 16 flag states at two 4-aligned bases:
        it leaves to the branch's target with the instructions before the branch run when the condition
        holds, and to the end of the prefix with every other instruction run when it fails."""
        address = 0x300000
        count = 0
        for condition, delta, code in GAS_BRANCHES:
            for shape, prefix, at in shapes(bytes.fromhex(code)):
                with self.subTest(condition=condition, delta=delta, size=len(code) // 2, shape=shape):
                    instructions, tramp, _, branches = generate(prefix + bytes(32), address)
                    size = sum(x.size for x in instructions)
                    self.assertEqual(size, len(prefix))
                    target = address + at + delta
                    self.assertEqual(branches, [{'address': hex(address + at), 'condition': condition, 'target': hex(target)}])
                    self.assertLessEqual(len(tramp), MAX_TRAMPOLINE)
                    self.assertEqual(struct.unpack_from('<I', tramp, len(tramp) - 4)[0], address + size + 1)
                    before = [MOV_R1_R2] if at else []
                    after = [MOV_R1_R2] if shape == 'first' else []
                    for base in (0x40000000, 0x40000104):
                        for flags in FLAGS:
                            leaves, ran = follow(tramp, base, flags)
                            if PASSES[condition](*flags):
                                self.assertEqual((leaves, ran), (target | 1, before))
                            else:
                                self.assertEqual((leaves, ran), (address + size + 1, before + after))
                            count += 1
        self.assertEqual(count, len(GAS_BRANCHES) * 2 * 2 * 16)

    def test_branch_to_end_of_prefix_is_relocated(self):
        instructions, tramp, _, branches = generate(bytes.fromhex('00d01146') + bytes(8), 0x300000)
        self.assertEqual(branches[0]['target'], hex(0x300004))

    def test_branch_into_prefix_is_rejected(self):
        """A target in [address, address + size): those bytes are overwritten by the hook."""
        for code, minimum in (('fed0' '1146', 4),          # beq.n to the prefix's first byte
                              ('3ff4feaf', 4),             # beq.w to the prefix's first byte
                              ('ffd0' '1146', 4),          # beq.n to its second halfword
                              ('00d0' '1146' '1146', 6)):  # beq.n to its third halfword
            with self.subTest(code=code), self.assertRaisesRegex(ValueError, 'into the hook prefix'):
                generate(bytes.fromhex(code) + bytes(8), 0x300000, minimum=minimum)

    def test_other_flow_is_rejected(self):
        # cbz, cbnz, b (T2), b.w (T4), bl, blx r3, bx lr, tbb; writes to PC: mov pc, r0; pop {r4, pc}; ldr pc, [r0]
        for code in ('30b1', '30b9', '1ee0', '00f01eb8', '00f01ef8', '9847', '7047', 'dfe800f0', '8746', '10bd', 'd0f800f0'):
            with self.subTest(code=code), self.assertRaisesRegex(ValueError, 'Unsupported'):
                generate(bytes.fromhex(code) + bytes.fromhex('11461146'), 0x300000)

    def test_other_pc_relative_is_rejected(self):
        # adr r0 and add r0, pc
        for code in ('0ff20c00', '78441146'):
            with self.subTest(code=code), self.assertRaisesRegex(ValueError, 'Unsupported PC-relative'):
                generate(bytes.fromhex(code) + bytes(8), 0x300000)

    def test_adr_is_rejected(self):
        """adr reads PC although Capstone lists no PC read for its 16-bit form: refused, also inside IT."""
        for code in ('00a0' '00bf',              # adr r0, #0; nop
                     '0ff20000'):                # adr.w r0, #0 (addw r0, pc, #0)
            with self.subTest(code=code), self.assertRaisesRegex(ValueError, 'Unsupported PC-relative'):
                generate(bytes.fromhex(code) + bytes(8), 0x300000)
        with self.assertRaisesRegex(ValueError, 'inside hook IT block'):
            generate(bytes.fromhex('1cbf00a0012200bf') + bytes(8), 0x300000)   # itt ne; adrne r0; movne r2, #1

    def test_only_word_literal_loads_are_relocated(self):
        """movw/movt replaces a 32-bit literal load into a general register only: narrower, signed and
        doubleword loads and loads into sp or pc are refused."""
        for code in ('9ff80800',    # ldrb.w r0, [pc, #8]
                     'bff80800',    # ldrh.w r0, [pc, #8]
                     '9ff90800',    # ldrsb.w r0, [pc, #8]
                     'bff90800',    # ldrsh.w r0, [pc, #8]
                     'dfe90201',    # ldrd r0, r1, [pc, #8]
                     'dff808d0'):   # ldr.w sp, [pc, #8]
            with self.subTest(code=code), self.assertRaisesRegex(ValueError, 'Unsupported PC-relative'):
                generate(bytes.fromhex(code) + bytes(16), 0x300000, read_word=lambda a: 0x12345678)

    def test_literal_load_is_relocated(self):
        # ldr r3, [pc, #8] at 0x300002: its literal at ((0x300002 + 4) & ~3) + 8 = 0x30000c
        words = {0x30000c: 0x12345678}
        _, tramp, literals, branches = generate(bytes.fromhex('1146024b') + bytes(8), 0x300000, read_word=words.__getitem__)
        self.assertEqual(literals, [{'address': '0x300002', 'literal': '0x30000c', 'value': '0x12345678', 'register': 'r3'}])
        self.assertEqual(tramp[:10], MOV_R1_R2 + assemble('movw r3, #0x5678; movt r3, #0x1234'))
        self.assertEqual(branches, [])

    def test_trampoline_over_the_plan_limit_is_rejected(self):
        # six T1 branches to the same outside target: 6 x 10 + 4 + 8 bytes
        code = b''.join(struct.pack('<H', 0xd000 | (0x40 - 4 - 2 * i) // 2) for i in range(6))
        with self.assertRaisesRegex(ValueError, 'exceeds 64'):
            generate(code + bytes(8), 0x300000, minimum=12)


def arm_cases(dirs):
    """The ARM execution test's cases (hook_trampoline_arm.c reads them): every GAS_BRANCHES prefix in
    each shape, its trampoline called under all 16 flag states; and the stock getter at 0x101170 of each
    firmware, called through its original entry and through the generated trampoline with the hook
    site overwritten, for indices in and out of range."""
    indices = (0, 5, 7, 31, 1, 32, 33, 0x7fffffff, 0x80000000, 0xffffffff)
    # how many calls of each kind the file must hold, from the tables (the harness fails on any other count)
    lines = [f'N {len(GAS_BRANCHES) * 2 * len(FLAGS)} {len(STOCK) * 2 * len(indices)}',
             'R 0x00300000 0x200000', 'R 0x00600000 0x10000', 'R 0x00101000 0x1000', 'R 0x00915000 0x1000']
    # mrs r3, apsr; lsrs r3, r3, #28; lsls r3, r3, #16; lsls r0, r1, #8; orrs r0, r3; adds r0, #2 or #1; bx lr:
    # r0 = the NZCV the code arrived with << 16 | r1 << 8 | 2 (taken) or 1 (fall-through)
    taken = 'eff30083' '1b0f' '1b04' '0802' '1843' '0230' '7047'
    falls = 'eff30083' '1b0f' '1b04' '0802' '1843' '0130' '7047'
    udf = 'fede'                      # udf #0xfe: the bytes the hook overwrites must never run
    slot = 0
    for condition, delta, code in GAS_BRANCHES:
        for shape, prefix, at in shapes(bytes.fromhex(code)):
            address = 0x400000 + 0x100 * slot
            base = 0x600000 + 64 * slot + 4 * (slot & 1)
            instructions, tramp, _, _ = generate(prefix + bytes(32), address)
            size = sum(x.size for x in instructions)
            target = address + at + delta
            lines += [f'W {address:#x} {udf * (size // 2)}', f'W {address + size:#x} {falls}',
                      f'W {target:#x} {taken}', f'W {base:#x} {tramp.hex()}']
            r1_taken = 1 if at else 0x55
            r1_falls = 1 if at or shape == 'first' else 0x55
            for k, flags in enumerate(FLAGS):
                want = k << 16 | ((r1_taken << 8 | 2) if PASSES[condition](*flags) else (r1_falls << 8 | 1))
                lines.append(f'X {condition}{delta:+#x}/{len(code) // 2}/{shape}/nzcv={k:x} {base | 1:#x} {k << 28:#x} 0 0x55 1 {want:#x}')
            slot += 1
    for firmware, d in zip(('1.82', '1.85'), dirs):
        from elftools.elf.elffile import ELFFile
        data = (Path(d) / 'apl_bdv').read_bytes()
        sha, table = STOCK[firmware]
        if hashlib.sha256(data).hexdigest() != sha:
            raise SystemExit(f'{d}/apl_bdv is not the stock {firmware} apl_bdv')
        elf = ELFFile(__import__('io').BytesIO(data))
        segment = next(s for s in elf.iter_segments() if s['p_type'] == 'PT_LOAD' and s['p_vaddr'] <= H12 < s['p_vaddr'] + s['p_filesz'])
        function = segment.data()[H12 - segment['p_vaddr']:H12 - segment['p_vaddr'] + H12_FUNCTION]
        instructions, tramp, _, _ = generate(function[:32], H12)
        size = sum(x.size for x in instructions)
        # the table: entries 0, 5 and 31 valid (valid byte 1), 7 present but not valid, every field distinct
        page = bytearray(0x1000)
        fields = {}
        for index, valid in ((0, 1), (5, 1), (7, 2), (31, 1)):
            e = table - 0x915000 + 0x1c * index
            page[e] = valid
            struct.pack_into('<H', page, e + 0xa, 0x1000 + index)
            struct.pack_into('<I', page, e + 0x10, 0xc0de0000 + index)
            page[e + 0x14:e + 0x17] = bytes((0x40 + index, 0x80 + index, 0xc0 + index))
            fields[index] = (valid, [0xc0de0000 + index, 0x1000 + index, 0x40 + index, 0x80 + index, 0xc0 + index])
        def expect(index):
            # the stock getter at 0x101170: an index below 32 whose valid byte is 1
            # copies five fields and returns 0; anything else writes 0x8000 to the first word and returns 2
            if index < 32 and fields.get(index, (0,))[0] == 1:
                return 0, fields[index][1]
            return 2, [0x8000] + [0xa5a5a5a5] * 4
        base = 0x600000 + 64 * slot
        lines += [f'W 0x915000 {page.hex()}', f'W {H12:#x} {function.hex()}']
        for entry, label in ((H12 | 1, 'original'), (base | 1, 'trampoline')):
            if label == 'trampoline':
                lines += [f'W {H12:#x} {udf * (size // 2)}', f'W {base:#x} {tramp.hex()}']
            for index in indices:
                r0, out = expect(index)
                lines.append(f'O h12-{firmware}/{label}/{index:#x} {entry:#x} {index:#x} {r0:#x} ' + ' '.join(f'{w:#x}' for w in out))
        slot += 1
    return '\n'.join(lines) + '\n'


if __name__ == '__main__':
    if sys.argv[1:2] == ['--arm-cases']:
        Path(sys.argv[2]).write_text(arm_cases(sys.argv[3:5]), encoding='ascii', newline='\n')
    else:
        unittest.main()
