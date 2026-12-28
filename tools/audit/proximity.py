"""MW2_ELF=/tmp/mw.elf python tools/audit/proximity.py [path/to/MW2.PRJ]

Compare the DOS flight loop with the port across successive proximity hits.
Use synthetic models and stub presentation callbacks. Preserve the RNG, damage
and hit counters between iterations, including the 127-entry RNG wrap.
"""
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from simdiff import emu, TICKS


def native(events):
    e = emu()
    e.call(0x49fe0, eax=0)
    slot = 0x153940
    e.w32(0x95870, 0)
    e.w32(0x961c8, 4)
    e.w32(0x9586c, e.alloc(16))
    e.w32(0x982dc, 0)
    e.w32(0x9ee48, -1)
    e.write(0xa5630, bytes(80))
    parts, locations = {}, {}
    for actor in range(-1, 3):
        obj, ctrl, part, loc = (e.alloc(size) for size in (256, 512, 64, 320))
        idx = actor + 1
        e.w32(0xf8a40 + idx * 4, obj)
        e.w32(obj + 4, idx)
        e.w32(obj + 8, max(actor, 0))
        e.w8(0xfb571 + max(actor, 0) * 0x26, max(actor, 0))
        e.w32(obj + 0x20, ctrl)
        model = e.alloc(128)
        e.w32(obj + 0x40, model)
        e.w32(model + 0x6c, part)
        e.w32(obj + 0x54, 550)
        if actor >= 0:
            e.w32(obj + 0x50, 1000)
        e.w32(ctrl + 0xe8, 450)
        e.w32(ctrl, obj)
        e.w32(ctrl + 0x58, loc)
        e.w32(ctrl + 0xa0, 2)
        e.w16(part + 2, 0x100)
        e.w16(part + 0x14, idx)
        e.w16(part + 0x16, 3)
        for j in range(8):
            for k in (0, 4, 8):
                e.w32(loc + 40 * j + k, 200 << 16)
        parts[actor], locations[actor] = part, loc

    def position(em):
        for reg, value in zip(('edx', 'ebx', 'ecx'), (0, 500, 0)):
            em.w32(em.reg(reg), value)

    e.stub(0x1df60, position)
    for addr in (0x1d960, 0x1d9f0, 0x28c70, 0x23650, 0x1e7e0, 0x1e7a0):
        e.stub(addr)
    e.stub(0x1d840, pops=12)
    e.stub(0x50f20, lambda em: em.w32(slot + 0x38, 0), pops=16)
    for owner, target, ticks, status in events:
        e.w32(TICKS, ticks)
        if status in (3, 4):
            e.call(0x517c0, eax=0, edx=500, ebx=0, ecx=1410 if status == 3 else 140, stack=(0x100,))
        else:
            e.w16(parts[target] + 2, 0x70 if status == 2 else 0x100)
            if status == 1:
                obj = e.r32(0xf8a40 + 4 * (target + 1))
                e.w16(obj + 0x14, 2)
                e.w32(e.r32(obj + 0x20) + 0xa0, 4)
            e.write(slot, bytes(80))
            for offset, value in ((0, 4), (0x10, 100 << 16), (0x24, 50), (0x2c, parts[owner]),
                                  (0x30, target + 1), (0x34, 0x200), (0x38, 0x8001),
                                  (0x40, owner + 1), (0x44, 2)):
                e.w32(slot + offset, value)
            e.call(0x506f0)
            if status == 2:
                assert e.r32(slot + 4) & 0x400
        state = [int(bool(e.r32(slot + 0x38))), e.r32(0x9e8f4), e.rs32(0x9ee48) - 1]
        state += [e.r32(loc + j * 40 + k) for loc in locations.values() for j in range(8) for k in (0, 4)]
        state += [e.r16(base + 2 * j) for base in (0xa5645, 0xa565c) for j in range(4)]
        yield state


def port(events):
    root = Path(__file__).resolve().parents[2]
    sources = 'fx ai combat mtbl anim mek mech3d wtb bwd prj datapath'.split()
    with TemporaryDirectory() as tmp:
        binary = Path(tmp) / 'proximity'
        subprocess.run(['cc', '-std=c99', '-D_DEFAULT_SOURCE', '-O1', '-Isrc', Path(__file__).with_suffix('.c'),
                        *['src/' + s + '.c' for s in sources], '-lm', '-o', binary], cwd=root, check=True)
        inputs = ''.join('%d %d %d %d\n' % event for event in events)
        return [list(map(int, line.split())) for line in subprocess.check_output(
            [binary, *sys.argv[1:]], input=inputs, text=True).splitlines()]


if __name__ == '__main__':
    events = [(a, b, t, 0) for t in [1, 6, 7, 12] * 4 for a in range(-1, 3) for b in range(-1, 3) if a != b]
    events += [(a, 2, 6, 1) for a in (-1, 0, 1)]
    # GOUDSCN1: the guided missile reached a 0x70 skeleton pivot, then
    # another shot in the same salvo hit a collidable armour part.
    events += [(0, -1, 16, 2), (0, -1, 16, 0), (-1, 1, 6, 2), (1, -1, 6, 0)]
    # A proximity burst can also leave the source for subsequent area damage.
    events += [(-1, 1, 6, 2)] + [(0, 0, ticks, 3) for ticks in (6, 6, 7, 6, 12)]
    events += [(-1, 1, 6, 2), (0, 0, 6, 4)]
    for i, (dos, actual) in enumerate(zip(native(events), port(events), strict=True)):
        if dos != actual:
            diff = [(j, a, b) for j, (a, b) in enumerate(zip(dos, actual, strict=True)) if a != b]
            raise SystemExit(f'event {i} {events[i]}: differing fields (index, DOS, port) {diff}')
    print(f'{len(events)} impact and splash updates matched')
