"""可选：用 Unicorn 执行真正的 Thumb 固件。仅模拟外设就绪位及手工注入中断。
不模拟模拟电气特性、晶振误差、时钟延迟、异常嵌套或 TIM3 波形。
"""
import struct
import sys
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_CPU_ARM_CORTEX_M3

ROOT = Path(__file__).resolve().parents[1]
IMAGE = (Path(sys.argv[1]) if len(sys.argv)>1 else ROOT/'firmware')/'fsync.bin'
FLASH, RCC, TIM, UART = 0x08000000, 0x40021000, 0x40000400, 0x40013800
RETURN = FLASH+0xff00


class Board:
    def put(self, a, x):
        self.cpu.mem_write(a, struct.pack('<I', x))

    def get(self, a):
        return int.from_bytes(self.cpu.mem_read(a, 4), 'little')

    def __init__(self, auto):
        u = self.cpu = Uc(UC_ARCH_ARM, UC_MODE_MCLASS | UC_MODE_THUMB)
        u.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)
        self.serial = bytearray()
        for a, length in [(FLASH, 65536), (0x20000000, 20480), (0x40000000, 0x30000),
                          (0x42000000, 0x600000), (0xe000e000, 0x2000)]:
            u.mem_map(a, length)
        u.mem_write(FLASH, IMAGE.read_bytes())
        u.mem_write(0x20000000, b'\xa5'*20480)
        self.put(RCC, 0x83)                      # HSI ON + RDY
        self.put(UART, 0xc0)                     # TXE / TC
        self.put(0x40010c08, 0 if auto else 4096)
        u.hook_add(UC_HOOK_MEM_READ, self.ready, begin=RCC, end=RCC+4)
        u.hook_add(UC_HOOK_MEM_WRITE, self.alias, begin=0x42000000, end=0x425fffff)
        u.hook_add(UC_HOOK_MEM_WRITE, self.output, begin=UART+4, end=UART+4)
        u.reg_write(UC_ARM_REG_SP, self.get(FLASH))
        u.emu_start(self.get(FLASH+4), RETURN, count=80000)
        assert b'FSYNC F103C8' in self.serial, (hex(u.reg_read(UC_ARM_REG_PC)), self.serial)
        assert self.get(0xe000ed08) == FLASH
        assert self.get(RCC+4) & 0x3f3f0f == 0x1d040a, hex(self.get(RCC+4))
        assert self.get(UART+8) == 625
        assert self.get(TIM+0x28) == 71 and self.get(TIM+0x2c) == 33332
        assert self.get(TIM) & 0x81 == 0x81 and self.get(TIM+0xc) & 1
        assert self.get(TIM+0x18) == self.get(TIM+0x1c) == 0x6868
        assert self.get(TIM+0x20) == 0x1111
        assert self.get(0x40010800) >> 24 == 0xbb and self.get(0x40010c00) & 255 == 0xbb
        assert self.get(0x40010804) & 0xff0 == 0x8b0
        print('PASS boot', self.serial.decode().strip())

    def ready(self, u, access, a, size, val, data):
        v = self.get(a)
        if a == RCC:
            self.put(a, (v & ~0x02020002) | ((v & 0x01010001) << 1))
        elif a == RCC+4:
            self.put(a, (v & ~12) | ((v & 3) << 2))

    def alias(self, u, access, a, size, val, data):
        # 对 F1 的外设位带别名写作最小转换。
        word = 0x40000000+((a-0x42000000)//128)*4
        mask = 1 << ((a//4) % 32)
        v = self.get(word)
        self.put(word, (v | mask) if val else (v & ~mask))

    def output(self, u, access, a, size, val, data):
        self.serial.append(val & 255)

    def irq(self, num):
        u = self.cpu
        ctx = u.context_save()
        u.reg_write(UC_ARM_REG_LR, RETURN | 1)
        u.emu_start(self.get(FLASH+4*(16+num)), RETURN, count=20000)
        assert u.reg_read(UC_ARM_REG_PC) == RETURN
        u.context_restore(ctx)

    def run(self, count=30000):
        u = self.cpu
        u.emu_start(u.reg_read(UC_ARM_REG_PC) | 1, RETURN, count=count)

    def send(self, line):
        self.serial.clear()
        for c in (line+'\r\n').encode():
            self.put(UART+4, c)
            self.put(UART, 0xe0)
            self.irq(37)
            self.put(UART, 0xc0)
        self.run()
        reply = self.serial.decode()
        assert reply, line
        return reply

    def tick(self):
        # ISR 写入的值用于下一帧。这里读取寄存器描述，未模拟影子寄存器传输本身。
        self.put(TIM+0x10, 1)
        self.irq(29)
        self.run(12000)
        t = self.get(TIM+0x2c)+1
        assert self.get(TIM+0x38) == 10
        return t, self.get(TIM+0x34), self.get(TIM+0x3c), self.get(TIM+0x40)


b = Board(False)
# 不发任何串口命令，先确认第一帧已预装载，随后持续输出完整基准脉冲。
assert b'PWM RUN' in b.serial and b.get(TIM+0x34)==1500
steady = [b.tick() for _ in range(6)]
assert all((w,a,d)==(1500,0,0) for t,w,a,d in steady)
assert sum(t for t,*_ in steady)==200000
assert 'NOW f=6 RUN' in b.send('status')
print('PASS unstrapped boot: PA6 30 Hz / 1500 us without UART commands')
assert 'OK queued STOP' in b.send('stop')
assert b.tick()[1] == b.tick()[1] == 0
assert 'OK queued RUN' in b.send('start')
assert [b.tick()[1] for _ in range(3)] == [1500]*3
assert 'ERR' in b.send('width 33333')
assert 'OK' in b.send('drop 3')
lost = [b.tick() for _ in range(3)]
assert sum(t for t, *_ in lost)==100000 and all((w, a, d)==(0, t, 0) for t,w,a,d in lost)
assert b.tick()[1:] == (1500,0,0)
b.tick()
assert 'OK' in b.send('single 1')
t,w,a,d = b.tick()
assert (w,a,d) == (1,0,t) and b.tick()[1:] == (1500,0,0)
b.tick()
assert 'OK' in b.send('pol L')
assert b.tick()[1]==0 and b.tick()[1]==0
assert b.tick()[1]==1500 and b.get(TIM+0x20)==0x1113
b.tick()
assert 'OK' in b.send('plan 2 1 3 1 0')
assert 'OK' in b.send('case 900')
seq=[b.tick() for _ in range(7)]
for i,(t,w,a,d) in enumerate(seq):
    assert (w,a,d)==[(1500,0,0),(1500,0,0),(0,t,0),(900,0,t),(900,0,t),(900,0,t),(1500,0,0)][i]
b.tick()
assert b'RUN DONE' in b.serial
print('PASS IRQ/USART, drop, single, polarity, case, markers and DONE')
b = Board(True)
assert b'OK queued NORMAL' in b.serial
assert all(b.tick()[1:]==(1500,0,0) for _ in range(12))
for _ in range(6):
    t,w,a,d=b.tick()
    assert (w,a,d)==(0,t,0)
for _ in range(6):
    t,w,a,d=b.tick()
    assert (w,a,d)==(50,0,t)
print('PASS PB12 automatic first round 12/6/6')
# 首轮已检查前 24 帧。继续执行到倒数一轮等待结束，并检查最后一轮和回到 RUN。
for i in range(24, 3300):
    t,w,a,d=b.tick()
    slot=i%30
    assert t in (33333,33334)
    if 12<=slot<18:
        assert (w,a,d)==(0,t,0)
    elif 18<=slot<24:
        assert 1<=w<t and (a,d)==(0,t)
    else:
        assert (w,a,d)==(1500,0,0)
for i in range(24):
    t,w,a,d=b.tick()
    assert (w,a,d)==((1500,0,0) if i<12 else (0,t,0) if i<18 else (2000,0,t))
assert b.tick()[1:]==(1500,0,0)
b.tick()
assert b.serial.count(b' RECOVER ')==111 and b.serial.count(b' WAIT ')==110
assert b.serial.count(b' RUN DONE ')==1
assert 'late=0 log_lost=0 rx_errors=0' in b.send('status')
print('PASS PB12 complete sweep: 3324 slots, 111 RECOVER events, 110 waits, RUN DONE')
