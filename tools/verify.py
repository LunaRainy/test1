"""只用 Python 标准库校验 ELF、BIN、Intel HEX。用法：python tools/verify.py firmware"""
import hashlib
from pathlib import Path
import struct
import sys

BASE, RAM, RAM_END = 0x08000000, 0x20000000, 0x20005000


def check(ok, why):
    if not ok:
        raise ValueError(why)


def elf_image(data):
    check(data[:7] == b'\x7fELF\x01\x01\x01', 'expected ELF32 LE')
    kind, arch, _, entry, ph, sh = struct.unpack_from('<HHIIII', data, 16)
    check((kind, arch) == (2, 40), 'expected ARM executable')
    ps, pn, ss, sn = struct.unpack_from('<HHHH', data, 42)
    image, ram_top = bytearray(), RAM
    for i in range(pn):
        typ, offset, va, pa, fs, ms, flags, _ = struct.unpack_from('<8I', data, ph+i*ps)
        if typ != 1:
            continue
        check(fs <= ms and offset+fs <= len(data), 'bad LOAD size')
        check(flags & 3 != 3, 'RWX segment')
        if va >= RAM:
            check(va+ms <= RAM_END, 'RAM out of bounds')
            ram_top = max(ram_top, va+ms)
        else:
            check(va == pa and BASE <= va and va+ms <= BASE+65536, 'bad code address')
        if not fs:
            continue
        check(BASE <= pa and pa+fs <= BASE+65536, 'bad load address')
        start = pa-BASE
        check(start >= len(image), 'overlapping or unsorted LOAD')
        image += bytes(start-len(image)) + data[offset:offset+fs]
    # 符号从 ELF 自身读取，免装 pyelftools，也不要求校验电脑装有 Arm GCC。
    sections = [struct.unpack_from('<10I', data, sh+i*ss) for i in range(sn)]
    symbols = {}
    for sec in sections:
        if sec[1] != 2:
            continue
        strings = sections[sec[6]][4]
        for off in range(sec[4], sec[4]+sec[5], sec[9]):
            pos, value = struct.unpack_from('<II', data, off)
            name = data[strings+pos:data.index(0, strings+pos)].decode('ascii', errors='replace')
            symbols[name] = value
    check(symbols['g_pfnVectors'] == BASE, 'vector origin')
    check(symbols['_estack'] == RAM_END and RAM_END-ram_top >= 4096, 'stack space')
    check(entry == struct.unpack_from('<I', image, 4)[0], 'entry != reset')
    return image, symbols, ram_top


def hex_image(text):
    memory, upper, end = {}, 0, False
    for i, line in enumerate(text.splitlines(), 1):
        check(line.startswith(':') and not end, f'bad HEX record {i}')
        rec = bytes.fromhex(line[1:])
        check(len(rec) == rec[0]+5 and sum(rec) % 256 == 0, f'HEX checksum {i}')
        addr, kind, payload = int.from_bytes(rec[1:3], 'big'), rec[3], rec[4:-1]
        if kind == 0:
            for j, x in enumerate(payload):
                a = upper + addr + j
                check(BASE <= a < BASE+65536 and a not in memory, f'HEX address {a:x}')
                memory[a] = x
        elif kind in (2, 4):
            check(len(payload) == 2, 'bad extended address')
            upper = int.from_bytes(payload, 'big') << (4 if kind == 2 else 16)
        elif kind == 1:
            check(not payload, 'bad EOF')
            end = True
        else:
            check(kind in (3, 5) and len(payload) == 4, 'unknown HEX record')
    check(end and min(memory) == BASE, 'missing EOF or wrong origin')
    return bytes(memory.get(a, 0) for a in range(BASE, max(memory)+1))


def main(folder):
    data = {ext: (folder/('fsync.'+ext)).read_bytes() for ext in ('bin', 'hex', 'elf')}
    image, syms, top = elf_image(data['elf'])
    check(0 < len(image) <= 65536 and image == data['bin'] == hex_image(data['hex'].decode('ascii')),
          'ELF/BIN/HEX mismatch')
    check(struct.unpack_from('<I', image)[0] == RAM_END, 'incorrect SP')
    print(f'PASS ELF/BIN/HEX 0x{BASE:08X}..0x{BASE+len(image)-1:08X} ({len(image)} B)')
    print(f'PASS MSP=0x{RAM_END:08X} static RAM={top-RAM} B free={RAM_END-top} B')
    for idx, name in [(1, 'Reset_Handler'), (15, 'SysTick_Handler'),
                      (16+29, 'TIM3_IRQHandler'), (16+37, 'USART1_IRQHandler')]:
        vec, = struct.unpack_from('<I', image, idx*4)
        check(vec == syms[name] | 1 and vec & 1 and BASE <= vec < BASE+len(image)
              and vec != syms['Default_Handler'] | 1, name)
        print(f'PASS vector[{idx}] {name} 0x{vec:08X}')
    for ext, contents in data.items():
        print(hashlib.sha256(contents).hexdigest(), ' fsync.'+ext)


if __name__ == '__main__':
    main(Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]/'firmware')
