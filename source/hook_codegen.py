"""Thumb hook prefixes and their trampolines: the complete prefix a hook displaces (bounded IT blocks
included) and the relocated copy of it that runs elsewhere, ending in a jump to the first byte after it."""
import re
import struct
from capstone import CS_GRP_CALL, CS_GRP_JUMP
from capstone.arm import ARM_OP_IMM, ARM_OP_MEM, ARM_OP_REG, ARM_REG_PC

# ldr.w pc, [pc, #0] at a 4-aligned address loads the word right after it (PC reads as address + 4)
LOAD_PC = b'\xdf\xf8\x00\xf0'
NOP = b'\x00\xbf'
# one trampoline's limit in a launch plan (platform/delivery/plan.h UB_PLAN_MAX_TRAMPOLINE)
MAX_TRAMPOLINE = 64
# the condition field's names in Capstone's spelling (0b1110 and 0b1111 are no conditional branch)
CONDITIONS = ('eq', 'ne', 'hs', 'lo', 'mi', 'pl', 'vs', 'vc', 'hi', 'ls', 'ge', 'lt', 'gt', 'le')


def touches_pc(instruction):
    """(reads PC, writes PC): Capstone's register lists, plus what they leave out: adr reads PC (its
    16-bit form lists no read) and rfe writes it."""
    reads, writes = instruction.regs_access()
    name = instruction.mnemonic.split('.')[0]
    return ARM_REG_PC in reads or name.startswith('adr'), ARM_REG_PC in writes or name.startswith('rfe')


def hook_prefix(disassembler, code, address, minimum=4):
    instructions = []
    predicated = set()
    size = remaining = 0
    for instruction in disassembler.disasm(code, address):
        if instruction.address != address + size:
            raise ValueError('Noncontiguous hook prefix')
        mnemonic = instruction.mnemonic
        is_it = re.fullmatch(r'it[te]{0,3}', mnemonic) is not None
        if is_it:
            if remaining:
                raise ValueError('Nested IT in hook prefix')
            remaining = len(mnemonic) - 1
        elif remaining:
            # These instructions must remain one-for-one copies: expanding
            # even a literal load would change which operations IT predicates.
            if instruction.group(CS_GRP_JUMP) or instruction.group(CS_GRP_CALL) or any(touches_pc(instruction)):
                raise ValueError('Unsupported flow or PC access inside hook IT block')
            predicated.add(instruction.address)
            remaining -= 1
        instructions.append(instruction)
        size += instruction.size
        if size >= minimum and not remaining:
            return instructions, predicated
    raise ValueError('Truncated hook prefix or incomplete IT block')


def conditional_branch(instruction):
    """(condition, target) of a Thumb B<cond>, encoding T1 (16-bit) or T3 (32-bit), else None. Read
    from the bytes (ARMv7-M/AR encodings A8.8.18) and refused unless the disassembler reads the same
    instruction (mnemonic and target)."""
    raw = bytes(instruction.bytes)
    first, = struct.unpack_from('<H', raw)
    if instruction.size == 2 and first & 0xf000 == 0xd000 and (first >> 8) & 0xf < 0xe:
        condition = (first >> 8) & 0xf
        offset = (((first & 0xff) ^ 0x80) - 0x80) * 2
    elif instruction.size == 4:
        second, = struct.unpack_from('<H', raw, 2)
        if first & 0xf800 != 0xf000 or second & 0xd000 != 0x8000 or (first >> 6) & 0xf >= 0xe:
            return None
        condition = (first >> 6) & 0xf
        # imm32 = SignExtend(S:J2:J1:imm6:imm11:'0')
        value = (((first >> 10) & 1) << 20 | ((second >> 11) & 1) << 19 | ((second >> 13) & 1) << 18
                 | (first & 0x3f) << 12 | (second & 0x7ff) << 1)
        offset = value - (1 << 21) if value & (1 << 20) else value
    else:
        return None
    target = (instruction.address + 4 + offset) & 0xffffffff
    immediates = [o.imm & 0xffffffff for o in instruction.operands if o.type == ARM_OP_IMM]
    if instruction.mnemonic.split('.')[0] != 'b' + CONDITIONS[condition] or immediates != [target]:
        raise ValueError('Conditional branch read differently by the disassembler: ' + str(instruction))
    return condition, target


def hook_trampoline(instructions, address, read_word, assemble):
    """The trampoline of a complete prefix (hook_prefix) at address: (bytes, relocated literals,
    relocated branches). It runs at any 4-aligned address. Each instruction is
      - copied when it neither reads nor writes PC;
      - relocated when it is ldr <reg>, [pc, #imm] (a 32-bit load into r0-r12 or lr): movw/movt of the
        literal's value (read_word);
      - relocated when it is B<cond> (T1 or T3) to a target outside the prefix: B<inverse> skips an
        absolute jump to the target, so a failed condition continues with the rest of the prefix as
        the original does, and neither path changes a register or a flag;
      - refused otherwise: any other branch or call (cbz/cbnz, b, bl, blx, bx, tbb), any other write
        to PC (mov pc, pop {pc}, ldr pc, rfe), any other PC-relative form (adr, narrower or doubleword
        literal loads, add/sub with pc), and a branch into the prefix (the hook overwrites those bytes).
    The trampoline ends with an absolute jump to address + size: its last word is that address | 1
    (the loaders check it)."""
    size = sum(x.size for x in instructions)
    code = b''
    literals = []
    branches = []
    for x in instructions:
        branch = conditional_branch(x)
        if branch is not None:
            condition, target = branch
            if address <= target < address + size:
                raise ValueError('Conditional branch into the hook prefix: ' + str(x))
            jump = (NOP if (len(code) + 2) % 4 else b'') + LOAD_PC + struct.pack('<I', target | 1)
            # T1 B<inverse> to the first byte after the jump: PC reads as its own address + 4
            code += struct.pack('<H', 0xd000 | (condition ^ 1) << 8 | (len(jump) - 2) >> 1) + jump
            branches.append({'address': hex(x.address), 'condition': CONDITIONS[condition], 'target': hex(target)})
            continue
        if x.group(CS_GRP_JUMP) or x.group(CS_GRP_CALL):
            raise ValueError('Unsupported hook prologue flow: ' + str(x))
        mem = next((o for o in x.operands if o.type == ARM_OP_MEM and o.mem.base == ARM_REG_PC), None)
        reads_pc, writes_pc = touches_pc(x)
        if mem is not None:
            # only a 32-bit load into a general register is what movw/movt can stand for
            reg = x.reg_name(x.operands[0].reg) if x.operands[0].type == ARM_OP_REG else None
            if x.mnemonic.split('.')[0] != 'ldr' or len(x.operands) != 2 or reg in (None, 'sp', 'pc'):
                raise ValueError('Unsupported PC-relative prefix ' + str(x))
            literal = ((x.address + 4) & ~3) + mem.mem.disp
            value = read_word(literal)
            code += assemble(f'movw {reg}, #{value & 65535}; movt {reg}, #{value >> 16}')
            literals.append({'address': hex(x.address), 'literal': hex(literal), 'value': hex(value), 'register': reg})
        elif reads_pc:
            raise ValueError('Unsupported PC-relative prefix ' + str(x))
        elif writes_pc:
            # mov pc, pop {pc}, ldr pc: the prefix ends a path; what follows it is another one's entry
            raise ValueError('Unsupported hook prologue flow: ' + str(x))
        else:
            code += x.bytes
    if len(code) % 4:
        code += NOP
    code += LOAD_PC + struct.pack('<I', address + size + 1)
    if len(code) > MAX_TRAMPOLINE:
        raise ValueError(f'Hook trampoline of {len(code)} bytes exceeds {MAX_TRAMPOLINE}')
    return code, literals, branches
