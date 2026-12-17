#!/usr/bin/env python3
"""Sequence tests: drive the real in-mission program (glview) headless through scripted action sequences and check
the end states it dumps (the TEST ONLY hooks in tools/glview.c: MW2_STATE_DUMP, MW2_HOLD, MW2_SHOT, MW2_TEST_*).

    python3 tests/sequences/run_sequences.py [-j N] [--glview PATH] [--only NAME[,NAME]] [-v] [--list]

Environment: MW2_GAME_DIR (default ../MW2-game: 3d/models.prj, 3d/textures.prj, 3d/skygnd.par, cd/ for voice tests), MW2_GTEST (an
installed game directory with the CFG files, default /tmp/gtest), SEQ_OUT (work directory, default /tmp/mw2seq),
SEQ_TIME_SCALE (timeout multiplier, e.g. 4 under ASAN), MW2_TEST_CD_ISO (optional disc image for the movie ISO check).
Prints PASS / FAIL per sequence; exits 1 if any failed (2 if the setup is missing).
"""
import argparse
import concurrent.futures as cf
from itertools import cycle
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..'))
GAME = os.environ.get('MW2_GAME_DIR', os.path.abspath(os.path.join(REPO, '..', 'MW2-game')))
DISC = os.path.join(GAME, 'cd')
GTEST = os.environ.get('MW2_GTEST', '/tmp/gtest')
OUT = os.environ.get('SEQ_OUT', '/tmp/mw2seq')
TSCALE = float(os.environ.get('SEQ_TIME_SCALE', '1'))
GLVIEW = os.path.join(REPO, 'glview')
# Every run is headless, in one environment: SDL's offscreen video driver (its windows have a Vulkan surface - the
# GPU picture is drawn and read back as on screen; VK_EXT_headless_surface) and no audio device. The pictures are made
# with Mesa's software Vulkan driver (lavapipe, package mesa-vulkan-drivers) when it is installed, whatever GPU the
# machine has, so that a run looks the same from one machine to the next
HEADLESS = {'SDL_VIDEODRIVER': 'offscreen', 'SDL_AUDIODRIVER': 'dummy'}
for _icd in ('/usr/share/vulkan/icd.d/lvp_icd.json', '/usr/share/vulkan/icd.d/lvp_icd.x86_64.json'):
    if os.path.exists(_icd) and 'VK_DRIVER_FILES' not in os.environ and 'VK_ICD_FILENAMES' not in os.environ:
        HEADLESS.update({'VK_DRIVER_FILES': _icd, 'VK_ICD_FILENAMES': _icd})
        break
VERBOSE = False

ASAN_RE = re.compile(r'ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:|SUMMARY: UndefinedBehaviorSanitizer')


# ---------------------------------------------------------------- running the program

class Result:
    def __init__(self, name, out, rc, wall, shots):
        self.name, self.out, self.rc, self.wall, self.shots = name, out, rc, wall, shots
        self.states, self.msgs = [], []
        for line in out.splitlines():
            if line.startswith('STATE '):
                f = line.split()
                d = {'tag': f[1]}
                for kv in f[2:]:
                    k, _, v = kv.partition('=')
                    d[k] = v
                for k, v in list(d.items()):
                    if k in ('tag', 'weapons'):
                        continue
                    try:
                        d[k] = int(v, 0)
                    except ValueError:
                        try:
                            d[k] = float(v)
                        except ValueError:
                            pass
                d['w'] = [tuple(int(x) for x in s.split(':')) for s in d.get('weapons', '').split(';') if s]   # (id, state, ammo, loc)
                self.states.append(d)
            elif line.startswith('MSG ') or line.startswith('MSGV '):
                m = re.match(r'MSGV? now=(-?\d+)(?: voice=-?\d+)? (.*)$', line)
                if m:
                    self.msgs.append((int(m.group(1)), m.group(2).strip()))
        self.sanitizer = [l for l in out.splitlines() if ASAN_RE.search(l)]

    def at(self, t):
        """the first periodic dump at or after autopilot time t (else the last state)"""
        for s in self.states:
            if s['t'] >= t - 1e-3:
                return s
        return self.states[-1] if self.states else {}

    def before(self, t):
        """the last periodic dump at or before autopilot time t"""
        prev = self.states[0] if self.states else {}
        for s in self.states:
            if s['t'] > t + 1e-3:
                break
            prev = s
        return prev

    def span(self, t0, t1):
        return [s for s in self.states if t0 - 1e-3 <= s['t'] <= t1 + 1e-3]

    @property
    def last(self):
        return self.states[-1] if self.states else {}

    def tag(self, tag):
        for s in self.states:
            if s['tag'] == tag:
                return s
        return None

    def msg_time(self, text):
        """sim ms of the first message containing text (None if never)"""
        for now, m in self.msgs:
            if text.lower() in m.lower():
                return now
        return None


def write_userstar(path, skel, loadout):
    src = os.path.join(GTEST, 'USERSTAR.BWD')
    d = bytearray(open(src, 'rb').read())
    gps = d.find(b'GPS\0')
    # GPS chunk (shell layout): skeleton name at chunk +36, loadout at +45, 9 bytes each
    for off, s in ((gps + 36, skel), (gps + 45, loadout)):
        b = s.lower().encode()[:8]
        d[off:off + 9] = b + b'\0' * (9 - len(b))
    open(path, 'wb').write(d)


def install_dir(name, mech):
    d = os.path.join(OUT, name, 'game')
    if os.path.isdir(d):
        shutil.rmtree(d)
    os.makedirs(d)
    for e in os.listdir(GTEST):
        p = os.path.join(GTEST, e)
        # Keep read-only assets linked. Each run writes its own game settings,
        # user star and mission results even when the fixture links those files.
        if os.path.isdir(p) or (os.path.islink(p) and (not os.path.isfile(p) or e.lower().endswith(('.prj', '.sfl')))):
            os.symlink(os.path.realpath(p), os.path.join(d, e))
        else:
            shutil.copy(p, os.path.join(d, e))
    if mech:
        write_userstar(os.path.join(d, 'USERSTAR.BWD'), *mech.split('/'))
    with open(os.path.join(OUT, name, 'mw2port.cfg'), 'w') as f:
        # hud_layout=original: the picture checks measure the original's 4:3 HUD (hud_layout_wide checks the port's wide one)
        f.write('game=%s\nrenderer=enhanced\ntextures=original\nhud_layout=original\n' % d)
    return d


def run(name, secs, throttle=-9, twist=-999, fire=0, jet=0, keys=(), hold=(), env=None, mech='timbrwlf/tbr00std',
        mission='YELLSCN1', shots=(), dump='/0.25', nostart=False, size=None, edition='enhanced', files=None, dos_look=False,
        look3dfx=False, lookati=False, look=None):
    """One headless mission run of `secs` autopilot seconds (1/30 s frames). throttle -9 / twist -999: the keys drive
    them; keys: [(t, 'key')] presses; hold: [(t0, t1, 'key')]; shots: [(t, 'label')] -> Result.shots[label] = ppm path"""
    os.makedirs(os.path.join(OUT, name), exist_ok=True)
    size = size or ('640x400' if shots else '320x200')   # the renderer is most of the cost: small unless pictures are checked
    gd = install_dir(name, mech)
    for fn, data in (files or {}).items():
        path = os.path.join(gd, fn)
        if os.path.islink(path) or (data is None and os.path.lexists(path)):
            os.unlink(path)
        if data is not None:
            with open(path, 'wb') as f:
                f.write(data)
    e = dict(os.environ)
    for k in list(e):
        if k.startswith('MW2_'):
            del e[k]
    e.update({'MW2_CONFIG': os.path.join(OUT, name, 'mw2port.cfg'), 'MW2_INSTALL_DIR': gd, **HEADLESS,
              'MW2_SIZE': size, 'MW2_SKYGND': os.path.join(GAME, '3d', 'skygnd.par'),
              'MW2_EDITION': edition, 'MW2_STATE_DUMP': dump,
              'MW2_AUTOPILOT': '%g,%g,%g,%d,%s,1,%d' % (secs, throttle, twist, fire, os.path.join(OUT, name, 'final.ppm'), jet)})
    e.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    if nostart:
        e['MW2_NO_STARTUP'] = '1'
    if keys:
        e['MW2_KEYS'] = ','.join('%g:%s' % (t, k) for t, k in sorted(keys, key=lambda x: x[0]))
    if hold:
        e['MW2_HOLD'] = ','.join('%g-%g:%s' % h for h in hold)
    sp = {}
    if shots:
        for t, label in shots:
            sp[label] = os.path.join(OUT, name, label + '.ppm')
            if os.path.exists(sp[label]):
                os.remove(sp[label])
        e['MW2_SHOT'] = ','.join('%g:%s' % (t, sp[l]) for t, l in shots)
    sp['final'] = os.path.join(OUT, name, 'final.ppm')
    if env:
        e.update({k: str(v) for k, v in env.items()})
    cmd = [GLVIEW, os.path.join(GAME, '3d', 'models.prj'), os.path.join(GAME, '3d', 'textures.prj'), 'ati', '@', mission]
    if dos_look:   # the DOS edition's look: the DOS MW2.PRJ as models and textures (scratch/s11/mtdos.sh)
        dprj = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2', 'MW2.PRJ')
        cmd = [GLVIEW, dprj, dprj, 'dos', '@', mission]
        e['MW2_EDITION'] = 'dos'
    if look3dfx:   # RENDERER = 3DFX: the 3Dfx archive's own textures (portcfg_edition: textures = models, kind 3dfx)
        cmd = [GLVIEW, os.path.join(GAME, '3d', 'models.prj'), os.path.join(GAME, '3d', 'models.prj'), '3dfx', '@', mission]
        e['MW2_EDITION'] = '3dfx'
    if look in ('s3', 'pvr', 'mga'):
        archive = os.path.join(GAME, '3d', look, 'MW2.PRJ')
        cmd = [GLVIEW, archive, archive, look, '@', mission]
        e['MW2_EDITION'] = look
        e['MW2_SKYGND'] = os.path.join(GAME, '3d', look, 'skygnd.par')
        if look == 'pvr':
            e.setdefault('MW2_SKYGND_FOG', e['MW2_SKYGND'])
    if lookati:   # RENDERER = ATI RAGE: the ATi archive for models, data and textures, its own sky file, no fog (portcfg_edition)
        cmd = [GLVIEW, os.path.join(GAME, '3d', 'textures.prj'), os.path.join(GAME, '3d', 'textures.prj'), 'ati', '@', mission]
        e['MW2_EDITION'] = 'ati'
        e['MW2_SKYGND'] = os.path.join(GAME, '3d', 'ati', 'skygnd.par')
        e.pop('MW2_SKYGND_FOG', None)
    t0 = time.time()
    try:
        p = subprocess.run(cmd, env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=(60 + secs * 3) * TSCALE)
        out, rc = p.stdout.decode('latin-1'), p.returncode
    except subprocess.TimeoutExpired as x:
        out, rc = (x.stdout or b'').decode('latin-1') + '\n[TIMEOUT]', -999
    with open(os.path.join(OUT, name, 'log.txt'), 'w') as f:
        f.write(' '.join('%s=%r' % (k, v) for k, v in sorted(e.items()) if k.startswith('MW2_')) + '\n' + out)
    return Result(name, out, rc, time.time() - t0, sp)


# ---------------------------------------------------------------- picture checks

def ppm(path):
    with open(path, 'rb') as f:
        data = f.read()
    parts = data.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]


def count_px(path, pred, box=None):
    """pixels satisfying pred(r, g, b); box = (x0, y0, x1, y1) in fractions of the frame"""
    if not path or not os.path.exists(path):
        return -1
    w, h, px = ppm(path)
    x0, y0, x1, y1 = box or (0, 0, 1, 1)
    X0, X1, Y0, Y1 = int(x0 * w), int(x1 * w), int(y0 * h), int(y1 * h)
    try:
        import numpy as np   # optional: fast path
        a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[Y0:Y1, X0:X1].astype(np.int32)
        return int(np.count_nonzero(pred(a[..., 0], a[..., 1], a[..., 2])))
    except ImportError:
        pass
    n = 0
    for y in range(Y0, Y1):
        row = px[(y * w + X0) * 3:(y * w + X1) * 3]
        r, g, b = row[0::3], row[1::3], row[2::3]
        for i in range(len(r)):
            if pred(r[i], g[i], b[i]):
                n += 1
    return n


def hud_green(path):
    """HUD instrument pixels: the HUD's green (text, compass, bars)"""
    return count_px(path, lambda r, g, b: (g > 140) & (r < 120) & (b < 120))


# ---------------------------------------------------------------- sequences

SEQUENCES = []


def sequence(fn):
    SEQUENCES.append(fn)
    return fn


class Check:
    def __init__(self, name):
        self.name, self.fails, self.notes, self.results = name, [], [], []

    def __call__(self, cond, what, detail=''):
        if not cond:
            self.fails.append(what + (' [' + detail + ']' if detail else ''))
        return cond

    def note(self, s):
        self.notes.append(s)

    def run(self, suffix='', **kw):
        r = run(self.name + suffix, **kw)
        self.results.append(r)
        if r.rc == -999:
            self.fails.append('run %s timed out' % (self.name + suffix))
        elif r.rc not in (0, 42):
            self.fails.append('run %s exited with %d' % (self.name + suffix, r.rc))
        if r.sanitizer:
            self.fails.append('sanitizer: ' + ' | '.join(r.sanitizer[:3]))
        if not r.states:
            self.fails.append('run %s: no state dump (hooks missing or crash)' % (self.name + suffix))
            raise Abort()
        return r


class Abort(Exception):
    pass


UP = 9.0   # the mission's start-up is over (online 5.97-7.95 s)


def pulses(t0, t1, key='space', every=0.3, length=0.1):
    out, t = [], t0
    while t < t1:
        out.append((round(t, 3), round(t + length, 3), key))
        t += every
    return out


def walk_and_fire_after(c, r, t, what):
    """after time t: the full-throttle key, a held right turn and a trigger press were scheduled; check they acted"""
    a, b = r.at(t), r.at(t + 2.0)
    c(b.get('kmh', 0) > 30, what + ': throttle works', 'kmh %.1f -> %.1f' % (a.get('kmh', 0), b.get('kmh', 0)))
    c(abs(r.at(t + 3.2)['heading'] - r.at(t + 2.0)['heading']) > 10, what + ': leg turn works',
      'heading %.1f -> %.1f' % (r.at(t + 2.0)['heading'], r.at(t + 3.2)['heading']))
    c(r.at(t + 4.0)['fired'] > r.before(t + 3.25)['fired'], what + ': trigger fires',
      'volleys %d -> %d' % (r.before(t + 3.25)['fired'], r.at(t + 4.0)['fired']))


def controls_after(t):
    """keys / holds: throttle full at t, right turn t+2..t+3, trigger t+3.3..t+3.45"""
    return [(t, '0')], [(t + 2.0, t + 3.0, 'right'), (t + 3.3, t + 3.45, 'space')]


@sequence
def shutdown_s_s(c):
    """s shuts down (HUD dark, no turning, coasts to a stop); a second s powers up: HUD, throttle, turn and fire back"""
    k, h = controls_after(22)
    r = c.run(secs=27, keys=[(UP, '0'), (11, 's'), (14, 's')] + k, hold=[(12, 13, 'right')] + h,
              shots=[(10.5, 'up'), (13.5, 'down'), (21.5, 'back')])
    c(r.at(11.2)['shut'] == 1 and r.at(11.2)['pow'] == 3, 'shut down after s', str(r.at(11.2).get('pow')))
    c(r.at(13.5)['kmh'] < 3, 'coasts to a stop while shut down', 'kmh %.1f' % r.at(13.5)['kmh'])
    c(abs(r.at(13.2)['heading'] - r.at(11.9)['heading']) < 0.5, 'no leg turn while shut down')
    g_up, g_down, g_back = hud_green(r.shots['up']), hud_green(r.shots['down']), hud_green(r.shots['back'])
    c(g_up > 500 and g_down < g_up * 0.1, 'HUD dark while shut down', 'green px up %d down %d' % (g_up, g_down))
    c(r.at(14.2)['shut'] == 0, 'second s powers up', 'shut %d' % r.at(14.2)['shut'])
    c(r.at(21.5)['pow'] == 2, 'online again within 8 s', 'pow %d' % r.at(21.5)['pow'])
    c(g_back > g_up * 0.8, 'HUD back after restart', 'green px %d vs %d' % (g_back, g_up))
    c(r.at(21.5)['throttle'] == 0 and r.at(21.5)['kmh'] < 1, 'throttle at 0 after the restart (engine: cleared while down)',
      'throttle %.2f kmh %.1f' % (r.at(21.5)['throttle'], r.at(21.5)['kmh']))
    walk_and_fire_after(c, r, 22, 'after s/s restart')


@sequence
def shutdown_s_ctrl_s(c):
    """s, then Ctrl+s (STARTUP_MECH) powers up: HUD and controls back"""
    k, h = controls_after(22)
    r = c.run(secs=27, keys=[(11, 's'), (14, 'ctrl+s')] + k, hold=h, shots=[(10.5, 'up'), (21.5, 'back')])
    c(r.at(11.2)['shut'] == 1, 'shut down after s')
    c(r.at(14.2)['shut'] == 0 and r.msg_time('Powering up') is not None, 'Ctrl+s powers up')
    c(r.at(21.5)['pow'] == 2, 'online again', 'pow %d' % r.at(21.5)['pow'])
    g_up, g_back = hud_green(r.shots['up']), hud_green(r.shots['back'])
    c(g_back > g_up * 0.8, 'HUD back after restart', 'green px %d vs %d' % (g_back, g_up))
    walk_and_fire_after(c, r, 22, 'after s/Ctrl+s restart')


@sequence
def ctrl_s_during_powerdown(c):
    """Ctrl+s 0.3 s after s (the power-down animation still running): powers up, everything back"""
    k, h = controls_after(20)
    r = c.run(secs=25, keys=[(11, 's'), (11.3, 'ctrl+s')] + k, hold=h, shots=[(10.5, 'up'), (19.5, 'back')])
    c(r.at(11.2)['shut'] == 1, 'shut down after s')
    c(r.at(11.5)['shut'] == 0, 'Ctrl+s during the animation powers up', 'shut %d' % r.at(11.5)['shut'])
    c(r.at(19.5)['pow'] == 2, 'online again', 'pow %d' % r.at(19.5)['pow'])
    g_up, g_back = hud_green(r.shots['up']), hud_green(r.shots['back'])
    c(g_back > g_up * 0.8, 'HUD back', 'green px %d vs %d' % (g_back, g_up))
    walk_and_fire_after(c, r, 20, 'after a quick restart')


@sequence
def s_toggle_rapid(c):
    """s pressed 4 times in 1 s (down, up, down, up): ends up online with HUD and controls"""
    k, h = controls_after(21)
    r = c.run(secs=26, keys=[(11, 's'), (11.3, 's'), (11.6, 's'), (11.9, 's')] + k, hold=h, shots=[(10.5, 'up'), (20.5, 'back')])
    c(r.at(12.1)['shut'] == 0, 'up after an even number of s', 'shut %d' % r.at(12.1)['shut'])
    c(r.at(20.5)['pow'] == 2, 'online again', 'pow %d' % r.at(20.5)['pow'])
    g_up, g_back = hud_green(r.shots['up']), hud_green(r.shots['back'])
    c(g_back > g_up * 0.8, 'HUD back', 'green px %d vs %d' % (g_back, g_up))
    walk_and_fire_after(c, r, 21, 'after rapid toggling')


@sequence
def s_during_startup(c):
    """s during the mission's own start-up (t=3): shuts down; s again powers up; then online with controls"""
    k, h = controls_after(16)
    r = c.run(secs=21, keys=[(3, 's'), (6, 's')] + k, hold=h, shots=[(15.5, 'back')])
    c(r.at(3.2)['shut'] == 1, 's during start-up shuts down', 'shut %d pow %d' % (r.at(3.2)['shut'], r.at(3.2)['pow']))
    c(r.at(6.2)['shut'] == 0, 's again powers up')
    c(r.at(15.5)['pow'] == 2, 'online', 'pow %d' % r.at(15.5)['pow'])
    c(hud_green(r.shots['back']) > 500, 'HUD drawn', 'green px %d' % hud_green(r.shots['back']))
    walk_and_fire_after(c, r, 16, 'after a start-up interrupted')


def heat_pulses(t0, t1):
    return pulses(t0, t1, 'space', 0.25, 0.08)


@sequence
def heat_shutdown_cycle(c):
    """group fire everything repeatedly: 'Heat level critical' -> 'Shutdown sequence initiated' -> auto shutdown ~6 s
    later -> auto restart after cooling (heat <= 65 + 724 ticks) -> online; controls back"""
    r = c.run(secs=95, keys=[(8.5, 'backslash')], hold=heat_pulses(9, 13) + [(91, 92, 'right'), (92.3, 92.45, 'space')])
    t_warn, t_seq, t_down = r.msg_time('Heat level critical'), r.msg_time('Shutdown sequence initiated'), r.msg_time('Shutting down')
    c(t_warn is not None, '"Heat level critical" message')
    c(t_seq is not None, '"Shutdown sequence initiated" message')
    c(t_down is not None, '"Shutting down" message (automatic)')
    if t_warn and t_seq:
        c(t_warn <= t_seq, 'warning before the sequence', '%d / %d' % (t_warn, t_seq))
    if t_seq and t_down:
        c(5000 < t_down - t_seq < 7000, 'auto shutdown 1086 ticks (5.97 s) after the sequence starts', '%d ms' % (t_down - t_seq))
    downs = [s for s in r.states if s['shut'] == 1]
    c(bool(downs), 'shut down by heat')
    c(not any(s['dead'] for s in r.states), 'not destroyed')
    if downs:
        t_restart = next((s['t'] for s in r.states if s['t'] > downs[0]['t'] and s['shut'] == 0), None)
        c(t_restart is not None, 'restarts by itself after cooling')
        if t_restart:
            c(r.at(t_restart)['heat'] <= 66, 'restart only at heat <= 65', 'heat %.1f' % r.at(t_restart)['heat'])
            c(r.at(t_restart + 9)['pow'] == 2, 'online after the restart', 'pow %d' % r.at(t_restart + 9)['pow'])
            c(r.at(t_restart)['pend'] == 0, 'sequence cleared')
    c(abs(r.at(92.2)['heading'] - r.at(90.9)['heading']) > 5, 'leg turn works after the heat restart')
    c(r.at(93)['fired'] > r.before(92.25)['fired'], 'trigger works after the heat restart')


@sequence
def heat_manual_shutdown_in_sequence(c):
    """s during a heat shutdown sequence, then Ctrl+s: refused while the sequence runs (engine 0x1001adf0), but the mech
    restarts by itself after cooling"""
    r = c.run(secs=80, keys=[(8.5, 'backslash'), (14.5, 's'), (15.5, 'ctrl+s')], hold=heat_pulses(9, 13))
    c(r.at(14.7)['shut'] == 1, 's shuts down during the sequence')
    c(r.at(15.7)['shut'] == 1, 'Ctrl+s refused while the sequence is pending', 'shut %d pend %d' % (r.at(15.7)['shut'], r.at(15.7)['pend']))
    c(r.last['shut'] == 0 and r.last['pend'] == 0, 'restarts by itself after cooling', 'shut %d heat %.1f' % (r.last['shut'], r.last['heat']))
    c(not any(s['dead'] for s in r.states), 'not destroyed')


@sequence
def override_keep_firing(c):
    """override the sequence and keep firing everything: past 100 heat the ammo cooks off and the mech is destroyed
    within a bounded time; the mission then ends (player lost)"""
    r = c.run(secs=130, fire=1, keys=[(10, 'o')])
    t_ovr = r.msg_time('overridden')
    c(t_ovr is not None, '"Shutdown sequence overridden" message')
    c(not any(s['shut'] for s in r.states), 'never shuts down once overridden')
    dead = next((s for s in r.states if s['dead']), None)
    c(dead is not None, 'destroyed by the overheat')
    if dead:
        c(dead['t'] < 10 + 90, 'destroyed within 90 s of the override', 't %.1f' % dead['t'])
    ov = r.tag('over')
    c(ov is not None, 'mission over after the death (program left)')
    if ov:
        c(ov['lost'] == 1 or ov['outcome'] == 3, 'result: player lost / failed', 'outcome %d lost %d' % (ov['outcome'], ov['lost']))
        if dead:
            c(ov['t'] - dead['t'] < 15, 'end sequence ~10 s', '%.1f s' % (ov['t'] - dead['t']))


@sequence
def override_then_cool(c):
    """override, stop firing: no shutdown; the override clears once cool; heat back near 0; still alive"""
    r = c.run(secs=75, keys=[(8.5, 'backslash'), (11.5, 'o')], hold=heat_pulses(9, 11.4))
    c(r.at(11.4)['pend'] == 1, 'sequence pending before the override', 'pend %d heat %.1f' % (r.at(11.4)['pend'], r.at(11.4)['heat']))
    c(r.at(11.7)['ovr'] == 1, 'override set')
    c(not any(s['shut'] for s in r.states), 'no shutdown after the override')
    c(r.last['ovr'] == 0 and r.last['pend'] == 0, 'override and sequence cleared once cool', 'ovr %d pend %d heat %.1f' % (r.last['ovr'], r.last['pend'], r.last['heat']))
    c(not r.last['dead'], 'alive')


@sequence
def override_without_sequence(c):
    """o with no shutdown sequence: nothing (no override flag, no message)"""
    r = c.run(secs=12, keys=[(10, 'o')])
    c(r.last['ovr'] == 0 and r.msg_time('overridden') is None, 'override ignored with no sequence', 'ovr %d' % r.last['ovr'])


@sequence
def jets_until_empty(c):
    """Summoner: hold J until the tank is empty: climbs, then no more lift (falls back with the key held), the tank
    refills once released"""
    r = c.run(secs=60, mech='summoner/smn00std', hold=[(UP, 30, 'j')])
    s0 = r.at(UP - 0.3)
    c(s0['jets'] > 0 and s0['fuel'] > 1000, 'Summoner has jets and fuel', 'jets %d fuel %.0f' % (s0['jets'], s0['fuel']))
    peak = max(s['y'] for s in r.span(UP, 30))
    c(peak - s0['y'] > 500, 'climbs with J held', 'peak %+.0f cm' % (peak - s0['y']))
    empty = next((s for s in r.span(UP, 30) if s['fuel'] <= 0), None)
    c(empty is not None, 'tank empties while held')
    if empty:
        land = r.at(min(empty['t'] + 8, 29.5))
        c(land['y'] - s0['y'] < 100, 'back on the ground with J still held (no flight on an empty tank)', 'height %+.0f cm' % (land['y'] - s0['y']))
        flying = [s for s in r.span(empty['t'] + 8, 30) if s['vy'] > 0.5]
        c(not flying, 'no climbing on an empty tank')
    c(r.last['fuel'] > r.at(30.5)['fuel'] + 100, 'refuels after release', 'fuel %.0f -> %.0f' % (r.at(30.5)['fuel'], r.last['fuel']))


@sequence
def jets_blocked_when_down(c):
    """J held while shut down and during the start-up: no lift, no fuel used"""
    r = c.run(secs=20, mech='summoner/smn00std', keys=[(10, 's')], hold=[(2, 5, 'j'), (11, 14, 'j')])
    c(max(s['y'] for s in r.span(2, 6)) - r.at(1)['y'] < 10, 'no jets during the start-up')
    c(max(s['y'] for s in r.span(11, 15)) - r.at(10)['y'] < 10, 'no jets while shut down')
    c(r.at(14)['fuel'] >= r.at(11)['fuel'], 'no fuel burnt while shut down', '%.0f -> %.0f' % (r.at(11)['fuel'], r.at(14)['fuel']))


@sequence
def leg_lost(c):
    """left leg shot off at full speed: immobile, slows to a stop and stays put; no jets moving it; still turns its torso"""
    r = c.run(secs=22, keys=[(UP, '0')], env={'MW2_TEST_PHIT': '12:8:11:80'})
    s = r.at(12.2)
    c(s['gone'] & 0x80 and s['immobile'] == 1, 'left leg gone, immobile', 'gone 0x%x immobile %d' % (s['gone'], s['immobile']))
    c(not s['dead'], 'one leg: not destroyed')
    c(r.at(16)['kmh'] < 2, 'slows to a stop', 'kmh %.1f' % r.at(16)['kmh'])
    a, b = r.at(17), r.at(21)
    c(abs(a['x'] - b['x']) + abs(a['z'] - b['z']) < 50, 'stays put with full throttle', 'moved %d cm' % (abs(a['x'] - b['x']) + abs(a['z'] - b['z'])))


@sequence
def leg_lost_turning(c):
    """a lost leg: the leg-turn keys do not walk it round (12.5 % creep) either"""
    r = c.run(secs=22, env={'MW2_TEST_PHIT': '10:7:11:80'}, hold=[(13, 20, 'right')])
    a, b = r.at(13), r.at(20)
    moved = abs(a['x'] - b['x']) + abs(a['z'] - b['z'])
    c(r.at(10.2)['immobile'] == 1, 'right leg gone: immobile')
    c(moved < 50, 'no creeping forward while turning on one leg', 'moved %d cm, heading %.1f -> %.1f' % (moved, a['heading'], b['heading']))
    c(b['kmh'] < 1, 'speed 0', 'kmh %.1f' % b['kmh'])


@sequence
def both_legs_lost(c):
    """both legs: destroyed, mission over"""
    r = c.run(secs=30, env={'MW2_TEST_PHIT': '10:8:11:80,11:7:11:80'})
    c(r.at(10.2)['immobile'] == 1 and not r.at(10.2)['dead'], 'first leg: immobile')
    c(r.at(11.2)['dead'] == 1, 'second leg: destroyed', 'dead %d gone 0x%x' % (r.at(11.2)['dead'], r.at(11.2)['gone']))
    c(r.tag('over') is not None, 'mission over')


def weapon_ids(s, loc_mask):
    return [i for i, w in enumerate(s['w']) if loc_mask & (1 << w[3])]


@sequence
def arm_lost(c):
    """right arm shot off: its weapons are gone (state -1) and never fire again; the others still fire"""
    r = c.run(secs=20, keys=[(UP, 'backslash')], env={'MW2_TEST_PHIT': '10:5:11:80'}, hold=pulses(12, 14, 'space', 0.5, 0.1))
    s = r.at(10.2)
    c(s['gone'] & (1 << 4), 'right arm gone', 'gone 0x%x' % s['gone'])
    lost = weapon_ids(s, 1 << 4)
    c(bool(lost) and all(s['w'][i][1] == -1 for i in lost), 'right-arm weapons destroyed', str([s['w'][i] for i in lost]))
    fired_lost = [i for i in lost for st in r.span(10.2, 20) if st['w'][i][1] != -1]
    c(not fired_lost, 'lost weapons never come back')
    c(r.at(14.5)['fired'] > r.before(11.9)['fired'], 'the other weapons still fire')


@sequence
def side_torso_lost(c):
    """right torso shot off: the right arm goes with it; weapons there gone; their ammunition gone; can't fire them"""
    r = c.run(secs=20, keys=[(UP, 'backslash')], env={'MW2_TEST_PHIT': '10:2:11:120'}, hold=pulses(12, 16, 'space', 0.5, 0.1))
    s0, s = r.at(9.5), r.at(10.2)
    c(s['gone'] & 0x02 and s['gone'] & 0x10, 'right torso and right arm gone', 'gone 0x%x' % s['gone'])
    c(not s['dead'], 'not destroyed (a side torso)')
    lost = weapon_ids(s, 0x12)
    c(bool(lost) and all(s['w'][i][1] == -1 for i in lost), 'weapons there destroyed', str([s['w'][i] for i in lost]))
    ammo_lost = [i for i in lost if s0['w'][i][2] > 0 and s0['w'][i][0] != 0]   # LRM-20 ammo (ids 10001-10099) is exempt (engine 0x1001680a)
    c(all(s['w'][i][2] <= 0 for i in ammo_lost), 'ammunition of the lost weapons gone', str([s['w'][i] for i in ammo_lost]))
    c(not [i for i in lost for st in r.span(10.2, 20) if st['w'][i][1] != -1], 'lost weapons never fire again')
    c(r.at(16.5)['fired'] > r.before(11.9)['fired'], 'the remaining weapons fire')


@sequence
def ammo_critical_explosion(c):
    """machine-gun hits into the right arm, then the right torso (the MG ammunition), from random states that give an
    ammo critical (MW2_TEST_RNG): 'Internal ammo explosion detected', the bin's rounds x damage into the structure
    destroys the location, the machine gun fed by it loses its rounds; a side torso / arm: not destroyed. The bin's
    explosion (effect 7, 0x100167b0 -> 0x10045c30) is a damaging type: area damage on every location (0x10046700)"""
    # the player's armour carries the loader's x 4 (0x10041410): 3 x the MEK armour taken off first (MG hits before the
    # breach draw no random numbers), so the 60 hits at 10 s meet the MEK's armour and the same random states as before
    for suffix, rng, loc, mask, pre in (('_arm', 12347, 5, 0x10, 3 * 24), ('_torso', 12354, 2, 0x12, 3 * 25)):
        r = c.run(suffix, secs=12, env={'MW2_TEST_RNG': '9.9:%d' % rng, 'MW2_TEST_PHIT': '9:%d:10:%d,10:%d:10:60' % (loc, pre, loc),
                                        'MW2_DAMAGE_LOG': '1'})
        t = r.msg_time('ammo explosion')
        c(t is not None, suffix[1:] + ': "Internal ammo explosion detected"')
        # 0x100167b0: explosion 7 at the location's node (0x1000fec0), a damaging type: area damage on every location
        # (0x10046700) when the node is within the unit's radius + the effect's (545 + 141 cm) of its feet - the right
        # torso's node (5.5 m up) is, the arm's (8.7 m up) is not
        area = set(int(l.split()[5]) for l in r.out.splitlines() if l.startswith('damage area player'))
        if suffix == '_torso':
            c(area == set(range(1, 9)), 'torso: the bin\'s explosion (effect 7) gives area damage on every location',
              '%s' % sorted(area))
        s0, s1 = r.at(9.5), r.last
        c(s1['gone'] & mask == mask, suffix[1:] + ': location destroyed', 'gone 0x%x' % s1['gone'])
        lost = sum(a[2] - max(0, b[2]) for a, b in zip(s0['w'], s1['w']) if a[0] == 10)
        c(lost > 0, suffix[1:] + ': the machine gun ammunition is gone', str([w for w in s1['w'] if w[0] == 10]))
        c(not s1['dead'], suffix[1:] + ': not destroyed')


@sequence
def chain_fire(c):
    """chain fire (default): one press fires only the selected weapon; the selection moves on after the release"""
    r = c.run(secs=14, hold=[(10, 10.1, 'space'), (12, 12.1, 'space')])
    a, b = r.before(9.95), r.at(10.6)
    c(b['fired'] - a['fired'] == 1, 'one weapon fired per press', 'volleys %d -> %d' % (a['fired'], b['fired']))
    c(r.at(12.6)['fired'] - b['fired'] == 1, 'the second press fires one more', 'volleys %d -> %d' % (b['fired'], r.at(12.6)['fired']))
    c(b['sel'] != a['sel'], 'selection advances on release', 'sel %d -> %d' % (a['sel'], b['sel']))


@sequence
def dos_weapon_selection_after_startup(c):
    """In the original the weapon selector begins responding once the reactor is online."""
    r = c.run(secs=9, dos_look=True,
              hold=[(5.0, 5.3, 'space'), (6.0, 6.15, 'enter'), (6.4, 6.55, 'enter'), (7.5, 7.65, 'enter')])
    initial = r.at(4.75)['sel']
    c(r.at(5.75)['sel'] == initial, 'releasing the trigger during power-up leaves the selection alone')
    c(r.at(7.25)['sel'] == initial, 'power-up ignores the first two selections')
    c(r.at(8)['sel'] == 1, 'selection advances once after power-up')


@sequence
def dos_trigger_stays_latched_through_restart(c):
    """The weapon controller waits for a release after powering up with the trigger held."""
    r = c.run(secs=23, throttle=0, dos_look=True,
              keys=[(10, 's'), (11, 's')], hold=[(9, 19, 'space'), (20, 20.5, 'space')])
    before, down, ready, pressed = (r.at(t) for t in (9.8, 10.6, 18.8, 20.8))
    c(before['fired'] > 0 and down['shut'] and ready['pow'] == 2, 'firing, shutdown and restart occur in order')
    c(ready['fired'] == down['fired'], 'holding the trigger through restart leaves the weapon latched')
    c(pressed['fired'] > ready['fired'], 'the next press fires after releasing the latch')


@sequence
def group_fire(c):
    """group fire (\\): one press fires every ready weapon once (non-repeating ones stay recycling while held)"""
    r = c.run(secs=14, keys=[(9.5, 'backslash')], hold=[(10, 12, 'space')])
    a, b = r.before(9.95), r.at(10.4)
    c(r.msg_time('Group fire') is not None, '"Group fire" message')
    fired = [i for i in range(len(a['w'])) if a['w'][i][1] == 1 and b['w'][i][1] != 1]
    c(len(fired) == len([w for w in a['w'] if w[1] == 1]), 'every ready weapon fires', 'fired %s of %s' % (fired, a['w']))
    # LRM (weapon 0, non-repeating): one volley per press however long held
    lrm = [i for i, w in enumerate(a['w']) if w[0] == 0]
    for i in lrm:
        c(a['w'][i][2] - r.at(12)['w'][i][2] == 20, 'LRM: one volley per press while held', 'ammo %d -> %d' % (a['w'][i][2], r.at(12)['w'][i][2]))


@sequence
def dos_group_dispatch_follows_weapon_panel(c):
    """Grouped DOS weapons release row by row, with the left mount first."""
    frames = ' '.join(map(str, range(168, 4341, 14)))
    run = c.run(secs=4340 / 182, twist=0, dos_look=True, mission='BLONSCN1', mech='maddog/mdg00std',
                keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 24, 'space')],
                env={'MW2_CLAN': '1', 'MW2_MUZZLE_TRACE': '1', 'MW2_TEST_FRAME_TICKS': frames,
                     'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none'})
    mounts = [(int(weapon), int(location)) for weapon, location in
              re.findall(r'^muzzle w (\d+) loc (\d+) .* tick 3990$', run.out, re.M)]
    expected = [(26, 5), (26, 4), (0, 3), (0, 1)]
    c(mounts == expected, 'the Mad Dog fires in DOS cockpit-panel order', str(mounts))


@sequence
def dos_group_selection_follows_weapon_panel(c):
    """Entering a group starts on its first eligible cockpit row."""
    run = c.run(secs=13, dos_look=True, mission='BLONSCN1', mech='maddog/mdg00std',
                keys=[(10, 'quote'), (11, 'quote')], hold=[(9, 9.3, 'kpdivide')],
                env={'MW2_CLAN': '1', 'MW2_GROUPS': '2:2,3', 'MW2_RENDER': '320x200'})
    selection = [(run.at(t)['curgrp'], run.at(t)['sel']) for t in (8.5, 9, 9.5, 10.5, 11.5)]
    c(selection == [(0, 1), (1, 3), (1, 2), (0, 1), (1, 3)],
      'the group starts at the left mount and advances on trigger release', str(selection))


@sequence
def dos_group_fire_requires_reactor_online(c):
    """The numbered fire keys leave the selected weapon alone until the reactor is online."""
    r = c.run(secs=13, dos_look=True, mission='BLONSCN1', mech='maddog/mdg00std',
              keys=[(10, 's')], hold=[(5, 5.2, 'kpdivide'), (9, 9.2, 'kpdivide'), (11, 11.2, 'numlock')],
              env={'MW2_CLAN': '1', 'MW2_GROUPS': '2:2,3'})
    initial, startup, online, down, offline = (r.at(t) for t in (4.5, 5.5, 9.5, 10.5, 11.5))
    c(startup['pow'] == 1 and startup['sel'] == initial['sel'] and startup['fired'] == 0,
      'the group key is ignored during startup')
    c(online['pow'] == 2 and online['curgrp'] == 1 and online['fired'] == 2, 'both pulse lasers fire once online')
    c(offline['shut'] and offline['sel'] == down['sel'] and offline['fired'] == down['fired'],
      'the group key is ignored after shutdown')


@sequence
def dos_fire_groups_share_trigger_latch(c):
    """The first held fire control has priority until every fire control is released."""
    r = c.run(secs=23, dos_look=True, mission='BLONSCN1', mech='maddog/mdg00std', keys=[(20, 'backslash')],
              hold=[(9, 9.2, 'numlock'), (9, 9.5, 'kpdivide'), (9.4, 9.8, 'space'), (13, 13.3, 'kpdivide'),
                    (17, 17.2, 'semicolon'), (17, 17.2, 'numlock'), (21, 21.2, 'semicolon'),
                    (22, 22.2, 'space'), (22, 22.2, 'numlock')],
              env={'MW2_CLAN': '1', 'MW2_GROUPS': '1:0,1;2:2,3;3:4,5'})
    samples = [(r.at(t)['curgrp'], r.at(t)['sel'], r.at(t)['fired']) for t in (9.1, 9.6, 10, 13.5)]
    c(samples == [(0, 1, 2), (0, 1, 2), (0, 0, 2), (1, 2, 4)],
      'the first group fires, the held inputs keep it latched, and release advances selection before the next press',
      str(samples))
    current = [(r.at(t)['curgrp'], r.at(t)['fired']) for t in (17.5, 21.5, 22.5)]
    c(current == [(1, 6), (1, 6), (1, 8)],
      'current-group fire takes priority, and group mode uses the main trigger for that control', str(current))


@sequence
def dos_fire_mode_toggle_requires_reactor_online(c):
    """The toggle is ignored offline and precedes the trigger when pressed together online."""
    r = c.run(secs=13, dos_look=True, mission='BLONSCN1', mech='maddog/mdg00std',
              keys=[(5, 'backslash'), (9, 'backslash'), (10, 's'), (11, 'backslash')],
              hold=[(9, 9.2, 'space')], env={'MW2_CLAN': '1', 'MW2_GROUPS': '1:0,1;2:2,3;3:4,5'})
    startup, online, shutdown = (r.at(t) for t in (5.5, 9.5, 11.5))
    c(startup['pow'] == 1 and startup['group'] == 0, 'startup leaves chain fire selected')
    c(online['pow'] == 2 and online['group'] == 1 and online['fired'] == 2,
      'the two lasers use the new group mode on the same press', str((online['group'], online['fired'])))
    c(shutdown['pow'] == 3 and shutdown['group'] == 1, 'shutdown leaves group fire selected')
    messages = re.findall(r'^MSGV now=\d+ voice=(18|19) .* \+80$', r.out, re.M)
    c(messages == ['19'], 'only the online toggle posts an acknowledgement', str(messages))


@sequence
def repeat_while_held(c):
    """the machine gun (repeating) keeps firing while the trigger is held; stops on release"""
    r = c.run(secs=16, keys=[(9.5, 'backslash')], hold=[(10, 13, 'space')])
    mg = [i for i, w in enumerate(r.at(9.9)['w']) if w[0] == 10]
    c(bool(mg), 'Timber Wolf has machine guns')
    for i in mg:
        a, b, e = r.before(9.95)['w'][i][2], r.at(13)['w'][i][2], r.at(15.5)['w'][i][2]
        c(a - b > 20, 'MG fires repeatedly while held', 'ammo %d -> %d' % (a, b))
        c(b - e <= 2, 'MG stops on release', 'ammo %d -> %d' % (b, e))


@sequence
def out_of_ammo(c):
    """the two LRM 20 alone in fire group 1 (the rest moved to group 2), fired with weapon_fire_group_1 (NumLock) until
    empty: ammo 0, the weapons dead (state -1) and they stay dead; the rest untouched"""
    r = c.run(secs=100, env={'MW2_GROUPS': '2:0,1,2,3,4,5,6,7'}, hold=pulses(UP, 95, 'numlock', 1.0, 0.1))
    lrm = [i for i, w in enumerate(r.at(UP)['w']) if w[0] == 0]
    c(len(lrm) == 2, 'two LRM 20')
    for i in lrm:
        e = r.last['w'][i]
        c(e[2] == 0 and e[1] == -1, 'LRM %d empty and dead' % i, str(e))
        t_dead = next((s['t'] for s in r.states if s['w'][i][1] == -1), None)
        if t_dead:
            c(all(s['w'][i][1] == -1 for s in r.span(t_dead, 100)), 'LRM %d stays dead' % i)
    others = [i for i, w in enumerate(r.at(UP)['w']) if w[0] != 0]
    c(all(r.last['w'][i][1] == 1 for i in others), 'the other weapons were not fired', str([r.last['w'][i] for i in others]))


@sequence
def missile_lock(c):
    """LRM selected (7 x Enter in the Timber Wolf's panel order, during the start-up), a Nova 160 m ahead on open
    ground, held still by a test hook: on target (0x8000), locked (0x80) ~2 s later; the locked volley damages it;
    selecting a non-guided weapon drops the lock. The hold matters: missiles home on the target object's position (its
    feet, 0x10045910) with a 1-2 cm/tick^2 turn and a 1 m proximity hit, so a mech that jumps or sidesteps on the launch
    warning (0x10020ac0) can make a volley pass under / beside it - as in the original. (The Firemoth, actor 1, stands
    behind a 16 m rise from this standoff: the volley flies into the hill.)"""
    cyc = [(2 + 0.4 * i, 2.1 + 0.4 * i, 'enter') for i in range(7)]
    r = c.run(secs=19, env={'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 16000, 'MW2_TEST_HOLD_ACTOR': '0'},
              hold=cyc + [(11, 11.1, 'space'), (17, 17.1, 'enter')])
    s = r.at(UP)
    c(s['w'][s['sel']][0] == 0, 'LRM selected', 'sel %d %s' % (s['sel'], s['w'][s['sel']] if 0 <= s['sel'] < len(s['w']) else ''))
    on = next((x['t'] for x in r.states if x['lock'] & 0x8000), None)
    lk = next((x['t'] for x in r.states if x['lock'] & 0x80), None)
    c(on is not None, 'on target (0x8000)')
    c(lk is not None, 'locked (0x80)')
    if on is not None and lk is not None:
        c(1.5 < lk - on < 2.6, 'lock ~2 s after acquiring (0x16a ticks)', '%.2f s' % (lk - on))
    c(r.at(10.9)['lock'] & 0x80, 'still locked when fired', 'lock 0x%x' % r.at(10.9)['lock'])
    h0, h1 = r.at(10.9)['tgt_health'], r.at(16.9)['tgt_health']
    c(h1 < h0 - 10, 'the locked LRM volley hits the target', 'health %d -> %d, range %.0f cm' % (h0, h1, r.at(10.9)['tgt_range']))
    c(r.at(17.4)['lock'] & 0xc0 == 0 or r.at(17.4)['w'][r.at(17.4)['sel']][0] == 0, 'lock dropped with a non-guided weapon',
      'lock 0x%x sel %d' % (r.at(17.4)['lock'], r.at(17.4)['sel']))


@sequence
def target_cycling(c):
    """t / r / e / Ctrl+t: next, previous, nearest, none; only live enemies"""
    r = c.run(secs=14, keys=[(UP, 't'), (UP + 0.5, 't'), (UP + 1.0, 'r'), (UP + 1.5, 'e'), (UP + 2.0, 'ctrl+t'), (UP + 2.5, 'r')])
    t1, t2, t3, t4, t5, t6 = (r.at(UP + 0.2 + 0.5 * i)['tgt'] for i in range(6))
    c(t1 >= 0, 't selects a target', str(t1))
    c(t2 >= 0 and t2 != t1, 't again: another one', '%d %d' % (t1, t2))
    c(t3 == t1, 'r: back to the previous', '%d %d %d' % (t1, t2, t3))
    c(t4 >= 0, 'e: nearest enemy', str(t4))
    c(t5 == -1, 'Ctrl+t: none', str(t5))
    c(t6 >= 0, 'r from none selects one', str(t6))


@sequence
def target_mech_killed(c):
    """a targeted mech destroyed: the target is dropped (or moves to another live one), the lock clears"""
    r = c.run(secs=14, env={'MW2_KILL_ACTOR': '0,10.5', 'MW2_TEST_TARGET': '0'})
    c(r.at(10)['tgt'] == 0, 'target 0 selected', str(r.at(10)['tgt']))
    s = r.at(11.5)
    c(s['tgt'] == -1 or (s['tgt'] >= 0 and s['tgt_dead'] == 0), 'dead target dropped', 'tgt %d dead %d' % (s['tgt'], s['tgt_dead']))


@sequence
def target_mech_killed_hud_off(c):
    """the same with the HUD hidden (F11): the target must still be dropped (the engine clears it in the sim)"""
    r = c.run(secs=16, env={'MW2_KILL_ACTOR': '0,10.5', 'MW2_TEST_TARGET': '0'}, keys=[(10, 'f11')])
    s = r.at(12)
    c(s['hud_off'] == 1, 'HUD hidden')
    c(s['tgt'] == -1 or s['tgt_dead'] == 0, 'dead target dropped with the HUD hidden', 'tgt %d dead %d' % (s['tgt'], s['tgt_dead']))


@sequence
def target_mech_killed_while_down(c):
    """target killed while the player is shut down: dropped (lock target not a wreck)"""
    r = c.run(secs=16, env={'MW2_KILL_ACTOR': '0,11', 'MW2_TEST_TARGET': '0'}, keys=[(10, 's')])
    s = r.at(12.5)
    c(s['tgt'] == -1 or s['tgt_dead'] == 0, 'dead target dropped while shut down', 'tgt %d dead %d' % (s['tgt'], s['tgt_dead']))


@sequence
def target_structure_destroyed(c):
    """standing 60 m from the chem plant's Coolant tank: q (TARGET_AT_RETICLE, 0x1001d870) targets what the aim ray last
    struck (0x10044810 -> DAT_1025a664): the pipe (structure 5) running across in front of the tanks; group-fire volleys
    destroy it; the target is dropped (engine 0x10046a90 clears DAT_1025a664). (Before 2026-10-12 the port took the
    structure nearest the aim within 5 degrees, the tank 4)"""
    r = c.run(secs=20, env={'MW2_START': '315212,244208', 'MW2_START_HEADING': 0}, keys=[(UP - 0.3, 'q'), (UP, 'q'), (UP + 0.3, 'backslash')],
              hold=pulses(10, 18, 'space', 1.0, 0.1))
    c(r.at(UP + 0.2)['thing'] == 5, 'q targets the structure the reticle is on', 'thing %d' % r.at(UP + 0.2)['thing'])
    d = next((s for s in r.states if s['t'] > UP + 0.5 and s['thing'] == -1), None)
    c(d is not None and d['bld_destroyed'] > 0, 'destroyed by gunfire')
    if d:
        prev = [s for s in r.states if s['t'] < d['t']][-1]
        c(prev['thing'] == 5 and d['bld_destroyed'] > prev['bld_destroyed'], 'target dropped as it is destroyed',
          'thing %d -> %d, destroyed %d -> %d' % (prev['thing'], d['thing'], prev['bld_destroyed'], d['bld_destroyed']))


@sequence
def target_structure_destroyed_hud_off(c):
    """the same with the HUD hidden (F11) when it goes: the target must still be dropped"""
    r = c.run(secs=14, env={'MW2_START': '315212,244208', 'MW2_START_HEADING': 0, 'MW2_TEST_BLD_KILL': '11:5'}, keys=[(UP - 0.3, 'q'), (UP, 'q'), (10, 'f11')])
    c(r.at(UP + 0.2)['thing'] == 5, 'q targets the structure ahead')
    c(r.at(12)['thing'] == -1, 'target dropped with the HUD hidden', 'thing %d hp %d' % (r.at(12)['thing'], r.at(12)['thing_hp']))


@sequence
def vision_modes(c):
    """w image enhancement on / off, l light amplification on / off, w then l switches"""
    r = c.run(secs=14, keys=[(UP, 'w'), (UP + 0.5, 'w'), (UP + 1, 'l'), (UP + 1.5, 'l'), (UP + 2, 'w'), (UP + 2.5, 'l'), (UP + 3, 'l')])
    v = [r.at(UP + 0.2 + 0.5 * i)['vision'] for i in range(7)]
    c(v == [2, 0, 1, 0, 2, 1, 0], 'vision mode sequence', str(v))


@sequence
def wreck_in_image_enhancement(c):
    """image enhancement on a mech 60 m ahead: blue before; destroyed -> its wreck in dark red (60,0,0), not blue"""
    r = c.run(secs=16, env={'MW2_KILL_ACTOR': '0,11', 'MW2_VISION': 2}, shots=[(10.5, 'alive'), (14, 'wreck')])
    box = (0.42, 0.45, 0.6, 0.7)   # where the mech stands, inside the cockpit frame
    blue = lambda r_, g, b: (b > 150) & (r_ < 80) & (g < 120)
    wreck = lambda r_, g, b: (r_ >= 40) & (r_ <= 90) & (g < 20) & (b < 20)
    b0, b1 = count_px(r.shots['alive'], blue, box), count_px(r.shots['wreck'], blue, box)
    w1 = count_px(r.shots['wreck'], wreck, box)
    c(b0 > 200, 'live mech drawn blue', 'blue px %d' % b0)
    c(b1 < b0 * 0.2, 'wreck no longer blue', 'blue px %d -> %d' % (b0, b1))
    c(w1 > 50, 'dark red (60,0,0) drawn where it stood', 'dark red px %d' % w1)


@sequence
def fkey_displays(c):
    """F2 radar modes, x zoom, F3 satellite, F4 target display, F5 damage, F7/F8/F9 viewports, F11 HUD: each toggles and
    comes back; the HUD looks as before afterwards"""
    seq = [('f2', 'radar_mode', [2, 0, 1]), ('x', 'radar_i', [1, 0, 3, 2]), ('f3', 'satmap', [1, 0]), ('f4', 'tgtdisp', [2, 0, 1]),
           ('f5', 'dmg_off', [1, 0]), ('f7', 'vport', [1, 0]), ('f8', 'vport', [2, 0]), ('f9', 'vport', [3, 0]), ('f11', 'hud_off', [1, 0])]
    keys, checks, t = [], [], UP + 1
    for key, field, vals in seq:
        for v in vals:
            keys.append((t, key))
            checks.append((t + 0.15, key, field, v))
            t += 0.4
    r = c.run(secs=t + 1.5, keys=keys + [(t - 0.1, 'f7'), (t + 0.3, 'f3')], shots=[(UP + 0.5, 'before'), (t - 0.2, 'after'), (t + 0.2, 'f7'), (t + 0.6, 'sat')])
    bad = []
    for tt, key, field, v in checks:
        got = r.at(tt)[field]
        if got != v:
            bad.append('%s@%.1f %s=%s want %s' % (key, tt, field, got, v))
    c(not bad, 'F-key toggles', '; '.join(bad))
    g0, g1 = hud_green(r.shots['before']), hud_green(r.shots['after'])
    c(abs(g1 - g0) < 0.15 * g0, 'HUD as before after toggling everything back', 'green px %d -> %d' % (g0, g1))
    g2, g3 = hud_green(r.shots['f7']), hud_green(r.shots['sat'])
    c(g2 > 0.5 * g0 and g3 > 0, 'HUD drawn with the rear view / satellite map open', 'green %d / %d' % (g2, g3))


@sequence
def esc_menu_pause(c):
    """Esc opens the MAIN MENU: the simulation pauses (time, position stand still, keys like s ignored); Esc closes it
    and the game resumes"""
    r = c.run(secs=18, keys=[(UP, '0'), (11, 'esc'), (12, 's'), (14, 'esc')], shots=[(13, 'menu'), (15.5, 'after')])
    a, b = r.at(11.3), r.before(13.8)
    c(a['menu'] >= 1, 'menu open')
    c(abs(b['now'] - a['now']) < 50, 'simulation paused', 'now %d -> %d' % (a['now'], b['now']))
    c(abs(b['x'] - a['x']) + abs(b['z'] - a['z']) < 5, 'player does not move while paused')
    c(b['shut'] == 0, 's ignored while the menu is open')
    s = r.at(14.3)
    c(s['menu'] == 0, 'Esc closes the menu')
    c(r.at(16)['now'] > s['now'] + 1000, 'time runs again')
    c(r.at(16)['kmh'] > 20, 'walking again (throttle kept)', 'kmh %.1f' % r.at(16)['kmh'])
    c(hud_green(r.shots['after']) > 500, 'HUD back after the menu')


@sequence
def escape_menu_with_hud_hidden(c):
    """Escape and Graphics remain visible after F11, including over the DOS satellite map."""
    for label, dos, satellite in (('cockpit', True, False), ('satellite', True, True), ('enhanced', False, False)):
        keys = [(9, 'f11'), (10.3, 'esc'), (11.2, '2'), (12, 'esc'), (12.7, 'esc')]
        if satellite:
            keys.insert(0, (8.5, 'f3'))
        r = c.run('_' + label, secs=13.6, throttle=0, dos_look=dos, size='640x480',
                  keys=keys, shots=[(10.8, 'main'), (11.6, 'graphics')], dump='/0.1')
        main, graphics, resumed = (r.at(t) for t in (10.8, 11.6, 13.2))
        c((main.get('menu'), graphics.get('menu'), resumed.get('menu')) == (1, 2, 0),
          label + ' opens both menus and returns to the mission')
        c(main.get('now') == graphics.get('now') < resumed.get('now') and
          all(s.get('hud_off') == 1 for s in (main, graphics, resumed)),
          label + ' pauses and resumes without restoring the instruments')
        for shot in ('main', 'graphics'):
            underline = count_px(r.shots[shot], lambda r, g, b: (r == 121) & (g == 97) & (b == 0),
                                 (175 / 640, 119 / 480, 330 / 640, 126 / 480))
            c(underline > 36, label + ' draws the ' + shot + ' menu title', str(underline))


@sequence
def pause_menu_preserves_combat_controls(c):
    """Fire, steering and cockpit glance inputs leave combat controls alone while the menu is open."""
    for dos in (False, True):
        mode = 'DOS' if dos else 'Enhanced'
        r = c.run('_dos' if dos else '_enhanced', secs=6, throttle=0, nostart=True, dos_look=dos, dump='/0.1',
                  keys=[(0.7, 'a'), (2, 'esc'), (4, 'esc')],
                  hold=[(1.2, 1.5, 'ctrl+right'), (2.3, 2.5, 'space'), (2.7, 3, 'right'),
                        (3.15, 3.45, 'kp7'), (4.75, 4.9, 'space'), (5.4, 5.8, 'right')])
        paused = r.at(2.2)
        c(paused['menu'] and paused['autopilot'] and abs(paused['cam_yaw'] - paused['heading']) > 10,
          mode + ' pause begins with autopilot on and the cockpit panned')
        for t, fields in ((2.6, ('now', 'sel', 'fired')), (3.1, ('autopilot',)), (3.5, ('cam_yaw',))):
            sample = r.at(t)
            actual = {field: sample[field] for field in fields}
            expected = {field: paused[field] for field in fields}
            c(sample['menu'] and actual == expected, mode + ' paused controls at %.1f s' % t,
              '%s, expected %s' % (actual, expected))
        resumed = r.at(4.6)
        c(not resumed['menu'] and resumed['autopilot'] and resumed['sel'] == paused['sel'] and not resumed['fired'],
          mode + ' resumes with the original controls and no queued shot')
        after_shot = r.at(5.15)
        c(after_shot['fired'] > 0 and after_shot['sel'] != resumed['sel'], mode + ' fire and weapon cycle resume')
        c(not r.at(5.85)['autopilot'], mode + ' steering cancels autopilot again')


@sequence
def autopilot_engage_disengage(c):
    """a engages the nav autopilot (turns toward the nav point at the pilot's throttle); a again disengages; a manual leg
    turn also disengages"""
    r = c.run(secs=24, keys=[(UP, '0'), (UP + 0.5, 'a'), (15, 'a'), (17, 'a')], hold=[(20, 21, 'left')])
    c(r.at(UP + 0.7)['autopilot'] == 1, 'engaged', str(r.at(UP + 0.7)['autopilot']))
    c(r.msg_time('Autopilot engaged') is not None, '"Autopilot engaged" message')
    c(r.at(15.2)['autopilot'] == 0, 'a disengages')
    c(r.at(17.2)['autopilot'] == 1, 'a engages again')
    c(r.at(20.3)['autopilot'] == 0, 'a leg turn disengages')
    c(r.at(14)['kmh'] > 20, 'walks under autopilot')


@sequence
def autopilot_then_shutdown(c):
    """autopilot on, s: no steering while shut down; after the restart the autopilot is off (start-up clears it)"""
    r = c.run(secs=28, keys=[(UP, '0'), (UP + 0.5, 'a'), (12, 's'), (14, 's')])
    h1, h2 = r.at(12.5)['heading'], r.at(13.8)['heading']
    c(abs(h1 - h2) < 0.5, 'no autopilot steering while shut down', '%.1f -> %.1f' % (h1, h2))
    c(r.at(26)['autopilot'] == 0, 'autopilot off after the restart')


@sequence
def player_death(c):
    """the player destroyed (centre torso): the end sequence runs ~10 s and the mission ends with a loss"""
    r = c.run(secs=30, env={'MW2_TEST_PHIT': '10:3:11:200'})
    d = next((s for s in r.states if s['dead']), None)
    c(d is not None, 'destroyed')
    ov = r.tag('over')
    c(ov is not None, 'mission over (program left by itself)')
    if ov and d:
        c(5 < ov['t'] - d['t'] < 15, 'end sequence ~10 s', '%.1f s' % (ov['t'] - d['t']))
        c(ov['lost'] == 1 or ov['outcome'] == 3, 'result: lost', 'outcome %d lost %d' % (ov['outcome'], ov['lost']))
    res = os.path.join(OUT, 'player_death', 'game', 'MW2MSN.CFG')
    c(os.path.exists(res), 'results file written')


@sequence
def maroon_flower_fails_if_player_destroys_limousine(c):
    """The protected limousine remains a primary objective when struck by the player."""
    for fire, label in ((0, 'intact'), (1, 'destroyed')):
        r = c.run('_' + label, secs=3, mission='MAROSCN1', dos_look=True, throttle=0, twist=0,
                  fire=fire, nostart=True, mech='warhawk/whk02std',
                  env={'MW2_START': '-24500,-44700', 'MW2_START_HEADING': '0',
                       'MW2_TEST_WATCH': '0.1:6', 'MW2_TEST_HOLD_ACTOR': '6'})
        state = (r.last.get('a_dead'), r.last.get('outcome'))
        c(state == (fire, 3 if fire else 0), f'{label} limousine has the expected mission result', str(state))


@sequence
def dead_player_controls(c):
    """keys after death do nothing harmful: s, Ctrl+s, o, j, fire, Esc during the end sequence"""
    r = c.run(secs=30, env={'MW2_TEST_PHIT': '10:3:11:200'}, keys=[(11, 's'), (11.5, 'ctrl+s'), (12, 'o'), (13, 'esc'), (13.5, 'a')],
              hold=[(12.5, 13, 'space'), (14, 15, 'j')])
    c(r.at(14)['menu'] == 0, 'Esc does nothing during the end phase', 'menu %d' % r.at(14)['menu'])
    c(r.at(15)['fired'] == r.at(12.2)['fired'], 'a dead mech does not fire', '%d -> %d' % (r.at(12.2)['fired'], r.at(15)['fired']))
    c(r.tag('over') is not None, 'mission over')


@sequence
def death_mission_failed(c):
    """the player destroyed (centre torso): the unresolved star fails at once - outcome 3, the table's failure line
    (YELLSCN1 gene001F) queued and played (DOS MW2.EXE 0x16e80, DOSBox: "Mission failed" 0.5 s after Ctrl+Alt+x); the
    camera leaves the cockpit for the spinning orbit (mode 1) with the HUD gone"""
    r = c.run(secs=19, env={'MW2_TEST_PHIT': '10:3:11:200', 'MW2_RADIO_TRACE': '1'})
    d = next((s for s in r.states if s['dead']), None)
    c(d is not None, 'destroyed')
    if not d:
        return
    a = r.at(d['t'] + 0.5)
    c(a['outcome'] == 3 and a['ending'] == 1, 'Mission failed at once', 'outcome %d ending %d' % (a['outcome'], a['ending']))
    c('radio gene001F' in r.out, 'the failure line queued (MTBL lose sound)')
    played = re.search(r'^RADIO now=(\d+) gene001F id=(\d+)', r.out, re.M)
    if played:   # the queue paces lines by the wall clock (a briefing line may still be playing when the run ends)
        c(int(played.group(2)) > 0, 'the failure line found in the archive', played.group(0))
    else:
        c.note('gene001F still queued behind another line at the end of the run')
    c(a['camode'] == 1, 'orbit camera after death', 'camode %d' % a['camode'])
    b = r.at(d['t'] + 3.0)
    ang = lambda s: math.atan2(s['cam_x'] - s['x'], s['cam_z'] - s['z'])
    turn = abs(math.degrees(ang(b) - ang(a))) % 360
    c(20 < min(turn, 360 - turn) < 180, 'the orbit turns by itself (0.25 deg a tick)', '%.0f deg in 2.5 s' % min(turn, 360 - turn))
    dist = math.hypot(b['cam_x'] - b['x'], b['cam_z'] - b['z'])
    c(800 < dist < 2500, 'orbit distance 3 x the radius', '%.0f cm' % dist)


@sequence
def override_death_mission_failed(c):
    """overheating to death after overriding (the user's report): the mission fails audibly"""
    r = c.run(secs=110, fire=1, keys=[(10, 'o')], env={'MW2_RADIO_TRACE': '1'})
    d = next((s for s in r.states if s['dead']), None)
    c(d is not None, 'destroyed by the overheat')
    if d:
        c(r.at(d['t'] + 0.5)['outcome'] == 3, 'Mission failed', 'outcome %d' % r.at(d['t'] + 0.5)['outcome'])
        c('radio gene001F' in r.out, 'the failure line queued')


@sequence
def aquiline_fire_protects_wreck_until_download(c):
    """An inspection opens the download, and the wreck must survive until it finishes."""
    for label, inspect, kill, outcome in (('uninspected', False, 2, 3),
                                         ('downloading', True, 16.3, 3),
                                         ('downloaded', True, 28.5, 0)):
        run = c.run('_' + label, secs=34, mission='AQUASCN1', dos_look=True, throttle=0,
                    twist=0, nostart=True, keys=[(2.1, 'i')] if inspect else [], files=voice_off_cfg(),
                    env={'MW2_START': '-71830,-62590', 'MW2_START_HEADING': '0', 'MW2_TEST_PASSIVE': '1',
                         'MW2_TEST_THING': '0.8:48', 'MW2_TEST_BLD_KILL': f'{kill}:48'})
        result = (run.last.get('bld_destroyed'), run.last.get('outcome'))
        c(result == (1, outcome), f'{label} wreckage has the original mission result', str(result))
        if inspect:
            c('INSPECT r=1 text=Hermione' in run.out, f'{label} run inspected the wreckage')
        if not outcome:
            c(re.search(r'table 0 node 8 destroy ok target aquaare2', run.out) is not None,
              'destruction counts after the download while the player is away from dustoff')


@sequence
def armor_veil_dos_dropship_nav_ownership(c):
    """Both DropShips accept GOTO to the other star's nav and stay at their starts."""
    frames = ' '.join(map(str, range(168, 1530, 14)))
    for actor, nav, start_z in ((10, 0x10012, -400000), (11, 0x10010, 400000)):
        replay = c.run('_' + str(actor), secs=8.1, mission='PUCESCN1', dos_look=True,
                       mech='maddog/mdg00std', size='320x200', throttle=0, twist=0, dump='/0.001',
                       env={'MW2_TEST_NODE_OK': '5.961538:12', 'MW2_WATCH_ACTOR': str(actor),
                            'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
        samples = [(s.get('w_st'), s.get('w_order'), s.get('w_x'), s.get('w_z'), s.get('w_thr'))
                   for s in replay.states if 6308 <= s.get('now', 0) <= 8000]
        expected = (8, nav, 0, start_z, 0.0)
        c(len(samples) >= 10 and all(sample == expected for sample in samples),
          f'DropShip {actor} holds position in its GOTO state', str(samples[:3]))


@sequence
def bronze_anvil_staff_identification_failure(c):
    """The Staff failure requires every convoy vehicle to die before identification."""
    convoy = (2, 4, 6, 10)
    for label, inspect, targets, outcome in (
        ('partial', False, convoy[:1], 0),
        ('unidentified', False, convoy, 3),
        ('identified', True, convoy, 0),
    ):
        end = 6550 if outcome else 2501
        frames = ' '.join(map(str, range(168, end, 14)))
        env = {'MW2_START': '23700,-1500', 'MW2_START_HEADING': '0', 'MW2_TEST_PASSIVE': '1',
               'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none',
               'MW2_TEST_BLD_KILL': ','.join(f'{2065 / 182:.6f}:{target}' for target in targets)}
        keys = []
        if inspect:
            env['MW2_TEST_THING'] = ','.join(f'{when}:{target}' for when, target in zip((8, 8.6, 9.2, 9.8), convoy))
            keys = [(when, 'i') for when in (8.3, 8.9, 9.5, 10.1)]
        run = c.run('_' + label, secs=(end - 9) / 182, mission='BRONSCN1', dos_look=True, nostart=True,
                    throttle=0, twist=0, mech='maddog/mdg00std', size='320x200', keys=keys, dump='/0.001', env=env,
                    files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))})
        result = (run.last.get('bld_destroyed'), run.last.get('outcome'))
        c(result == (len(targets), outcome), f'{label} Staff convoy has the DOS mission result', str(result))
        if outcome:
            first_failure = next((frame['now'] * 182 // 1000 for frame in run.states if frame['outcome'] == 3), None)
            c(first_failure == 2100, 'the Staff failure resolves on the destruction update', str(first_failure))
            expected = struct.pack('<4s4i', b'MW2M', 3, 0, 11, 3)
            for row in ((0, 1, -1, -1, 1, b'Identify and Destroy            '),
                        (0, 1, 0, -1, 1, b'Identify and Destroy            '),
                        (0, 2, -1, -1, 0, b'Destroy all Defending Units')):
                expected += struct.pack('<5i32s', *row)
            with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as report:
                c(report.read() == expected.ljust(2516, b'\0'), 'the Staff failure debrief matches DOS byte for byte')
        if inspect:
            c(run.out.count('INSPECT r=1 text=Staff') == len(convoy), 'Inspect identifies each Staff vehicle')
            c('table 0 node 34 force-ok ok' in run.out, 'destroying the identified convoy completes the Staff objective')


@sequence
def cadet_training_premature_targets(c):
    """Lesson three guards moving and gauntlet targets before their orders."""
    rows = (b'Destroy the Stationary Targets', b'Destroy the Moving Targets', b'Run the GAUNTLET')
    entries = b''.join(struct.pack('<5i32s', 0, 1, -1, -1, 0, name) for name in rows)
    # DOS writes the same entries on manual abort with a zero published count.
    aborted = (struct.pack('<4s4i', b'MW2M', 3, 0, -1, 0) + entries).ljust(2516, b'\0')
    failed = (struct.pack('<4s4i', b'MW2M', 3, 0, 11, len(rows)) + entries).ljust(2516, b'\0')
    frames = ' '.join(map(str, range(168, 3100, 14)))
    for mission in ('TNJ3SCN1', 'TNW3SCN1'):
        for label, targets, guard in (('stationary', range(10), None),
                                      ('moving', (10,), 21), ('gauntlet', (20,), 23)):
            run = c.run(f'_{mission}_{label}', secs=17, mission=mission, dos_look=True,
                        mech='maddog/mdg01trn', throttle=0, twist=0, keys=[(2860 / 182, 'ctrl+q')],
                        dump='/0.001', env={'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none',
                                           'MW2_TEST_BLD_KILL': ','.join(f'{2065 / 182:.6f}:{i}' for i in targets)},
                        files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))})
            prefix = f'{mission} {label}'
            c(run.last.get('bld_destroyed') == len(targets), prefix + ' destroys the intended number of targets')
            first_failure = next((s['now'] * 182 // 1000 for s in run.states if s['outcome'] == 3), None)
            c(first_failure == (2100 if guard else None), prefix + ' matches the DOS failure timing', str(first_failure))
            if guard:
                c(f'table 0 node {guard} protect FAILED' in run.out, prefix + ' fails its own protection order')
            with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as report:
                c(report.read() == (failed if guard else aborted), prefix + ' debrief matches the DOS report')


@sequence
def aquiline_wreck_wolf_decals(c):
    """Both of the intact Hermione's insignia appear on the slanted hull."""
    import numpy as np
    from PIL import Image
    for side, z, heading, box in (('north', -45100, 180, (445, 460, 551, 524)),
                                  ('south', -64100, 0, (520, 529, 594, 579))):
        r = c.run('_' + side, secs=1.5, mission='AQUASCN1', nostart=True, dos_look=True,
                  mech='maddog/mdg00std', size='1024x768', shots=[(.7, 'wreck')],
                  env={'MW2_START': '-72376,%d,3650' % z, 'MW2_START_HEADING': str(heading)})
        with Image.open(r.shots['wreck']) as frame:
            rgb = np.asarray(frame.crop(box))
        emblem = ((rgb == (93, 48, 48)).all(2)).sum()
        c(emblem > 500, side + ' side displays the Wolf insignia', '%d insignia pixels' % emblem)


@sequence
def aquiline_wreck_light_and_debris(c):
    """The Hermione's colour-task light loads and its five WTB fragments fly separately."""
    looks = [('dos', {'dos_look': True}), ('enhanced', {}),
             ('3dfx', {'look3dfx': True}), ('ati', {'lookati': True})]
    tdir = titanium_dir()
    if tdir:
        looks.append(('titanium', {}))
    for look, options in looks:
        env = {'MW2_START': '-71830,-62590,0', 'MW2_START_HEADING': '0', 'MW2_DEBRIS_TRACE': '1',
               'MW2_TEST_BLD_KILL': '1:48', 'MW2_DEBUG_PARTPOS': 'S_1DUMMY'}
        if look == 'dos':
            env['MW2_DEBRIS_TRACE'] = '2'
        if look == 'titanium':
            env.update(MW2_CONFIG=titanium_cfg(c.name + '_titanium', tdir),
                       MW2_TEXTURES='titanium', MW2_SKYGND=os.path.join(tdir, 'SKYGND.PAR'))
        r = c.run('_' + look, secs=3, mission='AQUASCN1', nostart=True, env=env, **options)
        if look == 'dos':
            c('partpos AQUAARE2 S_1DUMMY' in r.out and re.search(r'S_1DUMMY .* hidden 1 moving 1', r.out),
              'the animated light loads and is hidden when the wreck is destroyed')
            c(re.search(r'^debris 1\.0s: 0 pieces \(0 world\)', r.out, re.M),
              'wreck fragments appear only after destruction')
            flight = {}
            for piece, x, y, z, ground in re.findall(
                    r'^  piece (\d+) kind 3 at (-?\d+) (\d+) (-?\d+) .* moving 1 ground (\d+)', r.out, re.M):
                flight.setdefault(piece, []).append(tuple(map(int, (x, y, z, ground))))
            c(any(math.hypot(x1 - x0, z1 - z0) > 1000 and y1 > y0 and ground1 > ground0
                  for samples in flight.values() for (x0, y0, z0, ground0), (x1, y1, z1, ground1) in zip(samples, samples[1:])),
              'a world fragment travels upward and over rising terrain', str(flight))
        c(re.search(r'debris [\d.]+s: 9 pieces \(5 world\), \d+ hidden world parts, 1 destroyed', r.out),
          look + ': the wreck throws five named fragments and four small chunks')


@sequence
def distant_navigation_beacons(c):
    """At 1920x1080 the animation's bright phase remains legible at 200 m and 600 m."""
    cases = (
        ('AQUASCN1', '-76106,-32190,2330', 180, (0.48, 0.40, 0.52, 0.45)),
        ('CYANSCN1', '-84795,130810,4352', 0, (0.48, 0.46, 0.52, 0.49)),
    )
    for scene, start, heading, crop in cases:
        r = c.run('_' + scene, secs=1, mission=scene, nostart=True, dos_look=True, mech='maddog/mdg00std',
                  size='1920x1080', shots=[(0.75, 'beacon')], env={'MW2_START': start, 'MW2_START_HEADING': heading})
        pixels = count_px(r.shots['beacon'], lambda red, green, blue: (red > 200) & (green < 50) & (blue < 50), crop)
        c(6 <= pixels <= 28, scene + ' beacon stays small and visible at range', '%d bright red pixels' % pixels)


@sequence
def eject_mission_failed(c):
    """ejecting (state 5): the star fails when the end flag is set, 0x38e ticks on (DOS 0x16e80)"""
    r = c.run(secs=22, keys=[(10, 'ctrl+alt+e')], env={'MW2_RADIO_TRACE': '1'})
    e = next((s for s in r.states if s['ejected'] == 1), None)
    c(e is not None, 'ejected')
    if e:
        c(r.at(e['t'] + 1)['outcome'] == 0, 'no result while the ejection camera runs', 'outcome %d' % r.at(e['t'] + 1)['outcome'])
        c(r.at(e['t'] + 6.5)['outcome'] == 3, 'Mission failed once the end flag is set', 'outcome %d' % r.at(e['t'] + 6.5)['outcome'])


@sequence
def wreck_debris(c):
    """a mech's death sequence (0x1001be40, once a frame): a few explosions a second, each type-3 explosion and each
    0x10b throwing four chunks, never more than the 32 chunk objects; chunks fall and come to rest"""
    r = c.run(secs=20, env={'MW2_KILL_ACTOR': '0,6', 'MW2_DEBRIS_TRACE': '2', 'MW2_FX_TRACE': '1'})
    ex = [float(m.group(1)) for m in re.finditer(r'^fx (\d+\.\d)s type 3 at', r.out, re.M)]
    seq = [t for t in ex if 6 <= t <= 16.5]
    c(8 <= len(seq) <= 80, 'type-3 explosions in the 10 s sequence: per frame, not per tick', '%d' % len(seq))
    # chunks (kinds 0 / 1) per trace; the blown-off parts (kind 2: a wreck's locations shot off by the area damage,
    # 0x10046700 on state 4) have their own pool (0x10015230, 128 bodies)
    counts = [blk.count(' kind 0 ') + blk.count(' kind 1 ') for blk in re.findall(r'^debris [\d.]+s: \d+ pieces.*$((?:\n  piece.*)*)', r.out, re.M)]
    c(counts and max(counts) > 4, 'chunks thrown', 'max %d' % (max(counts) if counts else -1))
    c(counts and max(counts) <= 32, 'at most 32 chunks', 'max %d' % (max(counts) if counts else -1))
    late = re.findall(r'^debris 1[89]\.\ds: .*$((?:\n  piece.*)*)', r.out, re.M)
    moving = sum(l.count('moving 1') for l in late)
    total = sum(l.count('piece') for l in late)
    c(total == 0 or moving < total, 'chunks come to rest', '%d of %d moving' % (moving, total))


@sequence
def death_red_flash(c):
    """the red palette flash at death (0x1001bd80 -> 0x1002ad50(0x11, 0x16a, 1)): a fade in over 181 ticks, back over
    181 (the 3D editions); and the death camera's servos (0x1002db70): the view glides out of the cockpit eye"""
    r = c.run(secs=16, keys=[(8, 'ctrl+alt+x')], dump='/0.1')
    m = re.findall(r'^FLASH now=(\d+) dur=(\d+) in=(\d+) back=(\d+)', r.out, re.M)
    c(len(m) == 1, 'one flash, at death', '%d' % len(m))
    if m:
        c(m[0][1:] == ('362', '181', '181'), 'death flash 0x16a: in / back 181 ticks', ' '.join(m[0][1:]))
    d = next((s for s in r.states if s['dead']), None)
    c(d is not None, 'destroyed')
    if not d:
        return
    dist = lambda s: math.hypot(s['cam_x'] - s['x'], s['cam_z'] - s['z'])
    a, b = r.at(d['t'] + 0.15), r.at(d['t'] + 3.0)
    c(dist(a) < 700, 'the camera starts at the eye', '%.0f cm at +0.15 s' % dist(a))
    c(1200 < dist(b) < 2200, 'then 3 x the radius out', '%.0f cm at +3 s' % dist(b))


@sequence
def damage_red_flash(c):
    """the damage flash (DAT_1024cce0): more than 2 points into the breached centre torso / head; n = 3 x the flashes so
    far, 0x16a x n / 15 (0x1001bda0): 72, 144, 217, 289 ticks, then a full 0x16a"""
    # the player's armour back to the MEK's points (without the loader's x 4) so 40 hits breach the centre torso
    r = c.run(secs=12, env={'MW2_TEST_PARMOR': '3:0.25', 'MW2_TEST_PHIT': '4:3:4:40,5:3:4:1,6:3:4:1,7:3:4:1,8:3:4:1,9:3:4:1,10:3:4:1,11:3:4:1'}, nostart=True)   # hits from 4 s: no damage before the first start-up (DAT_1024c570) otherwise
    durs = [int(x) for x in re.findall(r'^FLASH now=\d+ dur=(\d+)', r.out, re.M)]
    c(len(durs) >= 4, 'flashes on the breached torso', '%s' % durs)
    # the 4th hit kills: its flash is never taken (the cockpit update 0x1001e340 -> 0x1001e6c0 runs only outside
    # controller states 4 / 5) - the death's own 0x16a fade follows the third
    c(durs[:4] == [72, 144, 217, 362], 'durations grow with the count; none for the killing hit, then the death fade', '%s' % durs[:4])


@sequence
def enemy_blown_apart(c):
    """a mech killed through its centre torso: the hips carry everything, so every part flies off (0x10016640 ->
    0x1000ff70 -> 0x10015530); the parts fall and are gone after 0xe24 ticks; DOSBox: nothing is left standing"""
    r = c.run(secs=27, env={'MW2_KILL_ACTOR': '0', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_AHIT': '4:0:3:11:40',
                            'MW2_DEBRIS_TRACE': '2'}, nostart=True)   # the hit at 4 s: no damage before the first start-up otherwise (DAT_1024c570)
    def parts(t):
        m = re.search(r'^debris %s\.\ds: .*$((?:\n  piece.*)*)' % t, r.out, re.M)
        return m.group(1).count('kind 2') if m else -1
    c(parts(6) >= 15, 'the parts fly', '%d at 6 s' % parts(6))
    c(parts(26) == 0, 'gone 20 s later', '%d at 26 s' % parts(26))
    s = r.at(10)
    c(s['enemies_dead'] >= 1, 'destroyed')


@sequence
def aim_converges_on_reticle(c):
    """the player's shots converge on the reticle's line (0x10044950: the aim ray from the eye object, the camera's):
    a mech centred in the reticle at 100 m and at 300 m is hit within 30 cm of the reticle point - missiles (table type 3 /
    4) aside: they leave rand(200) - 100 cm off the mount (0x10044ac0) and fly parallel to their aim"""
    for d in (10000, 30000):
        r = c.run('_%d' % d, secs=12, fire=1, env={'MW2_TEST_AIM': '0,%d,0' % d, 'MW2_AIM_TRACE': '1',
                                                 'MW2_TEST_IMMOBILE': '0:0', 'MW2_TEST_PASSIVE': '1', 'MW2_DEBUG_INVULN': '1'})
        hits = [(float(m.group(1)), float(m.group(2))) for m in re.finditer(r'^AIMHIT now=\d+ unit range=(-?\d+) off_deg=[\d.]+ miss_cm=(\d+).* w=(\d+)$', r.out, re.M)
                if not (0 <= int(m.group(3)) <= 9 or int(m.group(3)) == 28)]
        c(len(hits) >= 3, '%d m: the mech hit' % (d // 100), '%d hits' % len(hits))
        if hits:
            worst = max(h[1] for h in hits[:12])
            c(worst <= 30, '%d m: hits on the reticle point' % (d // 100), 'worst miss %.0f cm' % worst)


@sequence
def throttle_response(c):
    """the engine's throttle -> speed chain (msim_drive_step: servos +0x44 / +0x24, velocity 1/45 per tick) against DOSBox
    YELLSCN1 (Timber Wolf, readout = 1.5 x the true speed; top 90 kph readout): FULL from rest 64 kph at 0.71 s, 88 at
    1.36 s (T 36.2 before the first 0x10 key); STOP from full: 70 % at 0.51 s, 23 % at 1.1 s; a second start is slower
    (T 90.5): 42 kph at 0.73 s. The stop is pressed at 11 s, on level ground: at 9.8-10.5 s the Timber Wolf runs off a
    crest and is airborne for 0.7 s, when the velocity is held (0x10019310: no walking approach in the air)"""
    r = c.run(secs=20, keys=[(5, '0'), (11, '1'), (16, '0')], dump='/0.1', nostart=True)
    k = lambda t: r.at(t)['kmh'] * 1.5
    c(abs(k(5.7) - 64) < 6, 'first start: 64 kph at 0.7 s', '%.1f' % k(5.7))
    c(abs(k(6.4) - 88) < 4, 'first start: 88 kph at 1.4 s', '%.1f' % k(6.4))
    full = k(10.9)
    c(abs(k(11.5) / full - 0.70) < 0.08 and abs(k(12.1) / full - 0.23) < 0.08, 'stop: 70 % at 0.5 s, 23 % at 1.1 s',
      '%.2f %.2f' % (k(11.5) / full, k(12.1) / full))
    c(abs(k(16.7) - 42) < 6, 'second start (T 90.5): 42 kph at 0.7 s', '%.1f' % k(16.7))


@sequence
def throttle_keys(c):
    """throttle presets, reverse, = / - ramp. REVERSE_DIRECTION (` / BSP, action 0x3f) toggles a flag (input +0x2f) the
    setting keeps: after a stop (1) = ramps it up still backwards; ` again goes forward (the throttle control spans
    0..1024 - no reverse below 0)"""
    r = c.run(secs=25, keys=[(UP, '5'), (12, '0'), (15, 'backquote'), (18, '1'), (21, 'backquote')],
              hold=[(19, 20, 'equal'), (22, 23, 'equal'), (23.5, 24.5, 'minus')])
    c(abs(r.at(11.5)['throttle'] - 4 / 9) < 0.01, 'preset 5 = 4/9', '%.2f' % r.at(11.5)['throttle'])
    c(abs(r.at(14.5)['throttle'] - 1017 / 1024) < 0.006, 'preset 0 = full (DOS 0x4684c: 9 x 113 / 1024)', '%.4f' % r.at(14.5)['throttle'])
    c(abs(r.at(17.5)['throttle'] + 1017 / 1024) < 0.006 and r.at(17.5)['kmh'] < 0, 'reverse', 'throttle %.2f kmh %.1f' % (r.at(17.5)['throttle'], r.at(17.5)['kmh']))
    c(r.at(18.5)['throttle'] == 0, 'preset 1 = stop')
    c(r.at(20.5)['throttle'] < -0.3, '= ramps it up, still in reverse', '%.2f' % r.at(20.5)['throttle'])
    c(r.at(23.2)['throttle'] > 0.3, 'reversed again: = forward', '%.2f' % r.at(23.2)['throttle'])
    c(r.at(24.9)['throttle'] == 0, '- stops at 0 (the control spans 0..1024)', '%.2f' % r.at(24.9)['throttle'])


@sequence
def dos_reverse_waits_for_the_queued_gait(c):
    """The Firemoth finishes its current stride before using the new reverse request."""
    end = 4214
    run = c.run(secs=end / 182 + 0.01, twist=0, mission='TNJ1SCN1', dos_look=True,
                mech='firemoth/frm00trn', size='320x200', dump='/0.001',
                keys=[(1589 / 182, '9'), (3773 / 182, 'backspace')],
                hold=[(1995 / 182, 2289 / 182, 'left'), (2499 / 182, 3059 / 182, 'j'),
                      (3213 / 182, 3367 / 182, 'right'), (3997 / 182, end / 182, 'j')],
                env={'MW2_CLAN': '1', 'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none',
                     'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, end + 1, 14)))})
    expected = {4018: (8830, 30030), 4074: (8658, 30822),
                4130: (8486, 31614), 4200: (8279, 32572)}
    states = {round(s['now'] * 182 / 1000): (s['x'], s['z']) for s in run.states}
    actual = {tick: states.get(tick) for tick in expected}
    c(actual == expected, 'the Firemoth starts the reverse gait on the original update', str(actual))


LRM_SELECT = [(2 + 0.4 * i, 2.1 + 0.4 * i, 'enter') for i in range(7)]   # Timber Wolf panel order: the 8th is an LRM 20


@sequence
def volley_paused_by_shutdown(c):
    """an LRM 20 volley (20 missiles over 1.2 s) interrupted by s: no missiles leave while shut down nor during the
    start-up after Ctrl+s (engine 0x100437a0 runs only in state 2, up); once up the volley finishes, once"""
    r = c.run(secs=24, hold=LRM_SELECT + [(10, 10.1, 'space')], keys=[(10.45, 's'), (13, 'ctrl+s')])
    sel = r.at(UP)['sel']
    c(r.at(UP)['w'][sel][0] == 0, 'LRM selected')
    a0 = r.before(9.95)['w'][sel][2]
    a1 = r.at(10.6)['w'][sel][2]
    c(a0 > a1 > a0 - 20, 'volley interrupted part-way', 'ammo %d -> %d' % (a0, a1))
    c(r.before(12.95)['w'][sel][2] == a1, 'no missiles while shut down', 'ammo %d -> %d' % (a1, r.before(12.95)['w'][sel][2]))
    starting = [x for x in r.span(13, 24) if x['pow'] == 1]
    if starting:
        c(starting[-1]['w'][sel][2] == a1, 'no missiles during the start-up (state 1)',
          'ammo %d -> %d by t=%.1f, online at %.1f' % (a1, starting[-1]['w'][sel][2], starting[-1]['t'], starting[-1]['t'] + 0.25))
    c(r.last['w'][sel][2] == a0 - 20, 'the volley completes once', 'ammo %d -> %d' % (a0, r.last['w'][sel][2]))


@sequence
def dos_shutdown_cancels_queued_volley(c):
    """DOS clears queued shots when powering down (0x28159 and 0x52020)."""
    select = [(9.2 + i * 0.4, 9.3 + i * 0.4, 'enter') for i in range(7)]
    r = c.run(secs=25, dos_look=True, dump='/0.05', hold=select + [(12.2, 12.35, 'space')],
              keys=[(12.65, 's'), (15, 'ctrl+s')])
    selected = r.at(12)['sel']
    before = r.at(12)['w'][selected][2]
    stopped = r.at(12.9)['w'][selected][2]
    c(r.at(12)['w'][selected][0] == 0, 'LRM 20 selected')
    c(before > stopped > before - 20, 'power-down interrupts the volley', f'ammo {before} to {stopped}')
    c(r.last['pow'] == 2, 'reactor comes back online')
    c(r.last['w'][selected][2] == stopped, 'restart leaves the interrupted volley cancelled')


@sequence
def override_then_manual_restart(c):
    """heat sequence, o (override), s, Ctrl+s: with the override (flag 8) the start-up is allowed (0x1001adf0)"""
    r = c.run(secs=30, keys=[(8.5, 'backslash'), (11.6, 'o'), (12.5, 's'), (13.5, 'ctrl+s')], hold=heat_pulses(9, 11.4))
    c(r.at(11.8)['ovr'] == 1, 'overridden', 'ovr %d pend %d heat %.1f' % (r.at(11.8)['ovr'], r.at(11.8)['pend'], r.at(11.8)['heat']))
    c(r.at(12.7)['shut'] == 1, 's shuts down')
    c(r.at(13.7)['shut'] == 0, 'Ctrl+s powers up (override set)', 'shut %d' % r.at(13.7)['shut'])
    c(r.at(23)['pow'] == 2, 'online', 'pow %d' % r.at(23)['pow'])


@sequence
def menu_pauses_shutdown_sequence(c):
    """the MAIN MENU open for 10 s during a heat shutdown sequence: the sequence's 1086 ticks count sim time only - the
    shutdown comes ~6 s of game time after it started, not while the menu is open"""
    r = c.run(secs=34, keys=[(8.5, 'backslash'), (11.6, 'esc'), (21.6, 'esc')], hold=heat_pulses(9, 11.4))
    t_seq = r.msg_time('Shutdown sequence initiated')
    c(t_seq is not None, 'sequence started before the menu')
    c(not any(s['shut'] for s in r.span(11.7, 21.5)), 'no shutdown while the menu is open')
    d = next((s for s in r.states if s['shut']), None)
    c(d is not None, 'shuts down after the menu closes')
    if d and t_seq:
        c(5000 < d['now'] - t_seq < 7000, 'after 1086 ticks of game time', '%d ms' % (d['now'] - t_seq))


@sequence
def jets_shutdown_midair(c):
    """Summoner jetting, s high up with J still held: no more thrust (it only decelerates and falls, no fuel burnt), it
    lands; Ctrl+s; after the start-up the jets work again"""
    r = c.run(secs=40, mech='summoner/smn00std', keys=[(12, 's'), (24, 'ctrl+s')], hold=[(UP, 20, 'j'), (34, 36, 'j')])
    y0 = r.at(UP - 0.2)['y']
    c(r.at(12)['y'] - y0 > 300, 'airborne when shut down', 'height %+.0f' % (r.at(12)['y'] - y0))
    down = [x for x in r.span(12.3, 20) if x['y'] - y0 > 100]   # airborne
    c(all(b['vy'] <= a['vy'] + 0.01 for a, b in zip(down, down[1:])), 'no thrust while shut down (vy only falls)')
    c(all(b['fuel'] >= a['fuel'] for a, b in zip(down, down[1:])), 'no fuel burnt while shut down')
    land = next((x for x in r.span(12.3, 24) if x['y'] - y0 < 50), None)
    c(land is not None, 'lands while shut down')
    c(not r.at(24)['dead'], 'survives the fall')
    c(max(x['y'] for x in r.span(34, 37)) - r.at(33.8)['y'] > 200, 'jets work after the restart')


@sequence
def hud_off_across_restart(c):
    """F11 hides the HUD, s / s restart, F11 again: the HUD comes back complete"""
    r = c.run(secs=22, keys=[(10, 'f11'), (11, 's'), (12, 's'), (21, 'f11')], shots=[(9.5, 'before'), (20.5, 'off'), (21.6, 'after')])
    g0, g1, g2 = hud_green(r.shots['before']), hud_green(r.shots['off']), hud_green(r.shots['after'])
    c(g1 < 0.1 * g0, 'HUD hidden', 'green %d / %d' % (g1, g0))
    c(g2 > 0.8 * g0, 'HUD back after F11', 'green %d / %d' % (g2, g0))


@sequence
def jettison_ammo(c):
    """k with an LRM 20 selected: its ammunition is dumped (0, weapon dead, 'Ammo for current weapon jettisoned.');
    firing it does nothing; k on a laser: nothing"""
    r = c.run(secs=14, hold=LRM_SELECT + [(11, 11.1, 'space')], keys=[(10, 'k')])
    sel = r.at(UP)['sel']
    w = r.at(10.3)['w'][sel]
    c(w[0] == 0 and w[2] == 0 and w[1] == -1, 'LRM ammunition jettisoned', str(w))
    c(r.msg_time('jettisoned') is not None, 'message')
    c(r.at(12)['fired'] == r.before(10.95)['fired'], 'a jettisoned weapon does not fire')


@sequence
def dos_jettison_ammo(c):
    """DOS dumps only the selected launcher and plays both acknowledgement cues."""
    select_lrm = [(t0 + 6, t1 + 6, key) for t0, t1, key in LRM_SELECT]
    r = c.run(secs=14, dos_look=True, hold=select_lrm, keys=[(11, 'k'), (12, 'k')],
              env={'MW2_SFX_LOG': 1})
    before, after = r.at(10.7), r.at(11.3)
    selected = before['sel']
    c(before['w'][selected][:3] == (0, 1, 120), 'an LRM 20 with ammunition is selected', str(before['w'][selected]))
    c(after['w'][selected][:3] == (0, -1, 0), 'the selected LRM is spent after the dump', str(after['w'][selected]))
    c(before['w'][:selected] + before['w'][selected + 1:] == after['w'][:selected] + after['w'][selected + 1:],
      'the other weapons and their ammunition are unchanged')
    c(len(re.findall(r'^MSG now=\d+ Ammo for current weapon jettisonned\.$', r.out, re.M)) == 1,
      'the original acknowledgement is displayed once')
    cues = re.findall(r'^SFXLOG ([\d.]+) snd 179 ', r.out, re.M)
    c(cues == ['11.000', '11.000'], 'both cues play on the first dump', str(cues))


@sequence
def masc_not_fitted(c):
    """v on a mech without MASC: 'Not equipped with MASC.'; speed unchanged"""
    # v once the speed has settled: the engine's throttle chain (msim_drive_step) is still ~10 % short 1 s after FULL
    r = c.run(secs=14, keys=[(UP, '0'), (12, 'v')])
    c(r.msg_time('Not equipped with MASC') is not None, 'message')
    c(abs(r.at(13.5)['kmh'] - r.before(12)['kmh']) < 3, 'no MASC speed', '%.1f -> %.1f' % (r.before(12)['kmh'], r.at(13.5)['kmh']))


@sequence
def masc_hud_shows_both_states(c):
    """A fitted MASC unit shows its active and inactive state on the non-DOS HUD."""
    import numpy as np
    from PIL import Image
    run = c.run(secs=4.2, nostart=True, size='640x480', mech='firemoth/frm00std',
                throttle=0, twist=0, keys=[(2.1, 'v'), (3.1, 'v')],
                shots=[(2, 'off'), (3, 'on'), (4, 'off_again')])
    def label(name):
        with Image.open(run.shots[name]) as frame:
            pixels = np.asarray(frame.crop((460, 451, 548, 464))).astype(np.int16)
            red, green, blue = pixels.transpose(2, 0, 1)
            return (green > np.maximum(red, blue) + 30).tobytes()
    off, on, off_again = (label(name) for name in ('off', 'on', 'off_again'))
    c(off != on and off == off_again, 'the MASC label changes on engagement and reverts on disengagement')


@sequence
def gamekey_actions_unhandled(c):
    """GAMEKEY.MAP actions the original has: PAUSE_GAME (Alt+p / Pause) pauses the simulation; EJECT (Ctrl+Alt+e) ends
    the mission; SELF_DESTRUCT (Ctrl+Alt+x) destroys the mech. F1 (MFD_CYCLE), F10 (ORDINANCE_VIEW), / (RESET_INPUTS):
    no crash"""
    r = c.run(secs=16, keys=[(UP, 'f1'), (UP + 0.2, 'f10'), (UP + 0.4, 'slash'), (10, 'alt+p'), (12, 'alt+p'), (13, 'ctrl+alt+x')])
    a, b = r.at(10.3), r.before(11.9)
    c(b['now'] - a['now'] < 100, 'Alt+p pauses the game (PAUSE_GAME)', 'now %d -> %d' % (a['now'], b['now']))
    # 3D editions: message 4, then state 7 for 0x16a ticks (~2 s, 0x1001a180 case 7) before 0x100174f0; DOS: at once
    c(r.at(14)['dead'] == 0 and any(m == 'Self-destruct sequence initiated' for _, m in r.msgs), 'Ctrl+Alt+x: self-destruct sequence initiated',
      'dead %d' % r.at(14)['dead'])
    c(r.at(15.5)['dead'] == 1, 'Ctrl+Alt+x self-destructs (SELF_DESTRUCT) ~2 s later', 'dead %d' % r.at(15.5)['dead'])
    r2 = c.run('_eject', secs=17, keys=[(10, 'ctrl+alt+e')])
    c(r2.at(16.5)['ending'] == 1 or r2.tag('over') is not None, 'Ctrl+Alt+e ejects (EJECT): the mission ends', 'ending %d' % r2.at(16.5)['ending'])


def career(r):
    """MW2CAR.CFG the run wrote (80 bytes) or None"""
    p = os.path.join(OUT, r.name, 'game', 'MW2CAR.CFG')
    return open(p, 'rb').read() if os.path.exists(p) else None


@sequence
def eject_camera(c):
    """EJECT (Ctrl+Alt+e, 0x100174f0 -> state 5): 'Ejecting'; camera mode 4 (0x1002e7d0) - straight down over the mech,
    climbing at 0.2368 cm/tick^2 from the eye (10 m in 0.5 s), turning; the mech stays (no death sequence); the end
    sequence starts 0x389 ticks (~5 s) later, the mission is over ~10 s after that; MW2CAR.CFG end status 2 and the
    player counted as ejected (+0x36), not lost (+0x34)"""
    r = c.run(secs=27, keys=[(10, 'ctrl+alt+e'), (10.5, 'c')], shots=[(10.6, 'up')])
    b, a = r.before(9.9), r.at(10.1)
    t_ej = r.msg_time('Ejecting')
    c(t_ej is not None, '"Ejecting" (message 0xc, voice 12)')
    c(a['camode'] == 4 and a['ejected'] == 1 and a['intact'] == 1 and a['dead'] == 1, 'state 5: ejected, camera mode 4',
      'camode %d ejected %d intact %d dead %d' % (a['camode'], a['ejected'], a['intact'], a['dead']))
    c(r.at(10.7)['camode'] == 4, 'COCKPIT_VIEW ignored once out (action 9: +0x14 & 2)', 'camode %d' % r.at(10.7)['camode'])
    y0 = b['cam_y']
    s1 = r.at(10.5 + 0.1)
    if t_ej is not None:
        def climb(s):
            t = (s['now'] - t_ej) * 0.182
            return 0.5 * 0.2368 * t * t, s['cam_y'] - y0
        e, g = climb(s1)
        c(abs(g - e) < 0.15 * e + 150, 'climb 0.5 s in: 0.5 x 0.2368 x t^2', 'expected %.0f got %.0f' % (e, g))
        e, g = climb(r.at(12))
        c(abs(g - e) < 0.1 * e + 300, 'climb 2 s in', 'expected %.0f got %.0f' % (e, g))
    c(abs(s1['cam_x'] - s1['x']) < 2 and abs(s1['cam_z'] - s1['z']) < 2, 'over the mech (x, z)')
    c(abs(r.at(12)['cam_yaw'] - b['cam_yaw']) > 5, 'the picture turns', 'yaw %.1f -> %.1f' % (b['cam_yaw'], r.at(12)['cam_yaw']))
    c(r.at(14.6)['ending'] == 0, 'no end sequence during the first 0x389 ticks', 'ending %d' % r.at(14.6)['ending'])
    c(r.at(15.5)['ending'] == 1, 'end sequence ~5 s after the ejection', 'ending %d' % r.at(15.5)['ending'])
    c(r.msg_time('Press CTRL-Q') is not None and t_ej is not None and 4700 < r.msg_time('Press CTRL-Q') - t_ej < 5300,
      '"Press CTRL-Q to exit..." 0x389 ticks after', '%s' % r.msg_time('Press CTRL-Q'))
    ov = r.tag('over') or (r.last if r.last.get('over') else None)
    c(ov is not None and ov['now'] - t_ej < 15500, 'mission over ~15 s after the ejection', '%s' % (ov and ov['now']))
    c(r.last['enemies_intact'] == 0 and r.at(20)['camode'] == 4, 'still the ejection camera in the end sequence')
    # the picture right after: no HUD (DOSBox), the mech below - its colours fill the middle, not the sand's
    up = r.shots.get('up')
    if up and os.path.exists(up):
        mid = count_px(up, lambda R, G, B: (abs(R - G) < 25) & (R < 120), box=(0.3, 0.3, 0.7, 0.7))
        c(mid > 0, 'the mech below the camera', 'dark px %d' % mid)
    car = career(r)
    c(car is not None and car[0x1d] == 2, 'MW2CAR.CFG end status 2 (ejected)', '%s' % (car and car[0x1d]))
    if car:
        c(car[0x36] == 1 and car[0x34] == 0, 'the player counted ejected (+0x36), not lost (+0x34)', '%d / %d' % (car[0x36], car[0x34]))


@sequence
def dos_native_ejection_camera(c):
    """The native Yellow replay follows the posed eye and keeps climbing through mission failure."""
    ticks = list(range(168, 2507, 14))
    for step in cycle((5, 17, 9, 14)):
        tick = ticks[-1] + step
        if tick > 3100:
            break
        ticks.append(tick)
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=0, twist=0, mission='YELLSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001', keys=[(1785 / 182, 'ctrl+alt+e')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'SDL_AUDIODRIVER': 'none'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected = {
        1834: (954, 158.0), 1848: (1023, 158.1), 1890: (1509, 158.6), 2030: (6146, 164.7),
        2240: (21804, -174.1), 2506: (56630, -126.6), 2511: (57445, -123.5), 2736: (100249, -50.4),
        2753: (103970, -46.2), 2871: (131686, 3.4), 2978: (159668, 48.6), 3096: (193670, 109.5),
    }
    fields = ('camode', 'cam_x', 'cam_y', 'cam_z', 'cam_yaw', 'campitch')
    diffs = {}
    for tick, (height, yaw) in expected.items():
        native = (4, 359997, height, 347352, yaw, -90.0)
        actual = tuple(frames.get(tick, {}).get(k) for k in fields)
        if actual != native:
            diffs[tick] = (native, actual)
    c(not diffs, 'the view matches DOS position, pitch and yaw across the changing cadence', str(diffs))
    before, entry = frames.get(1820, {}), frames.get(1834, {})
    c(before.get('camode') == 0 and before.get('ejected') == 1 and entry.get('camode') == 4,
      'the camera switches after the controller enters the ejected state')
    c(frames.get(2717, {}).get('ending') == 0 and frames.get(2731, {}).get('ending') == 1,
      'the same trajectory continues after mission failure')

    run = c.run('_moving', secs=ticks[-1] / 182 + 0.01, twist=0, mission='YELLSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001', keys=[(1785 / 182, 'ctrl+alt+e')],
                hold=[(1407 / 182, 1715 / 182, 'equal')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'SDL_AUDIODRIVER': 'none'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected_body = {
        1806: (360786, 3, 345349), 1820: (360830, 10, 345239), 1834: (360867, 15, 345145),
        1848: (360897, 20, 345069), 1890: (360952, 28, 344928), 1946: (360983, 33, 344845),
        2030: (360998, 36, 344797), 2128: (361001, 37, 344777),
    }
    snapped = {tick: tuple(frames.get(tick, {}).get(k) for k in ('x', 'y', 'z')) for tick in expected_body}
    c(snapped == expected_body, 'the intact mech coasts with the original drive and terrain updates', str(snapped))
    expected_eye = {
        1834: (360801, 1071, 345309), 1848: (360833, 1140, 345228), 1890: (360884, 1626, 345097),
        2030: (360933, 6263, 344959), 2240: (360931, 21921, 344943), 2506: (360931, 56747, 344925),
        3096: (360931, 193787, 344925),
    }
    placed = {tick: tuple(frames.get(tick, {}).get(k) for k in ('cam_x', 'cam_y', 'cam_z')) for tick in expected_eye}
    c(placed == expected_eye, 'the rising camera follows the eye while the abandoned mech moves', str(placed))


@sequence
def dos_native_orbit_ejection(c):
    """Pyre Light keeps the external track steady until the ejection camera takes over."""
    ticks = range(168, 1989, 14)
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=0, twist=0, mission='YELLSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1645 / 182, 'c'), (1785 / 182, 'ctrl+alt+e')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'SDL_AUDIODRIVER': 'none'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected = {
        1680: (1, 359911, 972, 347565, 114.1, 17.50),
        1806: (1, 359543, 1186, 348478, 157.5, -11.10),
        1820: (1, 359527, 1199, 348518, 157.7, -11.40),
        1834: (4, 359997, 1222, 347352, 157.7, -90.00),
        1848: (4, 359997, 1291, 347352, 157.8, -90.00),
        1988: (4, 359997, 4535, 347352, 161.9, -90.00),
    }
    fields = ('camode', 'cam_x', 'cam_y', 'cam_z', 'cam_yaw', 'campitch')
    actual = {tick: tuple(frames.get(tick, {}).get(k) for k in fields) for tick in expected}
    c(actual == expected, 'the orbit bearing, ejection handoff and climb match DOS', str(actual))


@sequence
def dos_native_airborne_ejection(c):
    """In Bronze Anvil the stock Nova cuts thrust on ejection and lands under gravity."""
    ticks = range(168, 3207, 14)
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='nova/nva00std', size='640x480', dump='/0.001', keys=[(2051 / 182, 'ctrl+alt+e')],
                hold=[(1869 / 182, 2093 / 182, 'j')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected_body = {2058: 627, 2072: 694, 2086: 756, 2100: 812, 2226: 1052, 2492: 15, 2506: 0, 2520: 0}
    heights = {tick: frames.get(tick, {}).get('y') for tick in expected_body}
    c(heights == expected_body, 'the Nova coasts without thrust from the ejection tick and lands on tick 2506', str(heights))
    expected_eye = {2100: 1463, 2226: 3756, 2506: 22313, 2996: 99463, 3206: 149933}
    placed = {tick: tuple(frames.get(tick, {}).get(k) for k in ('cam_x', 'cam_y', 'cam_z')) for tick in expected_eye}
    c(placed == {tick: (-104182, height, -23165) for tick, height in expected_eye.items()},
      'the camera starts from the airborne eye and keeps rising after the hull lands', str(placed))
    c(frames.get(2982, {}).get('ending') == 0 and frames.get(2996, {}).get('ending') == 1,
      'DOS declares mission failure exactly 0x38e ticks after the controller arms the timer')
    cues = re.findall(r'^SFXLOG ([\d.]+) snd (223|230) ', run.out, re.M)
    c(len([s for s in cues if s[1] == '223']) == 13 and cues[-2:] == [('11.231', '223'), ('13.693', '230')],
      'the jet cues stop on ejection and the intact hull plays its landing cue', str(cues))


@sequence
def auto_eject(c):
    """TOGGLE_AUTOEJECT (Ctrl+e; DAT_1024bfbc, global): an AI mech's ammunition explosion (0x100167b0) puts it in
    state 5 and 0x10016280 sets state 4 - an ordinary death (wreck, death sequence), its pilot counted as ejected; off:
    the same explosion leaves it standing. The player (Summoner): ejects - camera mode 4, end status 2"""
    r = c.run(secs=16, keys=[(UP, 'ctrl+e')], env={'MW2_TEST_AMMO': '12:ai'})
    m = re.search(r'AMMOTEST now=\d+ unit=(-?\d+) crit=(\d) blown=(-?\d) dead=(-?\d) ejected=(-?\d) intact=(-?\d)', r.out)
    c(r.msg_time('Automatic ejection ON') is not None, '"Automatic ejection ON"')
    c(m is not None and m.group(2) == '1' and m.group(3) == '1', 'an AI ammunition bin exploded', m and m.group(0) or 'no AMMOTEST')
    if m:
        c(m.group(4) == '1' and m.group(5) == '1' and m.group(6) == '0', 'AI: out (state 5 -> 4), ejected, no intact state 5', m.group(0))
    # read just after the explosion: the wreck's own death blasts (area damage x2 at its centre, 0x10046700) may cook off
    # its other bins a second later, and a bin exploding in a wreck with auto-eject on leaves it in state 5 (0x100167b0
    # sets +0xa0 = 5 before 0x10016280, which returns for a unit already flagged dead)
    c(r.at(12.5)['enemies_dead'] == r.before(11.9)['enemies_dead'] + 1 and r.at(12.5)['enemies_intact'] == 0, 'one more enemy down, as a wreck')
    r2 = c.run('_off', secs=14, env={'MW2_TEST_AMMO': '12:ai'})
    m2 = re.search(r'AMMOTEST .* dead=(-?\d) ejected=(-?\d)', r2.out)
    c(m2 is not None and m2.group(2) == '0', 'auto-eject off: no ejection', m2 and m2.group(0) or 'no AMMOTEST')
    r3 = c.run('_player', secs=20, mech='summoner/smn00std', keys=[(UP, 'ctrl+e')], env={'MW2_TEST_AMMO': '12'})
    m3 = re.search(r'AMMOTEST now=\d+ unit=-1 crit=(\d) blown=(-?\d) dead=(-?\d) ejected=(-?\d) intact=(-?\d)', r3.out)
    if m3 and m3.group(1) == '1':
        c(m3.group(4) == '1' and m3.group(5) == '1', 'player: ejected (state 5 kept)', m3.group(0))
        c(r3.at(12.5)['camode'] == 4, 'ejection camera', 'camode %d' % r3.at(12.5)['camode'])
        c(r3.msg_time('Ejecting') is not None, '"Ejecting"')
    else:
        c.note('the Summoner has no ammunition that can explode: player check skipped (%s)' % (m3 and m3.group(0)))


@sequence
def ordinance_view(c):
    """ORDINANCE_VIEW (F10, action 0xe): nothing in flight - nothing happens; the newest projectile a missile in flight -
    camera mode 3 at it (0x1002e210, zoom 2.0; the HUD stays, no cockpit) until it is gone, then back to the cockpit;
    COCKPIT_VIEW (c) returns at once"""
    grp = {'MW2_GROUPS': '1:0,1,2,3,4,5,6,7;3:8,9'}   # Timber Wolf: the two LRM 20 alone in group 3 (keypad *)
    fire = [(6, 6.05, 'kpmultiply')]
    r = c.run(secs=14, nostart=True, env=grp, keys=[(2, 'f10'), (6.3, 'f10')], hold=fire, shots=[(6.6, 'ord')], size='640x400')
    c(r.at(2.3)['camode'] == 0, 'F10 with nothing in flight: no change', 'camode %d' % r.at(2.3)['camode'])
    a = r.at(6.5)
    c(a['camode'] == 3 and a['follow'] > 0, 'F10 with a missile in flight: the ordnance camera', 'camode %d follow %d sel %d' % (a['camode'], a['follow'], a['sel']))
    b = r.at(8)
    c(b['camode'] == 3 and math.hypot(b['cam_x'] - b['x'], b['cam_z'] - b['z']) > 5000, 'riding the missile away', 'camode %d' % b['camode'])
    c(r.last['camode'] == 0 and r.last['cam_y'] == r.before(5.9)['cam_y'], 'back in the cockpit once the missile is gone', 'camode %d' % r.last['camode'])
    shot = r.shots.get('ord')
    if shot and os.path.exists(shot):
        g = count_px(shot, lambda R, G, B: (G > 200) & (R < 140) & (B < 140))
        c(g > 200, 'the HUD stays (green)', 'green px %d' % g)
    r2 = c.run('_c', secs=9, nostart=True, env=grp, keys=[(6.3, 'f10'), (7, 'c')], hold=fire)
    c(r2.at(6.6)['camode'] == 3 and r2.at(7.3)['camode'] == 0, 'COCKPIT_VIEW returns to the cockpit', 'camode %d / %d' % (r2.at(6.6)['camode'], r2.at(7.3)['camode']))


# ---------------------------------------------------------------- main


def armor_loss(a, b, key):
    return sum(max(0.0, float(x) - float(y)) for x, y in zip(a[key].split(','), b[key].split(',')))


@sequence
def mech_lands_on_player(c):
    """YELLSCN1's Jenner (actor 2) dropped onto a standing player (MW2_TEST_DROP): dead centre it bounces on the
    player's sphere and stays up there (engine 0x1000ba20: a sphere contact, bounce n x max(1, dv / 2)) - the player
    takes nothing, the Jenner a little on its legs; landing off-centre within 10 m of the terrain it is set down beside
    with no damage to either (0x10019c4e); jumping into the player's side it hits once and bounces off (it had rammed
    again every few ticks while airborne, taking the arms off both) - only the Jenner, the mover, is damaged (0x10019d6a);
    with Collision Damage off (MW2DIF +3 = 0) no damage"""
    r = c.run(secs=14, throttle=0, env={'MW2_TEST_DROP': '10:2:0:1500:-5:0'})
    s0, s1 = r.at(9.9), r.last
    c(armor_loss(s0, s1, 'parmor') == 0 and s1['gone'] == 0, 'dropped dead centre: the player unhurt', 'loss %.1f' % armor_loss(s0, s1, 'parmor'))
    c(0 < armor_loss(r.at(10.1), s1, 'a_armor') < 2 and s1['a_gone'] == 0, 'the Jenner: a little leg damage',
      'loss %.1f %s' % (armor_loss(r.at(10.1), s1, 'a_armor'), s1['a_armor']))
    c(armor_loss(r.at(12), s1, 'a_armor') == 0, 'resting on the player: no further damage',
      'loss %.1f after 12 s' % armor_loss(r.at(12), s1, 'a_armor'))
    c(min(s['a_y'] for s in r.span(12, 14)) > 800, 'it stays on the player (sphere top), not inside it',
      'lowest %.0f cm' % min(s['a_y'] for s in r.span(12, 14)))
    r = c.run('_off', secs=13, throttle=0, env={'MW2_TEST_DROP': '10:2:400:1100:-6:0'})
    s1 = r.last
    c(armor_loss(r.at(9.9), s1, 'parmor') == 0 and armor_loss(r.at(10.1), s1, 'a_armor') == 0, 'landed off-centre: no damage')
    c(s1['a_y'] < 100 and math.hypot(s1['a_x'] - s1['x'], s1['a_z'] - s1['z']) > 900, 'set down beside the player',
      'y %.0f, %.0f cm away' % (s1['a_y'], math.hypot(s1['a_x'] - s1['x'], s1['a_z'] - s1['z'])))
    r = c.run('_side', secs=14, throttle=0, env={'MW2_TEST_DROP': '10:2:600:100:4:1500'})
    s1 = r.last
    c(armor_loss(r.at(9.9), s1, 'parmor') == 0 and s1['gone'] == 0, 'jumped into the side: the player (not the mover) unhurt',
      'loss %.1f gone 0x%x' % (armor_loss(r.at(9.9), s1, 'parmor'), s1['gone']))
    c(armor_loss(r.at(9.9), s1, 'a_armor') < 2 and s1['a_gone'] == 0, 'the Jenner (the mover) a small hit, no arms lost',
      'loss %.1f gone 0x%x' % (armor_loss(r.at(9.9), s1, 'a_armor'), s1['a_gone']))
    r = c.run('_nodmg', secs=14, throttle=0, env={'MW2_TEST_DROP': '10:2:600:100:4:1500'}, files={'MW2DIF.CFG': bytes([0, 0, 1, 0, 1, 1, 0, 0])})
    s1 = r.last
    c(armor_loss(r.at(9.9), s1, 'parmor') == 0 and armor_loss(r.at(9.9), s1, 'a_armor') == 0, 'Collision Damage off: none',
      'player %.1f jenner %.1f' % (armor_loss(r.at(9.9), s1, 'parmor'), armor_loss(r.at(9.9), s1, 'a_armor')))


@sequence
def mech_rams_mech(c):
    """the player walks into a standing Jenner (MW2_TEST_IMMOBILE) turned to heading ~96 (the engine's damage speed is
    |(dvx, dvy)|, 0x1000ba20 copies the other's z velocity): only the mover takes contact damage (0x10019d6a ->
    0x1000c160 damages the unit whose movement made the contact), the Jenner nothing"""
    h = math.radians(95.6)
    r = c.run(secs=15, hold=[(9.5, 10.3, 'left')], keys=[(11.2, '0')],
              env={'MW2_TEST_DROP': '11:2:%d:0:0:0:%d' % (2500 * math.cos(h), 2500 * math.sin(h)), 'MW2_TEST_IMMOBILE': '11:2'})
    pl, jl = armor_loss(r.at(10.9), r.last, 'parmor'), armor_loss(r.at(11.1), r.last, 'a_armor')
    c(pl > 0.3, 'the player (the mover) takes contact damage', 'loss %.1f' % pl)
    c(jl == 0, 'the standing Jenner takes none', 'loss %.1f' % jl)


@sequence
def display_damage_static(c):
    """display damage (0x1001e670 levels; 0x10011720 / 0x10021300 draws; DOSBox with all levels forced to 1): level 1 on
    the target viewer (13) and the viewport window (2) fuzzes in and out - static on about 30 % of the frames (on: 7 in
    10 clear it, off: 3 in 10 set it, per 1/30 s frame); the rest of the HUD (compass, weapons, radar, bars) does not
    flicker; level 2 draws normally, 3+ static for good; the radar (0) damaged refuses light amplification"""
    keys = [(9, 'e'), (9.2, 'f7'), (12, 'l')]
    shots = [(9.4, 'before')] + [(12.5 + 0.1 * i, 'd%d' % i) for i in range(6)]
    r = c.run(secs=15, keys=keys, env={'MW2_TEST_DISPLAY': '9.5:13:1,9.5:2:1,9.5:0:1'}, shots=shots)
    a, b = r.at(10), r.at(15)
    def frac(k):
        n0, n1 = [int(x) for x in a['snow_n'].split(',')], [int(x) for x in b['snow_n'].split(',')]
        o0, o1 = [int(x) for x in a['snow_on'].split(',')], [int(x) for x in b['snow_on'].split(',')]
        return (o1[k] - o0[k]) / max(1, n1[k] - n0[k]), n1[k] - n0[k]
    for k, what in ((0, 'viewport window'), (1, 'target viewer')):
        f, n = frac(k)
        c(n > 100 and 0.18 < f < 0.42, what + ': static on ~30 % of the frames at level 1', 'frac %.2f of %d' % (f, n))
    c(int(b['snow_flips'].split(',')[1]) - int(a['snow_flips'].split(',')[1]) > 20, 'target viewer fuzzes in and out', b['snow_flips'])
    c(r.at(12.5)['vision'] == 0, 'radar damaged: light amplification refused', 'vision %d' % r.at(12.5)['vision'])
    g0 = hud_green(r.shots['before'])
    gs = [hud_green(r.shots['d%d' % i]) for i in range(6)]
    c(min(gs) > g0 * 0.9, 'the other instruments do not flicker', 'green px %d vs %s' % (g0, gs))
    r = c.run('_lvl', secs=14, keys=[(9, 'e'), (9.2, 'f7')], env={'MW2_TEST_DISPLAY': '9.5:13:3,9.5:2:2,12:13:2,12:2:3'})
    on = [s['snow'] for s in r.span(10, 11.9)]
    c(all(x == '0,1' for x in on), 'level 3 target viewer: static for good; level 2 viewport: normal', str(sorted(set(on))))
    on = [s['snow'] for s in r.span(12.2, 14)]
    c(all(x == '1,0' for x in on), 'level 2 target viewer: normal; level 3 viewport: static', str(sorted(set(on))))


@sequence
def dos_cockpit_display_static(c):
    """The viewport and empty target viewer draw static in the order recorded in DOS."""
    with open(os.path.join(HERE, 'cyan_dos_display_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=1968 / 182 + 0.01, throttle=0, twist=0, mission='CYANSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_VPORT': '1', 'MW2_TEST_DISPLAY': '9.90:2:1,9.90:13:1'})
    expected = ['0,0', '0,0', '0,0', '0,0', '1,1', '0,0', '0,1', '0,0', '0,1', '0,0', '0,0', '1,0', '0,0']
    frames = [s for s in run.states if 1829 <= s['now'] * 182 // 1000 <= 1968]
    c(len(frames) == len(expected) and all(s['tgt'] == s['nav'] == -1 for s in frames),
      'the views are replayed with no target or nav selected')
    actual = [s['snow'] for s in frames]
    c(actual == expected, 'both displays show the same static frames as DOS', str(actual))


@sequence
def training_own_mech(c):
    """user report "you keep spawning a mech in the same spot as me" (Cadet Training): the training scenarios carry the
    cadet's mech in their own tree (TNx#USS1, the GPS with +0x0e == 0 - engine 0x1003f36b makes it the player whatever
    record holds it) and the shell's training launch writes no star file (FUN_000375a0 skips FUN_0003abb0 for screen 14).
    With a stale USERSTAR.BWD (Timber Wolf) on disk the port flew that and spawned the USS1 mech as an actor inside the
    player. Now: the USS1 mech is the player, nothing stands within 10 m of it"""
    for scene, skel, load in (('TNW1SCN1', 'FIREMOTH', 'FRM00TRN'), ('TNJ5SCN1', 'MADDOG', 'MDG01TRN'), ('TNW6SCN1', 'TIMBRWLF', 'TBR01TRN')):
        r = c.run('_' + scene, secs=2, mission=scene, mech='timbrwlf/tbr00std', nostart=True)
        s = r.at(1)
        c(s.get('near') == 0, scene + ': no unit within 10 m of the player at the start', 'near %s' % s.get('near'))
        c(s.get('pmech') == skel and s.get('pload') == load, scene + ': the player flies the mission\'s own mech ' + skel,
          '%s %s' % (s.get('pmech'), s.get('pload')))
    r = c.run('_unarmed', secs=2, mission='TNJ1SCN1', mech=None, nostart=True, dos_look=True)
    s = r.at(1)
    c(not s['w'] and s['rcl'] == 0, 'the unarmed DOS Cadet Fire Moth shows the inoperative reticle',
      'weapons %s, reticle %s' % (s['w'], s['rcl']))



@sequence
def mission_startup(c):
    """user question "are we sure the startup sequence matches dos for picture/sound?" - DOSBox YELLSCN1 / TNJ1SCN1 (video
    capture with audio, sounds identified by cross-correlation with the SNDS records; docs/reference/startup_dos_vs_port.png).
    The original: frame 1 MECTURX2 0xf7 (the player's state 0 -> 1, 0x1001ab71) and every non-enemy, non-resting unit's
    own at its position (TNJ1: the instructor - not the resting Timber Wolf), started distance / 331 m/s late; frame 2
    the opener line (yell00bS);
    the palette fades from black from frame 3 over 0x16a ticks in frame steps (2.0 s at 30 fps) - DOS look only: the 3D
    editions' set-palette driver entry is empty (0x10005b20), the picture is there at once; at online (state 2)
    MECBSYRX 0xce (0x1001e6c0) - no MECOMBEP; no TORSLOOP at the start; trn1_01S as its node completes (2 s); the target
    viewer black with no nav selected"""
    def sounds(r):
        out = []
        for l in r.out.splitlines():
            m = re.match(r'SFXLOG (-?[\d.]+) (snd|pcm) (\d+) vol ([\d.]+)( voice)?', l)
            if m:
                out.append((float(m.group(1)), m.group(2), int(m.group(3)), float(m.group(4)), bool(m.group(5))))
        return out
    r = c.run('_yell', secs=9.5, dump='/0.1', env={'MW2_SFX_LOG': '1'}, mission='YELLSCN1')
    snd = sounds(r)
    first = [x for x in snd if x[1] == 'snd']
    c(first and first[0][2] == 0xf7 and first[0][0] < 0.01, 'MECTURX2 on the first frame', str(first[:2]))
    op = [x for x in snd if x[2] == 338 and x[4]]
    c(op and op[0][0] < 0.1, 'the opener (YELL00BS) one frame after the power-up, not after 4 s', str(op[:1]))
    c(not [x for x in snd if x[2] == 232], 'no MECOMBEP')
    # (object sound loops, TSK type 4, start at volume 0 and are levelled by distance: not the torso loop)
    c(not [x for x in snd if x[1] == 'pcm' and x[0] < 1.0 and x[3] > 0], 'no torso loop at the start', str([x for x in snd if x[1] == 'pcm'][:2]))
    up = [s2 for s2 in r.states if s2.get('pow') == 2]
    bz = [x for x in snd if x[2] == 0xce]
    c(len(bz) == 1 and up and abs(bz[0][0] - up[0]['now'] / 1000.0) < 0.15, 'MECBSYRX once, as the mech comes online',
      'MECBSYRX %s, online %s' % (bz, up[0]['now'] if up else None))
    f0, f1 = r.at(0.05).get('fade'), r.at(1.0).get('fade')
    c(f0 == 1.0 and f1 == 1.0, '3D: no fade from black (empty Glide set-palette)', 'fade %s %s' % (f0, f1))
    rd = c.run('_dos', secs=2.5, dump='/0.1', mission='YELLSCN1', dos_look=True)
    f0, f1, f2 = rd.at(0.05).get('fade'), rd.at(1.0).get('fade'), rd.at(2.2).get('fade')
    c(f0 is not None and f0 < 0.05 and 0.4 < f1 < 0.6 and f2 == 1.0, 'DOS: palette fade from black over 2 s (frame steps)',
      'fade %s %s %s' % (f0, f1, f2))
    r2 = c.run('_tnj1', secs=3, dump='/0.5', env={'MW2_SFX_LOG': '1', 'MW2_CD_DIR': DISC}, mission='TNJ1SCN1')
    snd = sounds(r2)
    tu = [x for x in snd if x[2] == 0xf7]
    c(len(tu) == 2 and tu[1][0] - tu[0][0] < 0.01, 'TNJ1: MECTURX2 for the player and the instructor (not the resting Wolf), same frame', str(tu))
    dl = re.findall(r'SFXLOG [\d.]+ snd 247 vol [\d.]+ delay ([\d.]+)', r2.out)
    c(len(dl) == 1 and 0.14 < float(dl[0]) < 0.16, "TNJ1: the instructor's 50 m off: 0.15 s late (331 m/s; DOSBox 0.19 s)", str(dl))
    tr = [x for x in snd if x[1] == 'pcm' and x[4]]
    c(tr and 1.9 < tr[0][0] < 2.2, 'TNJ1: trn1_01S as its node completes (2 s)', str(tr[:1]))
    nr = r.out.count('music:')
    c(nr <= 1, 'music started once')
    c(not [x for x in snd if x[2] in (0xe5, 0xe6)], 'TNJ1: no touch-down (starts on the ground; DOSBox\'s first-frame MECMTNSF comes from its 1 s first frame)')


@sequence
def cadet_training_voice_case_insensitive(c):
    """Cadet Training reads its instructor voice from the disc even when extracted with lowercase filenames."""
    with tempfile.TemporaryDirectory(dir=OUT) as game:
        install = os.path.join(game, 'install')
        keating = os.path.join(game, 'cd', 'keating')
        os.mkdir(install)
        os.makedirs(keating)
        os.symlink(os.path.join(DISC, 'KEATING', 'TRN1_01S.SFL'), os.path.join(keating, 'trn1_01s.sfl'))
        cfg = os.path.join(game, 'mw2port.cfg')
        with open(cfg, 'w') as f:
            f.write('game=%s\n' % install)
        r = c.run(secs=3, env={'MW2_CONFIG': cfg, 'MW2_SFX_LOG': '1'}, mission='TNJ1SCN1')
    played = re.findall(r'SFXLOG ([\d.]+) pcm \d+ vol [\d.]+ voice', r.out)
    c(played and 1.9 < float(played[0]) < 2.2, 'instructor speaks at 2 s using the sibling disc', str(played))


@sequence
def cadet_training_inspection_requires_intact_structure(c):
    """Destroying the Hip Actuators before inspection leaves lesson five's goal unresolved."""
    for mission in ('TNJ5SCN1', 'TNW5SCN1'):
        for destroyed in (False, True):
            env = {'MW2_START': '94948,-91700', 'MW2_START_HEADING': '180', 'MW2_RADIO_TRACE': '1'}
            if destroyed:
                env['MW2_TEST_BLD_KILL'] = '2:47'
            case = f'{mission}_{"destroyed" if destroyed else "intact"}'
            r = c.run('_' + case, secs=5, mission=mission, dos_look=True, mech='maddog/mdg01trn',
                      nostart=True, throttle=0, keys=[(.75, 'q'), (1.10, 'q'), (2.05, 'i')], env=env)
            c(r.at(1.2).get('thing') == 47, case + ' targets the Hip Actuators')
            c(r.at(2.4).get('thing') == (-1 if destroyed else 47), case + ' keeps the target until destruction')
            goal_completed = re.search(r'^radio node 4 at ', r.out, re.M) is not None
            c(goal_completed == (not destroyed), case + ' advances the goal only for the intact structure')


@sequence
def touchdown(c):
    """coordinator: the touch-down - YELLSCN1's start point (YELLST01 NAVP y 25 m) drops the player: MECMTNSF 0xe6 (fall
    speed up to 16.154 cm/tick, MECMTNHD 0xe5 faster; 0x10019e28 -> 0x1001c0a0, nothing below 5.384) and the camera jolt
    0x1001c120 (pitch +30 down / -15 up / 0 over 0.2 / 0.5 / 0.2 s, offsets -25 / +12.5 cm) at ~2.3 s; DOSBox: the
    sound 1.3 s after the first frame, the view tilting up (its frames skip the first keyframe). A jump-jet landing
    sounds and jolts the same way; the s shutdown sounds MECSHTD1 0xf2 and its Betty line waits for the opener; death
    MECTRDXX 0xf6"""
    def sounds(r):
        return [(float(m.group(1)), int(m.group(2))) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd (\d+)', r.out)]
    r = c.run('_yell', secs=4, dump='/0.0333', env={'MW2_SFX_LOG': '1'}, mission='YELLSCN1')
    snd = sounds(r)
    td = [t for t, i in snd if i in (0xe5, 0xe6, 0xf0)]
    c(len(td) == 1 and [i for t, i in snd if i in (0xe5, 0xe6, 0xf0)][0] == 0xe6 and 2.1 < td[0] < 2.6,
      'YELL: MECMTNSF once as the dropped mech lands (~2.3 s)', str([(t, i) for t, i in snd if i in (0xe5, 0xe6, 0xf0)]))
    c(r.at(0.05)['y'] > 2400 and r.at(3.0)['y'] < 50, 'YELL: the player starts 25 m up and falls', 'y %s -> %s' % (r.at(0.05)['y'], r.at(3.0)['y']))
    jo = [s2['jolt'] for s2 in r.states if 2.3 < s2['t'] < 3.3]
    c(jo and max(jo) > 10 and min(jo) < -1, 'YELL: the camera jolt (down, then up)', 'jolt %.1f .. %.1f' % (max(jo or [0]), min(jo or [0])))
    c(r.at(3.6)['jolt'] == 0, 'YELL: the jolt over within 0.9 s')
    r3 = c.run('_whit', secs=9, dump='0.05,8.5', env={'MW2_SFX_LOG': '1'}, mission='WHITSCN1')
    hd = [t for t, i in sounds(r3) if i == 0xe5]
    c(hd and 3.0 < hd[0] < 4.2, 'WHIT: the 65 m drop lands hard (MECMTNHD; DOSBox 2.2 s after its first frame)', str(hd))
    c(r3.tag('at0').get('parmor') == r3.tag('at1').get('parmor'), 'WHIT: no damage before the first start-up is done (DAT_1024c570; DOSBox: display blue)',
      '%s -> %s' % (r3.tag('at0').get('parmor'), r3.tag('at1').get('parmor')))
    r2 = c.run('_jet', secs=22, mech='summoner/smn00std', dump='/0.1', env={'MW2_SFX_LOG': '1'}, keys=[(16, 's')],
               hold=[(UP, UP + 1.5, 'j')], nostart=False)
    snd = sounds(r2)
    land = [t for t, i in snd if i in (0xe5, 0xe6) and t > UP]
    c(land and land[0] < UP + 6, 'a jump-jet landing sounds MECMTNSF / MECMTNHD', str(land))
    c([t for t, i in snd if i == 0xf2 and t > 15.0], 's sounds MECSHTD1')


@sequence
def enhanced_landing_jolt_at_high_refresh(c):
    """A landing recovers even when each rendered frame is shorter than half a DOS tick."""
    r = c.run(secs=4, throttle=0, mission='YELLSCN1', dump='/0.1', env={'MW2_TEST_FPS': '500'},
              keys=[(3.45, 'kp5')])
    pitch = [state['campitch'] for state in r.states if 2.3 < state['t'] < 3.3]
    c(pitch and min(pitch) < -10 and max(pitch) > 1, 'the landing camera pitches down and back up', str(pitch))
    c(r.at(3.4).get('campitch') == r.at(3.7).get('campitch') == 0,
      'the cockpit levels out before centre-view and stays level after it')


@sequence
def training_shell_launch(c):
    """the same through the real launch path: the shell's Cadet Training (screen 14, Jade Falcon) launches TNJ1 (TEST ONLY
    MW2_SHELL_TRAIN=1 presses NAV COMPUTER) with MW2_SIM running this glview; the stale USERSTAR.BWD on disk stays
    untouched (the original writes no star file for training) and the player is TNW1USS1's Firemoth with nobody on it"""
    shell = os.path.join(REPO, 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    os.makedirs(os.path.join(OUT, c.name), exist_ok=True)
    gd = install_dir(c.name, 'timbrwlf/tbr00std')
    us = os.path.join(gd, 'USERSTAR.BWD')
    before = open(us, 'rb').read()
    with open(os.path.join(OUT, c.name, 'mw2port.cfg'), 'w') as f:
        f.write('game=%s\nrenderer=enhanced\ntextures=original\n' % gd)
    e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    e.update({**HEADLESS, 'MW2_CONFIG': os.path.join(OUT, c.name, 'mw2port.cfg'),
              'MW2_SAVE_DIR': gd, 'MW2_SHELL_SCREEN': '14', 'MW2_SHELL_CLAN': '1', 'MW2_SHELL_FRAMES': '3',
              'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'shell.ppm'), 'MW2_SHELL_TRAIN': '1',
              'MW2_SIM': 'MW2_STATE_DUMP=1 MW2_NO_STARTUP=1 MW2_SIZE=320x200 MW2_AUTOPILOT=1.5,0,0,0,%s,1 %s %s %s ati @ %%s' % (
                  os.path.join(OUT, c.name, 'final.ppm'), GLVIEW, os.path.join(GAME, '3d', 'models.prj'), os.path.join(GAME, '3d', 'textures.prj'))})
    try:
        p = subprocess.run([shell], env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
        out = p.stdout.decode('latin-1')
    except subprocess.TimeoutExpired:
        c(False, 'shell run timed out')
        return
    with open(os.path.join(OUT, c.name, 'log.txt'), 'w') as f:
        f.write(out)
    r = Result(c.name, out, p.returncode, 0, {})
    c('launch: training TNJ1SCN1' in out, 'the shell launched TNJ1SCN1')
    c(open(us, 'rb').read() == before, 'USERSTAR.BWD untouched by the training launch')
    if not c(len(r.states) > 0, 'the mission ran (state dump)'):
        return
    s = r.states[0]
    c(s.get('near') == 0 and s.get('pmech') == 'FIREMOTH', 'the cadet Firemoth, nobody within 10 m', '%s near %s' % (s.get('pmech'), s.get('near')))

@sequence
def training_scrub_billboards(c):
    """user report "Nav points are black dots too?": the dark pyramids on the training ground were TNJ1SCRI's scrub
    (rocks and cacti, colour type 3 0x3240-0x3270) drawn as plain triangles in palette colour 0x32. The engine draws a
    type 3 polygon as a camera-facing square of bank-0 bitmap (w >> 4) & 0xff (0x10026fc7 -> 0x1002a8e0) - TNJ1SCRI's own
    BMID bank 0 entries (tan_rk, tan_rk2, rrock, cact_2). 9 scrub tiles x 26 sprites, each stored twice (both windings)
    and drawn once"""
    r = c.run(secs=1.5, mission='TNJ1SCN1', nostart=True, shots=[(1, 'scrub')], size='640x400')
    s = r.at(1)
    c(s.get('billboards') == 234, 'TNJ1: 234 scrub billboards (9 tiles x 26)', 'billboards %s' % s.get('billboards'))
    img = ppm(r.shots['scrub'])
    w, h, px = img
    dark = 0
    for y in range(int(h * 0.5), int(h * 0.65)):   # the ground below the horizon, right of the Kit Fox (old: 733 px)
        for x in range(int(w * 0.55), int(w * 0.72)):
            o = (y * w + x) * 3
            if px[o] < 40 and px[o + 1] < 40 and px[o + 2] < 60:
                dark += 1
    c(dark < 200, 'no near-black pyramids on the training ground', 'dark px %d' % dark)


@sequence
def object_tasks(c):
    """moving objects stay in the engine's collision list (0x1000fbe0 -> 0x10029c10 moves their collision entry with the
    node): GOLDDRP1's dropship (type 0 box) blocks a mech walking into it until it has risen above the mech's centre;
    TSK types 0-4: the training targets spin (type 0) and blink (type 1 colour frames), CYANARE1's monorail loops
    its sound MECMRAIL (type 4, a RIFF WAVE record) where it is"""
    # (5 m from the box: the start drop holds the velocity at 0 until touch-down, 0x10019310 - it reaches the box at
    # ~1.2 s, before the dropship lifts at ~1.8 s)
    r = c.run('_drop', secs=3.5, throttle=1, nostart=True, dump='/0.25', mission='GOLDSCN1',
              env={'MW2_START': '35000,-88500', 'MW2_START_HEADING': 0})
    z1, z2, z3 = r.at(1.5).get('z', 0), r.at(1.75).get('z', 0), r.at(3.5).get('z', 0)
    c(-87900 < z1 < -87650 and z2 <= z1 + 5, 'GOLD: the grounded dropship stops the walk at its box (no further in; the impact bounce, 0x1000b5e0, may ease it back)',
      'z %s %s' % (z1, z2))
    c(z3 > z2 + 500, 'GOLD: walked on under it once it lifted above the centre', 'z %s -> %s' % (z2, z3))
    r2 = c.run('_spin', secs=3.3, nostart=True, mission='TNJ1SCN1', shots=[(3.0, 'a'), (3.15, 'b')],
               env={'MW2_START': '76334,-3500', 'MW2_START_HEADING': 0})
    wa, ha, pa = ppm(r2.shots['a'])
    wb, hb, pb = ppm(r2.shots['b'])
    diff = 0
    for y in range(int(ha * 0.2), int(ha * 0.45)):   # the target ahead (its path keeps it in this box for the moment)
        for x in range(int(wa * 0.4), int(wa * 0.6)):
            o = (y * wa + x) * 3
            if abs(pa[o] - pb[o]) + abs(pa[o + 1] - pb[o + 1]) + abs(pa[o + 2] - pb[o + 2]) > 60:
                diff += 1
    c(diff > 150, 'TNJ1: the target spins / blinks between frames 0.15 s apart', 'changed px %d' % diff)
    r3 = c.run('_snd', secs=1, nostart=True, mission='CYANSCN1', env={'MW2_SFX_LOG': '1', 'MW2_START': '-96500,184000'})
    c(re.search(r'SFXLOG [\d.]+ pcm 38097 ', r3.out) is not None, 'CYAN: the monorail sound loop starts (MECMRAIL, 38097 samples)')


@sequence
def kph_readout_dos(c):
    """the cockpit "NN kph" against DOSBox YELLSCN1 (Timber Wolf, 0.9 g, FULL preset, steady; compass headings read from
    the tape): 90 / 84 / 82 / 91 kph at 158.25 / 142.5 / 128.25 / 193 degrees. The readout estimates |v| as
    (4 max + mid + min) / 4 of |vx|, |vy|, |vz| (DOS 0x32085), / 10002 truncated, x 1.5 truncated; the speed is DOS's
    integer c[0x22] (527 -> 585 on 0.9 g) x FULL = 9 x 113 / 65536 (0x4684c) = 9.078 cm/tick - 60 km/h (the 3Dfx floats,
    n / 576) read 91 / 84 / 84 / 91, and the port had rounded the last step (92 at the start heading)"""
    for h, want in ((158.25, 90), (142.5, 84), (128.25, 82), (193, 91)):
        r = c.run('_%d' % int(h * 100), secs=10, keys=[(5, '0')], dump='/1', nostart=True,
                  env={'MW2_KPH_TRACE': '1', 'MW2_START': '360067,347177', 'MW2_START_HEADING': h})
        got = [int(m.group(1)) for m in re.finditer(r'^kph (?:9|10)\.\d+s (-?\d+) kph', r.out, re.M)]
        # walking off a bump or down a slope the mech is airborne for a moment (no snap-down, 0x10019e28) and the readout
        # takes the falling speed too (|v| of all three parts): a few frames read 1-3 more
        c(got and min(got) == want and max(set(got), key=got.count) == want and max(got) <= want + 3, 'heading %g: %d kph' % (h, want),
          str(sorted(set(got))))


@sequence
def dos_idle_speed_colour(c):
    """Pink's floor query leaves a signed drive residual in the stationary speed readout."""
    ticks = '167 189 210 231 300 370 440 510 588 663 757 834 905 981 1063 1163 1283 1413 1553 1723'
    run = c.run(secs=1723 / 182 + 0.05, throttle=0, twist=0, mission='PINKSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', shots=[(8.35, 'speed')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    width, _, rgb = ppm(run.shots['speed'])
    offsets = [(y * width + x) * 3 for y in range(453, 466) for x in range(551, 598)]
    blue = sum(rgb[offset:offset + 3] == bytes((0, 0, 195)) for offset in offsets)
    c(blue >= 80, 'the stationary speed text uses DOS palette entry six', f'{blue} blue pixels')


@sequence
def terrain_impact(c):
    """walking into a wall (YELLARE6's S_BCHEMA, a type 0 box, head-on from the north at FULL): the engine's impact
    (0x1000b5e0 world hit -> 0x10019310): the move stops at the touching point, the velocity is reflected and cut to a
    quarter (x -0.25 of r = d - 2 (d . n) n: head-on a quarter forward), collision damage at the attempted speed (59.5
    km/h = 9.08 cm/tick -> (9.08 - 3.069) x 0.0501 x 3 = 0.9) on every contact frame (0x10019d84 -> 0x1000c3c0); pressing
    on, the speed builds back by 1/45 a tick and is cut again - it settles about 2.6 km/h, under the damage threshold, so
    one hit (the port had kept full speed against the wall, with a once-per-contact damage latch)"""
    r = c.run(secs=13, keys=[(5, '0')], dump='/0.1', nostart=True, env={'MW2_START': '319122,262000', 'MW2_START_HEADING': 180})
    hit = next((s['t'] for s in r.span(10, 13) if s['kmh'] < 10), None)
    c(hit is not None, 'stopped at the box', 'kmh %s' % [round(s['kmh'], 1) for s in r.span(11.5, 12.2)])
    if hit is None:
        return
    held = r.span(hit + 0.2, hit + 1.0)
    c(all(1.5 < s['kmh'] < 4 for s in held), 'pressing on: about 2.6 km/h', str(sorted(set(round(s['kmh'], 1) for s in held))))
    c(max(s['z'] for s in held) - min(s['z'] for s in held) < 5 and min(s['z'] for s in held) > 251104 + 500,
      'held at the touching point (the box ends at z 251104, radius 545)', '%d..%d' % (min(s['z'] for s in held), max(s['z'] for s in held)))
    sa, sb = r.at(hit - 0.15), r.at(hit + 0.7)
    # YELL's enemy star now comes for the player (node targets, 0x10014ba0) and its hits (whole points, front or rear) land
    # in this window too: count only the fractional per-location losses - the impact's (v - 3.069) x 0.0501 x 3
    d = [max(0.0, float(x) - float(y)) for x, y in zip(sa['parmor'].split(','), sb['parmor'].split(','))]
    loss = sum(x for x in d if abs(x - round(x)) > 0.01)
    c(0.7 < loss < 1.1, 'one impact: 0.9 armour', 'impact loss %.2f (all losses %s)' % (loss, [round(x, 2) for x in d]))



@sequence
def ai_self_destruct(c):
    """An AI mech out of weapons (0x10020880) with a top speed (+0x88) picks, unless it jumps (rand(4) != 0, jets):
    rand(2) == 0 flee, else - pilot level 1 only (+0x19e bit 0x20) - manoeuvre 6, a full-throttle charge (0x1001fb90)
    whose end within 20 m sets input +0x43, the self-destruct: 3D editions state 7 for 0x16a ticks (1.99 s) then the
    ordinary death (0x1001a180 -> 0x100174f0(c, 0) -> 0x10016280); DOS at once (0x27785 -> 0x265f0). No message for
    an AI unit. YELL's Jenner (actor 2) disarmed at 12 s, made level 1 without jets (test hook)"""
    env = {'MW2_TEST_DISARM': '12:2:1', 'MW2_START': '330000,262000', 'MW2_START_HEADING': 180, 'MW2_TEST_RNG': '11.9:1'}
    def times(r):
        a = re.search(r'^\s*([\d.]+)s .*\(YELLENS3\) self-destruct \(input \+0x43\)', r.out, re.M)
        b = re.search(r'^\s*([\d.]+)s .*\(YELLENS3\) self-destructs - DESTROYED', r.out, re.M)
        return (float(a.group(1)) if a else None), (float(b.group(1)) if b else None)
    r = c.run(secs=26, env=env)
    t0, t1 = times(r)
    c(t0 is not None and t1 is not None, 'charge ends, self-destruct taken and the Jenner destroyed', '%s / %s' % (t0, t1))
    if t0 is not None and t1 is not None:
        c(1.8 <= t1 - t0 <= 2.2, 'state 7: destroyed 0x16a ticks after input +0x43', '%.1f s' % (t1 - t0))
        c(r.at(t1 + 1.5)['enemies_dead'] == r.before(t0)['enemies_dead'] + 1, 'one more enemy down (a wreck)')
    c('Self-destruct sequence' not in r.out, 'no message for an AI unit')
    # Exercise the DOS controller's charge completion even when another unit
    # takes the next shared random draw. The executable audit checks the choice.
    dos = {'MW2_TEST_DISARM': '7:2:1', 'MW2_TEST_MAN': '7:2:6', 'MW2_TEST_AIM': '2,-1500,0'}
    r2 = c.run('_dos', secs=10, env=dos, dos_look=True)
    d0, d1 = times(r2)
    c(d0 is not None and d1 is not None and abs(d1 - d0) < 0.05, 'DOS: destroyed at once', '%s / %s' % (d0, d1))


@sequence
def eject_view_distance(c):
    """ejection, the DOS look (DOSBox YELLSCN1): from high up the ground is the flat fill alone - objects wholly beyond the
    planet's VIEW far (YELLPLT1 50000 cm) are not drawn (DOS 0x3f500 / 3Dfx 0x1002fba0); without the cull the terrain
    pieces still show; leaving, the picture fades to black over 0x5a steps (DOS 0x28980, ~1.3 s) before the results"""
    def spread(path):
        w, h, px = ppm(path)
        import numpy as np
        a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[int(h * 0.15):int(h * 0.85)].astype(np.int32)
        return int((a.max(axis=(0, 1)) - a.min(axis=(0, 1))).max())   # per channel
    shots = [(UP + 7, 'high')]
    # the DOS end (0x16e80): "Press any key to exit..." once the star is resolved (state 5: 0x38e ticks on) and the
    # radio idle (voice off), a key then ends the mission
    r = c.run(secs=UP + 22, keys=[(UP, 'ctrl+alt+e'), (UP + 12, 'space')], shots=shots, dos_look=True, size='320x200',
              files=voice_off_cfg())
    c(r.at(1)['viewfar'] == 50000, 'VIEW far read from the planet record', 'viewfar %s' % r.at(1).get('viewfar'))
    sp = spread(r.shots['high']) if os.path.exists(r.shots['high']) else -1
    c(0 <= sp <= 12, '7 s after ejecting: the flat ground fill only (DOSBox: 125, 109, 73)', 'colour spread %d' % sp)
    r2 = c.run('_nocull', secs=UP + 8, keys=[(UP, 'ctrl+alt+e')], shots=shots, dos_look=True, size='320x200', env={'MW2_NO_FAR_CULL': '1'})
    def off_fill(path):   # pixels not the flat ground fill (125, 109, 73)
        w, h, px = ppm(path)
        import numpy as np
        a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[int(h * 0.15):int(h * 0.85)].astype(np.int32)
        return int((a != np.array([125, 109, 73])).any(axis=2).sum())
    # (the far terrain is fogged nearly to the fill colour: the DOS fog per polygon, dos_fog_polygon_key - so the control
    # counts the pixels off the fill rather than the colour spread)
    sp2 = off_fill(r2.shots['high']) if os.path.exists(r2.shots['high']) else -1
    c(sp2 > 0, 'without the cull the terrain still shows (the check sees the difference)', 'pixels off the fill %d' % sp2)
    o = next((s for s in r.states if s.get('over') == 1), None)
    t = r.tag('over')
    c(o is not None and t is not None and t['t'] - o['t'] >= 1.0, 'DOS: the exit fade runs before leaving',
      'over at %s, left at %s' % (o and o['t'], t and t['t']))
    c(any(0 < s.get('exitfade', 0) < 1 for s in r.states), 'the fade level passes between 0 and 1')


@sequence
def powerup_windows_clipped(c):
    """shutting down / powering up (0x10021730 / 0x100217f0, 0x10011aa0 / 0x10011b70 -> 0x100017f0): the target display
    and the viewport draw their contents into the moving box - a selected nav point's emblem centred and clipped, the
    rear view at its full scale clipped to the box (DOSBox YELLSCN1: emblem and REAR view inside the squashing boxes);
    a mech target's model only with the mech up (0x100216a2)"""
    yellow = lambda r, g, b: (r > 150) & (g > 110) & (b < 30)   # the emblem (188, 144, 0); the sand has more blue
    box = (0.045, 0.765, 0.19, 0.86)                              # inside the target display's box (1024x768)
    r = c.run(secs=UP + 3, keys=[(UP - 0.75, 'n'), (UP, 's')], shots=[(UP - 0.5, 'up'), (UP + 0.15, 'closing')],
              env={'MW2_VPORT': '1'}, size='1024x768')
    c(r.at(UP - 0.5)['nav'] >= 0, 'a nav point selected', 'nav %d' % r.at(UP - 0.5)['nav'])
    up, cl = count_px(r.shots['up'], yellow, box), count_px(r.shots['closing'], yellow, box)
    c(up > 10, 'the nav emblem in the target display', '%d px' % up)
    c(cl > 10, 'the nav emblem still drawn while the box closes', '%d px' % cl)


@sequence
def standing_wreck_frozen(c):
    """a mech destroyed without its centre torso (head / cockpit, heat, ammunition, self-destruct) stays standing in the
    pose it died in: no ANIM record has a fall sequence (every mech: walk 0, run 1, reverse 2), the death hook at state 4
    entry (0x1000ad40, DOS 0x17280) is an empty stub, and DOSBox (YELL, the Mad Dog self-destructed at full speed) shows
    it mid-stride, one foot raised, ~8 s later. An AI Nova killed by the head walking: only the head goes, the walk key
    stays put; the player's walk key stays put after the self-destruct"""
    r = c.run(secs=19, throttle=0, nostart=True, dump='/0.5',
              env={'MW2_KILL_ACTOR': '0', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_STANDOFF': '30000', 'MW2_TEST_AHIT': '13:0:1:11:40'})
    a, b = r.at(12.0), r.at(12.5)
    c(a.get('k_key', 0) != b.get('k_key', 0), 'the Nova walks before the hit', '%s -> %s' % (a.get('k_key'), b.get('k_key')))
    d = next((s for s in r.states if s.get('k_dead')), None)
    c(d is not None, 'the Nova is destroyed by the head hit')
    if not d:
        return
    e = r.at(d['t'] + 5.5)
    c(e.get('k_gone') == 0x01, 'only the head is gone (the mech stays: no centre torso)', 'gone %#x' % e.get('k_gone', -1))
    c(e.get('k_key') == d.get('k_key') and e.get('k_key', 0) > 0, 'its walk key is frozen at death', '%s -> %s' % (d.get('k_key'), e.get('k_key')))
    r2 = c.run('_player', secs=11, keys=[(0.2, '0'), (3, 'ctrl+alt+x')], nostart=True, dump='/0.5')
    d2 = next((s for s in r2.states if s['dead']), None)
    c(d2 is not None, 'the player self-destructs')
    if not d2:
        return
    w = [s['pkey'] for s in r2.states if s['t'] < d2['t']]
    c(len(set(w)) > 2, 'the player walks before', '%s' % w[-3:])
    e2 = r2.at(d2['t'] + 5.0)
    c(e2.get('pkey') == d2.get('pkey'), "the player's walk key is frozen at death", '%s -> %s' % (d2.get('pkey'), e2.get('pkey')))



# ---------------------------------------------------------------- the Titanium look (the user's Titanium disc files)

def titanium_dir():
    """the Titanium edition's 16-bit files (MW2.PRJ + SKYGND.PAR): the game folder's titanium/, or the test install's"""
    for d in (os.path.join(GAME, 'titanium'), os.path.join(GTEST, 'titanium')):
        if os.path.exists(os.path.join(d, 'MW2.PRJ')) and os.path.exists(os.path.join(d, 'SKYGND.PAR')):
            return os.path.realpath(d)
    return None


def titanium_cfg(name, tdir):
    """a configuration naming the Titanium folder (run() writes the run's own beside it)"""
    p = os.path.join(OUT, name, 'ti.cfg')
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'w') as f:
        f.write('game=%s\nrenderer=enhanced\ntextures=original\ntitanium=%s\n' % (os.path.join(OUT, name, 'game'), tdir))
    return p


def mean_diff(p1, p2, box=(0, 0, 1, 0.45)):
    """mean absolute RGB difference of two shots over box (fractions of the frame); -1 if either is missing"""
    if not (p1 and p2 and os.path.exists(p1) and os.path.exists(p2)):
        return -1
    import numpy as np
    w, h, a = ppm(p1)
    w2, h2, b = ppm(p2)
    if (w, h) != (w2, h2):
        return -1
    x0, y0, x1, y1 = int(box[0] * w), int(box[1] * h), int(box[2] * w), int(box[3] * h)
    A = np.frombuffer(a, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[y0:y1, x0:x1].astype(np.int32)
    B = np.frombuffer(b, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[y0:y1, x0:x1].astype(np.int32)
    return float(np.abs(A - B).mean())


@sequence
def titanium_look_start(c):
    """TEXTURES TITANIUM from the start (CYANSCN1, the ENHANCED renderer): the Titanium archive's textures by name, its
    sky dome, ground and SKYGND.PAR; a different picture from the enhanced mix's (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder (MW2.PRJ + SKYGND.PAR of the Titanium 16-bit build): skipped')
        return
    shots = [(2.5, 'view')]
    r = c.run(secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots,
              env={'MW2_CONFIG': titanium_cfg('titanium_look_start', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'),
                   'MW2_TEXTURES': 'titanium'})
    m = re.search(r'titanium: (\d+) textures from the Titanium archive, (\d+) from', r.out)
    c(m is not None and int(m.group(1)) > 0, 'textures taken from the Titanium archive', m.group(0) if m else 'no titanium line')
    c('no Titanium archive' not in r.out, 'the Titanium archive opens')
    e = c.run('_enh', secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots)
    d = mean_diff(r.shots.get('view'), e.shots.get('view'))
    c(d > 8, 'the sky differs from the enhanced look', 'mean diff %.1f' % d)
    c.note('%s; sky mean diff vs enhanced %.1f' % (m.group(0) if m else '?', d))


@sequence
def titanium_look_switch(c):
    """the in-mission Textures to TITANIUM, the Renderer to 3DFX with them, and the Textures back to ORIGINAL
    (switch_look, MW2_TEST_VIDEO): the look changes live each time; the Titanium sky stays with the 3Dfx renderer (no
    fog: sky= as it is); the simulation goes on (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    shots = [(2.5, 'before'), (4.0, 'titanium'), (5.5, 'ti3dfx'), (7.0, 'after')]   # (the drop has settled by 2.5 s)
    cfg = titanium_cfg('titanium_look_switch', tdir)
    r = c.run(secs=7.5, throttle=0, nostart=True, mission='YELLSCN1', shots=shots,
              env={'MW2_CONFIG': cfg, 'MW2_TEST_VIDEO': '3:titanium,4.5:3dfx,6:original'})
    i1 = r.out.find('video mode: enhanced, textures titanium')
    i2 = r.out.find('video mode: 3dfx, textures titanium')
    i3 = r.out.find('video mode: 3dfx, textures original')
    c(i1 >= 0, 'Textures to titanium (renderer kept)', 'no "video mode: enhanced, textures titanium"')
    c(i2 > i1 >= 0, 'Renderer to 3dfx (textures kept)', 'no "video mode: 3dfx, textures titanium" after it')
    c(i3 > i2 >= 0, 'Textures back to original', 'no "video mode: 3dfx, textures original" after it')
    c(re.search(r'titanium: [1-9]\d* textures from the Titanium archive', r.out) is not None, 'Titanium textures in use')
    # YELL's Titanium sky: sky=64,64,200 under the clouds (the 3D editions' is a pale grey-blue): saturated blue pixels
    blue = [count_px(r.shots.get(k), lambda R, G, B: (B > R + 80) & (B > G + 80), (0, 0, 1, 0.45)) for k in ('before', 'titanium', 'ti3dfx', 'after')]
    c(blue[1] > 2000 and blue[2] > 2000, 'the Titanium sky with both renderers (sky=64,64,200 + clouds)', 'blue pixels %s' % blue)
    c(0 <= blue[0] < 200 and 0 <= blue[3] < 200, 'the original sky before and after', 'blue pixels %s' % blue)
    c(r.last.get('t', 0) >= 7.0, 'the mission runs on through the switches')
    with open(cfg) as f:
        saved = f.read()
    c('renderer=3dfx' in saved and 'textures=original' in saved and 'edition=' not in saved, 'saved as renderer= / textures=', saved)
    c.note('saturated-blue sky pixels before / titanium / 3dfx+titanium / after: %s' % blue)



@sequence
def look_menu_textures(c):
    """the GRAPHICS menu's Textures row (port): Esc, 2 (Graphics), 4 steps Textures to Titanium, 0 accepts - the look
    switches live and is saved; in a DOS mission the row is locked to Original (4 does nothing, no switch); the old
    edition=titanium is read as renderer=enhanced textures=titanium (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    cfg = titanium_cfg('look_menu_textures', tdir)
    keys = [(3, 'esc'), (3.3, '2'), (3.6, '4'), (3.9, '0'), (4.2, 'esc')]
    r = c.run(secs=6, throttle=0, nostart=True, mission='YELLSCN1', keys=keys, shots=[(3.75, 'menu')], env={'MW2_CONFIG': cfg})
    c('video mode: enhanced, textures titanium' in r.out, 'Textures stepped and accepted: the Titanium textures live',
      'no "video mode: enhanced, textures titanium"')
    with open(cfg) as f:
        saved = f.read()
    c('textures=titanium' in saved and 'renderer=enhanced' in saved, 'saved for the next mission', saved)
    preset = c.run('_preset', secs=7, throttle=0, nostart=True, mission='YELLSCN1',
                   keys=[(1, 'esc'), (1.2, '2'), (1.4, '3'), (1.6, 'left'), (1.8, 'left'), (2, '0'), (2.2, 'esc'),
                         (4, 'esc'), (4.2, '2'), (4.4, '3'), (4.6, '0'), (4.8, 'esc')],
                   env={'MW2_CONFIG': titanium_cfg('look_menu_textures_preset', tdir)})
    to_titanium = preset.out.find('video mode: enhanced, textures titanium')
    to_enhanced = preset.out.find('video mode: enhanced, textures original')
    c(0 <= to_titanium < to_enhanced, 'the Renderer row switches to Titanium and back to Enhanced in one flight')
    d = c.run('_dos', secs=6, throttle=0, nostart=True, mission='YELLSCN1', keys=keys, dos_look=True,
              env={'MW2_CONFIG': titanium_cfg('look_menu_textures_dos', tdir), 'MW2_TEXTURES': 'titanium'})
    c('video mode:' not in d.out and 'titanium:' not in d.out, 'DOS: Textures locked to Original', 'a look switch in a DOS mission')
    # the old single look, migrated
    old = os.path.join(OUT, 'look_menu_textures', 'old.cfg')
    with open(old, 'w') as f:
        f.write('game=%s\nedition=titanium\ntitanium=%s\n' % (os.path.join(OUT, 'look_menu_textures', 'game'), tdir))
    m = c.run('_old', secs=6, throttle=0, nostart=True, mission='YELLSCN1', edition='titanium',   # (the old MW2_EDITION too)
              env={'MW2_CONFIG': old, 'MW2_TEST_VIDEO': '3:3dfx'})
    with open(old) as f:
        saved = f.read()
    c('video mode: 3dfx, textures titanium' in m.out, 'edition=titanium: the Titanium textures kept on a renderer switch', m.out[-300:])
    c('renderer=3dfx' in saved and 'textures=titanium' in saved and 'edition=' not in saved, 'migrated to renderer= / textures=', saved)


@sequence
def look_menu_dos_roundtrip(c):
    """The flight's renderer can cross archive families in either direction from Graphics."""
    from PIL import Image

    tdir = titanium_dir()
    dos_install = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    if not tdir or not os.path.isfile(os.path.join(dos_install, 'MW2.PRJ')):
        c.note('DOS or Titanium media unavailable: skipped')
        return

    for dos in (False, True):
        name = 'dos' if dos else 'enhanced'
        folder = os.path.join(OUT, c.name + '_' + name)
        os.makedirs(folder, exist_ok=True)
        cfg = os.path.join(folder, 'look.cfg')
        with open(cfg, 'w') as f:
            f.write(f'game={GAME}\ninstall={dos_install}\ntitanium={tdir}\n'
                    'renderer=enhanced\ntextures=original\n')
        # Digits step the named rows. The first two looks are Enhanced and DOS,
        # and Titanium is last so it can be reached by wrapping to the left.
        menus = [('left', 'left') if dos else (),
                 ('left', 'left') if dos else ('left', 'left', 'left'),
                 ('right',) if dos else ()]
        keys = []
        for start, steps in zip((1, 4, 7), menus):
            sequence = ('esc', '2', '3', *steps, '0', 'esc')
            keys.extend((start + i * 0.2, key) for i, key in enumerate(sequence))
        r = c.run('_' + name, secs=9, throttle=0, nostart=True, dos_look=dos, mission='YELLSCN1',
                  size='640x480', keys=keys, files=voice_off_cfg(),
                  shots=[(2.7, 'first'), (5.7, 'titanium'), (8.7, 'last')], env={'MW2_CONFIG': cfg})
        changed = re.findall(r'^video mode: (\S+), textures (\S+)', r.out, re.M)
        other = 'enhanced' if dos else 'dos'
        c(changed == [(other, 'original'), ('enhanced', 'titanium'), (name, 'original')],
          f'{name} flight switches through all three looks using the menu', str(changed))
        c(r.last.get('now', 0) >= 5000 and not r.last.get('over', 1) and not r.last.get('dead', 1),
          'the flight continues after all three switches')
        blue = count_px(r.shots['titanium'], lambda R, G, B: (B > R + 80) & (B > G + 80), (0, 0, 1, 0.45))
        c(blue > 2000, 'the Titanium scene renders its blue sky', str(blue))
        with Image.open(r.shots['last' if dos else 'first']) as image:
            ground = image.getpixel((570, 300))
        c(ground == (125, 109, 73), 'the DOS view uses the mission VGA ground color', str(ground))
        with open(cfg) as f:
            saved = f.read()
        c(f'renderer={name}\n' in saved and 'textures=original\n' in saved, 'the last look is saved')


def kph_at(r, t0, t1):
    """the cockpit readouts (MW2_KPH_TRACE) between t0 and t1 seconds"""
    return [int(m.group(2)) for m in re.finditer(r'^kph (\d+\.\d+)s (-?\d+) kph', r.out, re.M) if t0 <= float(m.group(1)) <= t1]


@sequence
def top_speed_gravity_dos(c):
    """top speed = walk MP x 105.49 (integer c[0x22], DOS 0x4cd46) / the planet's gravity ratio (DOS 0x26973, no clamp; 3Dfx
    0x100190d0 c[0x22] / g), presets n x 113 / 1024 (0x4684c), readout x 1.5 (0x32085). DOSBox, steady readouts on flat
    ground: ORANSCN1 (Wolf mission 2, 0.6 g) at the start heading 180 - Timber Wolf (TBR00STD, 5 MP) FULL 133 kph, Nova
    (NVA00STD, 6 MP - the mission's default 'Mech) FULL 160 kph; TNJ1SCN1 (1.0 g) Firemoth (FRM00TRN, 10 MP) FULL 160 kph
    at heading 0; the Nova on ORAN (c[0x22] 633 -> 1055, the Firemoth's on 1 g) THROTTLE_8 (7 x 113 / 1024) 124 kph -
    the user's Firemoth reading - and THROTTLE_7 106 kph"""
    for suf, mission, mech, start, key, want in (
            ('_tbr', 'ORANSCN1', 'timbrwlf/tbr00std', None, '0', 133),
            ('_nva', 'ORANSCN1', 'nova/nva00std', None, '0', 160),
            ('_frm', 'TNJ1SCN1', None, '16441,12000', '0', 160),
            ('_frm8', 'TNJ1SCN1', None, '16441,12000', '8', 124),
            ('_nva8', 'ORANSCN1', 'nova/nva00std', None, '8', 124),
            ('_nva7', 'ORANSCN1', 'nova/nva00std', None, '7', 106)):
        env = {'MW2_KPH_TRACE': '1'}
        if start:
            env['MW2_START'] = start
        kw = {'mech': mech} if mech else {}
        r = c.run(suf, secs=10, keys=[(1, key)], dump='/1', nostart=True, mission=mission, env=env, **kw)
        got = kph_at(r, 8.5, 10)
        c(got and min(got) == max(got) == want, '%s %s key %s: %d kph' % (mission, mech or 'FRM00TRN', key, want), str(sorted(set(got))))


@sequence
def kph_readout_jets(c):
    """the readout is the controller's whole velocity (DOS 0x32085 reads +0xf4 / +0xf8 / +0xfc): the directional jets'
    drift counts. DOSBox ORANSCN1 Nova from a standstill, forward jets (GreyHome) held: 60 / 141 / 232 / 298 / 364 / 391
    kph over ~6 s (the port had read 0 - the drift was left out); jumping at FULL: 160 -> 184..193 while rising, back
    toward 160 at the top (the vertical speed counts)"""
    r = c.run(secs=12, hold=[(6, 8, 'home')], dump='/1', nostart=True, mission='ORANSCN1', mech='nova/nva00std',
              env={'MW2_KPH_TRACE': '1'})
    before, during = kph_at(r, 5.5, 6.0), kph_at(r, 6.1, 8.0)
    c(before and max(before) == 0, 'standing: 0 kph', str(before[-3:]))
    c(during and during[-1] > 200, 'forward jets: over 200 kph after 2 s', str(during[::6]))
    c(during and all(b >= a for a, b in zip(during, during[1:])), 'rising while the jets push', str(during[::6]))
    r2 = c.run('_jump', secs=13, keys=[(1, '0')], hold=[(9, 11, 'j')], dump='/1', nostart=True, mission='ORANSCN1',
               mech='nova/nva00std', env={'MW2_KPH_TRACE': '1'})
    k0, k1 = kph_at(r2, 8.0, 8.9), kph_at(r2, 10.0, 11.0)
    c(k0 and min(k0) == max(k0) == 160, 'FULL before the jump: 160 kph', str(sorted(set(k0))))
    c(k1 and max(k1) > 175, 'jumping at FULL: the reading rises (DOS 184..193)', str(k1[::6]))


@sequence
def armour_difficulty_factor(c):
    """The loader's armour factor (engine 0x10041410, DOS 0x4c760), by Combat Variables difficulty (MW2DIF +5) 0 / 1 / 2:
    front and rear armour - not structure - x 4 for the player whatever the difficulty, x 1 / 3 / 4 for another
    alliance's unit (x 3 / 3 / 4 for the player's side). Damage per hit stays the weapon table's +0x30 (medium laser 5).
    The port had loaded the MEK's points as they are, so everything died 3-4 times too fast (user report 6). Timber Wolf
    head 9 armour + 3 structure; YELL's Jenner (actor 2) right leg 9 + 8"""
    def loc(st, key, i):
        return float(st[key].split(',')[i])
    for d, k in ((0, 1), (1, 3), (2, 4)):
        r = c.run('_d%d' % d, secs=6, nostart=True, files={'MW2DIF.CFG': bytes([0, 0, 1, 1, 1, d, 0, 0])},
                  env={'MW2_TEST_WATCH': '1:2', 'MW2_TEST_PHIT': '3:1:23:3', 'MW2_TEST_AHIT': '3:2:7:23:1'})
        a, b = r.at(2.0), r.at(5.0)
        if 'parmor' not in a or 'a_armor' not in a or 'parmor' not in b:
            c(False, 'difficulty %d: state dumps' % d)
            continue
        c(abs(loc(a, 'parmor', 0) - (9 * 4 + 3)) < 0.01, 'difficulty %d: player head 9 x 4 + 3' % d, a['parmor'])
        c(abs(loc(a, 'a_armor', 6) - (9 * k + 8)) < 0.01, 'difficulty %d: enemy right leg 9 x %d + 8' % (d, k), a['a_armor'])
        c(abs(loc(a, 'parmor', 0) - loc(b, 'parmor', 0) - 15) < 0.01, 'difficulty %d: three medium laser hits = 15' % d,
          '%s -> %s' % (a['parmor'], b['parmor']))
        c(abs(loc(a, 'a_armor', 6) - loc(b, 'a_armor', 6) - 5) < 0.01, 'difficulty %d: one medium laser hit = 5' % d,
          '%s -> %s' % (a['a_armor'], b['a_armor']))


@sequence
def walking_contact_damage(c):
    """Ordinary walking does not wear the mech down: CYANSCN1 at FULL for 60 s (slopes, rocks) - collision damage
    (0x10019d84 -> 0x1000c3c0, (v - 3.069) x 0.0501 x 3 every contact frame) lands about once per impact, the impact
    cutting the speed to a quarter (0x1000b5e0); measured 2 contacts, 1.6 points (MW2_DAMAGE_LOG). Guards the
    session-13 removal of the once-per-contact latch (user report 6)"""
    r = c.run(secs=60, throttle=1, twist=0, mission='CYANSCN1', env={'MW2_DAMAGE_LOG': '1'}, dump='/1')
    hits = [float(l.split()[-1]) for l in r.out.splitlines() if l.startswith('damage terrain player') or l.startswith('damage unit player')]
    c(r.last.get('t', 0) >= 59, 'the walk runs 60 s')
    c(len(hits) <= 6 and sum(hits) < 5.0, 'a few contacts, under 5 points in all', '%d contacts, %.2f' % (len(hits), sum(hits)))
    c(all(h < 1.5 for h in hits), 'each contact under 1.5 points at walking speed', str([round(h, 2) for h in hits]))



@sequence
def objectives_dustoff_shown(c):
    """user report: the first campaign mission's "proceed to the dustoff" radio plays but the F12 list never shows the
    dustoff. YELLSCN1 (Wolf mission 1): node 14 (toggle, all of nodes 6 + 7 done) flips the shown flag of node 10
    "Dustoff site: Nav Eta", priority 8 (Return). The engine's list (0x10017b80 -> 0x100176d0) shows the shown nodes by
    priority 1, 2, 4, 0, 8 - the port had listed 1, 2, 0 only (no Tertiary 4, no Return 8). DOSBox YELLSCN1 F12 (node
    10 made visible in a PRJ copy): Primary x2, Secondary, Tertiary, Return"""
    r = c.run(secs=4, nostart=True, throttle=0, mission='YELLSCN1', dump='0.5,3.5', env={'MW2_TEST_NODE_OK': '1:6,1:7'})

    def rows(s):
        return [tuple(int(v) for v in x.split(':')) for x in str(s.get('objs', '')).split(';') if x and x != '-']
    a, b = rows(r.at(0.5)), rows(r.at(3.5))
    c([(n, p) for n, p, _ in a] == [(6, 1), (7, 1), (13, 2), (20, 4)], 'start: Primary x2, Secondary, Tertiary (priority 4)', str(a))
    c(10 not in [n for n, _, _ in a], 'the dustoff hidden at the start', str(a))
    c(len(b) == 5 and b[-1][:2] == (10, 8), 'nodes 6 + 7 done: the dustoff (node 10, Return) listed last', str(b))
    c([st for n, _, st in b if n in (6, 7)] == [5, 5], 'nodes 6 and 7 listed as succeeded', str(b))


@sequence
def autopilot_turn_announced(c):
    """user report: a manual turn switches the autopilot off silently. The engine (0x1001a480..0x1001a4fc) turns a
    leg-turn input with the autopilot on into the TOGGLE_AUTOPILOT request: off, and message 0x1d suffix 2 - "Autopilot"
    (voice 65) "disengaged" (84), as the key; the HUD's "AUTOPILOT" (0x100183d0, while +0xbc is 1 / 2) goes. DOSBox
    YELLSCN1: a, then Left held -> "Autopilot disengaged." and the AUTOPILOT text gone"""
    r = c.run(secs=15, keys=[(UP, '0'), (UP + 0.5, 'a')], hold=[(13, 13.5, 'left')], shots=[(12.5, 'on'), (14.5, 'off')],
              size='640x400')
    c(r.at(12.5)['autopilot'] == 1 and r.at(13.7)['autopilot'] == 0, 'engaged, then off after the turn')
    m = re.search(r'MSGV now=(\d+) voice=65 Autopilot disengaged\.', r.out)
    c(m is not None and 12900 <= int(m.group(1)) <= 13700, '"Autopilot disengaged." (voice 65) at the turn', m.group(0) if m else 'none')
    box = (0.15, 0.92, 0.36, 0.99)   # "AUTOPILOT" at (110, 456) of the 640 x 480 layout
    g = lambda R, G, B: (G > 140) & (R < 120) & (B < 120)
    on, off = count_px(r.shots.get('on'), g, box), count_px(r.shots.get('off'), g, box)
    c(on > 30 and off < on / 4, 'the HUD "AUTOPILOT" shown while engaged, gone after', 'green px %d -> %d' % (on, off))


@sequence
def restart_powerup_sound(c):
    """user report: a manual restart (s, s) played only the online beep. The restart takes the player through state
    0 -> 1 again (0x1001adf0 "Powering up..." -> 0x1001ab71), which plays MECTURX2 0xf7 at the mech as at the mission
    start; MECBSYRX 0xce when online. DOSBox YELLSCN1 (SB16 capture): BET11_1 at the shutdown, MECTURX2 0.1 s after the
    restart key, MECBSYRX 6.4 s later"""
    r = c.run(secs=22, keys=[(10, 's'), (13, 's')], env={'MW2_SFX_LOG': '1'})
    t_up = r.msg_time('Powering up')
    if not c(t_up is not None, 'restarted ("Powering up...")'):
        return
    snd = [(float(t) * 1000.0, int(i)) for t, i in re.findall(r'SFXLOG (-?[\d.]+) snd (\d+)', r.out)]
    c(any(i == 247 and abs(t - t_up) < 150 for t, i in snd), 'MECTURX2 (0xf7) at the restart', str([x for x in snd if x[0] > 9000]))
    c(any(i == 206 and t_up + 4000 < t < t_up + 9000 for t, i in snd), 'MECBSYRX (0xce) once back online')
    c(not any(i == 247 and 9500 < t < t_up - 150 for t, i in snd), 'no MECTURX2 at the shutdown')


@sequence
def shell_music_after_mission(c):
    """user report: the training menu's music did not resume after a training mission. The original's shell restarts
    after the simulation ("mw2shell sim", 0x36700) on the saved screen with nothing playing and applies that screen's
    music: training 14 (Falcon 0x29), Instant Action 7 (0x23) start again (the debriefing, 0 = no change, stays silent).
    TEST ONLY hooks: MW2_SHELL_TRAIN / MW2_SHELL_CLICKS launch, MW2_SIM a no-op, MW2_SHELL_MUSICLOG"""
    shell = os.path.join(REPO, 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    os.makedirs(os.path.join(OUT, c.name), exist_ok=True)
    gd = install_dir(c.name, None)
    if not os.path.exists(os.path.join(gd, 'mt32')) and not os.path.exists(os.path.join(gd, 'ultrasnd')):
        c.note('no mt32/ or ultrasnd/ in the test game folder: skipped')
        return
    with open(os.path.join(OUT, c.name, 'mw2port.cfg'), 'w') as f:
        f.write('game=%s\nedition=enhanced\n' % gd)
    for scr, extra, label in (('14', {'MW2_SHELL_CLAN': '1', 'MW2_SHELL_TRAIN': '1'}, 'training'),
                              ('7', {'MW2_SHELL_CLICKS': '0'}, 'Instant Action')):
        e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
        e.update({**HEADLESS, 'MW2_CONFIG': os.path.join(OUT, c.name, 'mw2port.cfg'),
                  'MW2_SAVE_DIR': gd, 'MW2_SHELL_SCREEN': scr, 'MW2_SHELL_FRAMES': '3', 'MW2_SHELL_MUSICLOG': '1',
                  'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'shell%s.ppm' % scr), 'MW2_SIM': 'echo %s'})
        e.update(extra)
        try:
            p = subprocess.run([shell], env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
            out = p.stdout.decode('latin-1')
        except subprocess.TimeoutExpired:
            c(False, '%s: shell run timed out' % label)
            continue
        with open(os.path.join(OUT, c.name, 'log%s.txt' % scr), 'w') as f:
            f.write(out)
        ev = re.findall(r'music: (start entry \d+|stop \(mission\))', out)
        c(len(ev) >= 3 and ev[0].startswith('start') and ev[1] == 'stop (mission)' and ev[2] == ev[0],
          '%s: the screen\'s song stops for the mission and starts again on return' % label, str(ev))


# ---------------------------------------------------------------- walk animation: stopping comes to rest

@sequence
def idle_mech_rests(c):
    """user report (training): Keating's mech "doesn't seem to rest properly.. he gets caught in a mid stride when just
    sitting there". The key player (engine 0x1000dec0) with the gait code's request (0x1000b3a0: c[0x13] at most 1/32 of
    full over the stop level -> sequence -1, gait 0): the stride runs on to the sequence's end key (flag 0x400 - walk key
    11, reached from the run through key 15 flag 0x100 -> walk 6) and the keys sum back to the standing pose; the port had
    stopped advancing the keys when the ground speed fell under 1 cm/s. TNJ1: the instructor (actor 1) stands until
    ~25 s, walks / runs to ~50 s and stops: at rest by ~55 s and held. The player: full throttle 3.5 s, stop -> the
    standing pose within 3 s. (Dead mechs still keep their pose: standing_wreck_frozen)"""
    REST = (0.0, 12.0, 32.0)   # every mech's ANIM: walk 0-11, run 12-19, reverse 20-31 -> rest at key 0 / 12 / 32
    r = c.run('_tnj1', secs=62, throttle=0, mission='TNJ1SCN1', dump='/1', env={'MW2_WATCH_ACTOR': '1'})
    s0, w = r.at(20.0), r.span(30.0, 45.0)
    c(s0.get('w_key') == 0.0 and s0.get('w_on') == 0, 'TNJ1: the instructor stands at first', 'key %s on %s' % (s0.get('w_key'), s0.get('w_on')))
    c(len(set(x.get('w_key') for x in w)) > 5 and max(x.get('w_thr', 0) for x in w) > 0.5, 'TNJ1: he walks (keys move)',
      'keys %s' % [x.get('w_key') for x in w][:6])
    stop = next((x for x in r.states if x['t'] > 30 and x.get('w_thr', 1) <= 1 / 32.0), None)
    c(stop is not None, 'TNJ1: he stops (throttle back to the stop level)')
    if not stop:
        return
    end = r.span(stop['t'] + 4.0, 62.0)
    c(end and all(x.get('w_key') in REST and x.get('w_on') == 0 for x in end), 'TNJ1: within 4 s of stopping he stands in the rest pose, nothing playing',
      'stop at %.1f s; keys after %s' % (stop['t'], sorted(set(x.get('w_key') for x in end))))
    c(end and len(set((x.get('w_x'), x.get('w_z')) for x in end)) == 1, 'TNJ1: and stays put')
    # YELLSCN1 drops the player from 25 m (on the ground at ~2.3 s) and the keys hold while airborne
    # (walk_keys_hold_airborne): the throttle after touch-down
    r2 = c.run('_player', secs=11.5, keys=[(3.0, '0'), (6.5, '1')], nostart=True, dump='/0.25')
    mid = r2.at(6.5)
    c(mid.get('pkey') not in REST, 'player: mid-stride when the stop is pressed', 'key %s' % mid.get('pkey'))
    tail = r2.span(9.5, 11.5)
    c(tail and all(x.get('pkey') == 12.0 for x in tail), "player: the walk ends at its last key (11) -> the standing pose within 3 s",
      'keys %s' % sorted(set(x.get('pkey') for x in tail)))
    moved = [x['pkey'] for x in r2.span(6.5, 9.5)]
    c(len(set(moved)) > 4, 'player: the stride finishes (keys move after the stop)', '%s' % moved[:8])


# ---------------------------------------------------------------- AI aim: the eye ray and the aim range servos

@sequence
def ai_aim_eye_ray(c):
    """AI aim (engine 0x10043cc0 -> 0x10044810 / 0x100448e0, DOS 0x52766 -> 0x53190 / 0x53250): each AI projectile as it
    leaves casts the aim ray from the EYE (unit +0x44, the EYEO node as posed - lagged twist; no torso sway: the controller
    sets the torso's rotation every frame) along the eye's world yaw and the controller's lagged pitch; a unit struck sets the range +0xb0 (2000 at the least), else it keeps its
    value, drifting to 50000 (servo +0xa8, tau 20 s); +0xa0 follows it (tau 0.2 s) and the shot heads from its mount for the
    point at +0xa0 on the ray. The player in the cockpit view is struck on the cockpit set (LOD 4, 0x100267d0): TW5_HEAD,
    arms, legs. AQUASCN1, Timber Wolf standing: hits land where the eye ray meets the head (9-12 m up), not on the
    centre (the port had aimed every shot at the target's centre); DOSBox HTAL: CT / RT front only, the arms and legs
    only the area damage (0x10046700) of one explosion"""
    r = c.run(secs=45, throttle=0, twist=0, mission='AQUASCN1', dump='/1', env={'MW2_AI_AIM_TRACE': '1'})
    aim, hits, last = [], [], {}
    for l in r.out.splitlines():
        f = l.split()
        if l.startswith('aiaim ') and len(f) >= 24:
            t, a = float(f[1]), int(f[3])
            aim.append(dict(t=t, a=a, hit=int(f[7]), dist=float(f[9]), rng=int(f[11]), conv=float(f[13]),
                            yaw=float(f[19]), body=float(f[21]), gap=t - last.get(a, -9)))
            last[a] = t
        elif l.startswith('plhit ') and len(f) >= 13:
            hits.append(dict(t=float(f[1]), group=int(f[7]), up=float(f[11])))
    c(len(aim) >= 20, 'the AI fires (aim ray cast per projectile)', '%d projectiles' % len(aim))
    conv_ok = [x for x in aim if x['hit'] and x['gap'] >= 0.25]
    c(conv_ok and all(abs(x['conv'] - max(2000.0, int(x['dist']))) <= 1.0 for x in conv_ok),
      'a struck unit sets the range and the convergence follows (0.2 s servo)',
      '%s' % [(x['dist'], x['conv']) for x in conv_ok if abs(x['conv'] - max(2000.0, int(x['dist']))) > 1.0][:4])
    c(all(x['conv'] < 149000 for x in aim), 'nothing struck: the range keeps its value (never the ray\'s 150000)')
    # within 0.3 deg: the hip nodes below the torso carry their gait-change offsets (walk_run_carried_offset) - 0.11 here
    c(all(abs(x['yaw'] - x['body']) < 0.3 for x in aim),
      'the eye ray along the legs + lagged twist: the walk\'s rotation keys on the torso never add up (0x1001a180 sets its '
      'rotation every frame; Gargoyle +-4 deg yaw)', '%s' % [(x['t'], x['yaw'], x['body']) for x in aim if abs(x['yaw'] - x['body']) >= 0.3][:4])
    c(len(hits) >= 8, 'the AI hits the player', '%d hits' % len(hits))
    # (the shooters' level of detail - their eye node - follows the view's size since v1.1.29, as the engine's camera
    # +0xa0: at this window a hit can land a few cm under 9 m)
    c(hits and all(x['group'] == 3 and 880 <= x['up'] <= 1250 for x in hits),
      'every hit on the cockpit set\'s head at the eye ray\'s height (not the centre ~5.5 m)',
      '%s' % [(x['group'], x['up']) for x in hits if not (x['group'] == 3 and 880 <= x['up'] <= 1250)][:5])


@sequence
def ct_hit_spread_by_edition(c):
    """a CT hit is spread over the side torsos: the 3D editions rand(3) -> LT / CT / RT (0x10017264), DOS rand(2) -> 2 / 3
    only (MW2.EXE 0x263c8). DOSBox AQUASCN1 H T A L: one side torso and the CT take every hit, the other side none.
    40 medium laser hits on location 3 (front armour x 4: LT / RT 116, CT 167 with structure)"""
    def loc(st, i):
        return float(st['parmor'].split(',')[i])
    for ed, three in (('enhanced', True), ('dos', False)):
        r = c.run('_' + ed, secs=6, nostart=True, env={'MW2_EDITION': ed, 'MW2_TEST_PHIT': '3:3:23:40'})
        a, b = r.at(2.0), r.at(5.0)
        lost = [loc(a, i) - loc(b, i) for i in (1, 2, 3)]
        c(lost[0] > 0 and lost[1] > 0, '%s: locations 2 and 3 take damage' % ed, '%s' % lost)
        c((lost[2] > 0) == three, '%s: location 4 %s' % (ed, 'too' if three else 'untouched'), '%s' % lost)


@sequence
def splash_area_damage(c):
    """area damage (0x10046490 -> 0x10046700): a live effect of a damaging type (0x1025b180: missile / PPC hits, death
    explosions ...) gives every unit within its contact radius + the effect's radius ticks / 256 on locations 2-8 and
    half that on the head, each frame - the DOSBox AQUASCN1 H T A L shows every bar, legs and head too, taking a sliver
    after a PPC hit. Combat Variables SPLASH DAMAGE (MW2DIF +2) off: none"""
    for sp in (1, 0):
        r = c.run('_%d' % sp, secs=60, throttle=0, twist=0, mission='AQUASCN1', dump='/2', env={'MW2_DAMAGE_LOG': '1'},
                  files={'MW2DIF.CFG': bytes([0, 0, sp, 1, 1, 1, 0, 0])})
        area = [l.split() for l in r.out.splitlines() if l.startswith('damage area player')]
        if sp:
            locs = set(int(f[5]) for f in area)
            c(locs == set(range(1, 9)), 'splash on: every location takes area damage', '%s' % sorted(locs))
            h = [float(f[-1]) for f in area if f[5] == '1']
            o = [float(f[-1]) for f in area if f[5] == '7']
            c(h and o and abs(sum(h) * 2 - sum(o)) < 0.05 * sum(o) + 0.01, 'the head half the others', '%.3f / %.3f' % (sum(h), sum(o)))
        else:
            c(not area, 'splash off: none', '%d lines' % len(area))



# ---------------------------------------------------------------- mech-mech contact while walking: sliding round

@sequence
def dos_training_instructor_releases_target(c):
    """TNJ1: the instructor acquires the player, chooses the recorded flank, and then returns to idle."""
    r = c.run(secs=10, throttle=0, mission='TNJ1SCN1', dos_look=True, env={'MW2_AI_TRACE': '1'})
    states = [(float(t), state, int(man)) for t, state, man in
              re.findall(r'^ai ([\d.]+)s actor 1 (\S+) man (-?\d+)', r.out, re.M)]
    opening = [(state, man) for t, state, man in states if 1 <= t < 5]
    after_order = [state for t, state, _ in states if 8.2 <= t < 10]
    c(opening and all(state == 'attack' and man == 1 for state, man in opening),
      'the neutral instructor acquires the player and chooses the DOS flank', str(opening))
    c(after_order and all(state == 'idle' for state in after_order), 'the next scripted order clears the attack',
      str(after_order))


def training_slide(c, mission, instructor, fps, dos=True, hold=False):
    # DOSBox's recorded run applied full throttle at tick 1750, after the opening instructor order.
    env = {'MW2_TEST_FPS': fps, 'MW2_TEST_WATCH': '0:%d' % instructor}
    if hold:
        env['MW2_TEST_HOLD_ACTOR'] = instructor
    r = c.run('_%s_%s' % (fps, 'dos' if dos else '3d'), secs=25, keys=[(9.6, '0')], mission=mission,
              dump='/0.015', env=env, dos_look=dos)
    contacts = [state for state in r.states if state['contact'] == instructor]
    c(contacts, '%s fps: the player contacts the instructor' % fps)
    return r, contacts


@sequence
def tnj1_slide_round_instructor(c):
    """TNJ1: the Firemoth slides left and the instructor recoils as in the DOSBox contact trace."""
    tnj1_slide(c, 30)
    with open(os.path.join(HERE, 'tnj1_dos_frame_ticks.txt')) as f:
        frame_ticks = f.read()
    replay = c.run(suffix='_dos_schedule', secs=14, keys=[(1750.25 / 182, '0')], mission='TNJ1SCN1',
                   dos_look=True, dump='/0.001', env={'MW2_TEST_FRAME_TICKS': frame_ticks, 'MW2_WATCH_ACTOR': '1'})
    # Both positions were captured at the end of movement (0x275b0), after the first contacts.
    state = next((s for s in replay.states if s['now'] * 182 // 1000 == 2411), {})
    xy = tuple(state.get(key) for key in ('x', 'z', 'w_x', 'w_z'))
    c(xy == (16680, 8734, 16952, 9757), 'the recorded DOS slide and recoil positions match to the centimetre', str(xy))


def tnj1_slide(c, fps):
    r, contacts = training_slide(c, 'TNJ1SCN1', 1, fps)
    if not contacts:
        return
    first, last = contacts[0], contacts[-1]
    start, finish = r.at(9.6), r.at(24)
    duration = last['t'] - first['t']
    c(16802 < start['a_x'] < 17000 and abs(start['a_z'] - 9500) < 100,
      '%s fps: the instructor takes a short step west before contact' % fps, str((start['a_x'], start['a_z'])))
    c(11.3 < first['t'] < 11.9 and 4.5 <= duration <= 8.0,
      '%s fps: repeated contacts while passing the instructor' % fps, '%.2f..%.2f' % (first['t'], last['t']))
    distances = [math.hypot(state['x'] - state['a_x'], state['z'] - state['a_z']) for state in contacts]
    # The DOSBox trace reaches 1150.5 cm after a contact. The two units move in
    # sequence, and the final positions can exceed the nominal contact radius.
    c(min(distances) >= 900 and max(distances) <= 1155,
      '%s fps: each rebound ends near the moving instructor’s contact surface' % fps,
      '%.0f..%.0f cm' % (min(distances), max(distances)))
    c(last['x'] < first['x'] - 350 and last['a_z'] > first['a_z'] + 450,
      '%s fps: the player moves left and the instructor recoils north' % fps,
      'player x %d -> %d, instructor z %d -> %d' % (first['x'], last['x'], first['a_z'], last['a_z']))
    c(finish['kmh'] > 100 and finish['z'] > finish['a_z'] + 5000 and abs(finish['heading']) < 0.1,
      '%s fps: the player continues straight at full speed' % fps, str((finish['kmh'], finish['z'], finish['heading'])))
    c(start['parmor'] == finish['parmor'], '%s fps: the slide does no armour damage' % fps,
      '%s -> %s' % (start['parmor'], finish['parmor']))
    return duration, finish['x']


@sequence
def tnj1_slide_frame_rates(c):
    """High refresh displays share the 30 Hz DOS game update for both participants."""
    outcomes = [tnj1_slide(c, fps) for fps in (30, 60, 120, 144)]
    if all(outcomes):
        durations, final_x = zip(*outcomes)
        c(max(durations) - min(durations) <= 2.0 and max(final_x) - min(final_x) < 150,
          'the same side and comparable contact duration at 30, 60, 120 and 144 Hz', str(outcomes))


@sequence
def dos_quick_trigger_repress(c):
    """A release and second press between simulation updates still fires a ready non-repeating weapon."""
    r = c.run(secs=5, throttle=0, nostart=True, dos_look=True, mech='warhawk/whk00std',
              dump='1,3.9,4.3,5', hold=[(0.2, 4.009, 'numlock'), (4.018, 4.4, 'numlock')],
              env={'MW2_TEST_FPS': 144, 'MW2_GROUPS': '2:1,2,3,4,5,6,7,8,9', 'MW2_TEST_PASSIVE': 1})
    ready = str(r.at(3.9).get('weapons', '')).split(';')[0]
    c(ready.startswith('21:1:') and r.at(3.9).get('fired') == 1, 'the PPC has cycled while the first press is held', ready)
    c(r.last.get('fired') == 2, 'the quick second press starts another PPC volley', str(r.last.get('fired')))


@sequence
def tnj4_wall_slide(c):
    """walking into a wall at an angle (TNJ4's S_1BQDAS, a type 0 box, its south face z 166195; the Firemoth at FULL,
    heading -18.5, 18.5 degrees off head-on - DOSBox's run). The engine's world hit (0x1000b5e0): the move's segment
    (centre to centre + R) ends at the face; the touching point is that hit less R along the move - BEHIND the start
    when the face is nearer than R; the position + r x untravelled x 0.25 (0x10247148), r = d - 2 (d . n) n, the
    velocity the whole vector r x |v| x -0.25 (0x10247144), restored at 1/45 a tick (0x10019310), the next moves hit
    again: the mech creeps west along the face. DOSBox (TNJ4, heading -18.5, ~28 fps by its video's distinct frames):
    the Beta readout 222 -> 213 m in ~38 s = ~60 cm/s along the face; the port ~70 cm/s at 30 fps (the touching point
    found by halving the move - never behind the start - had given ~28 with the whole vector, so the port had kept the
    velocity along the heading: ~40 here). The engine's slide is per frame; the port's 1/30 s contact steps give the
    same speed at 60 and 144 fps (MW2_TEST_FPS)"""
    speeds = []
    for fps in (30, 60, 144):
        env = {'MW2_START': '-143500,163000', 'MW2_START_HEADING': -18.5}
        if fps != 30:
            env['MW2_TEST_FPS'] = fps
        r = c.run(suffix='' if fps == 30 else '_%d' % fps, secs=26, throttle=1, mission='TNJ4SCN1', dump='/0.5', env=env)
        hit = next((s['t'] for s in r.span(7.0, 26.0) if s['kmh'] < 30), None)
        c(hit is not None and hit < 12, '%d fps: stopped at the wall' % fps, 'kmh %s' % [round(s['kmh']) for s in r.span(7.0, 12.0)])
        if hit is None:
            continue
        seg = r.span(hit + 1.0, hit + 15.0)
        zs = [s['z'] for s in seg]
        c(max(zs) - min(zs) < 60 and max(zs) < 165800, '%d fps: along the face (z steady, outside the box)' % fps, '%d..%d' % (min(zs), max(zs)))
        a, b = r.at(hit + 1.0), r.at(hit + 15.0)
        v = (a['x'] - b['x']) / 14.0
        speeds.append(v)
        c(all(q['x'] <= p['x'] for p, q in zip(seg, seg[1:])), '%d fps: never back east' % fps, str([q['x'] for q in seg[:8]]))
        c(50 <= v <= 90, '%d fps: slides west along it at ~70 cm/s (DOSBox ~60)' % fps, '%.1f cm/s' % v)
    c(len(speeds) == 3 and max(speeds) - min(speeds) <= 0.15 * max(speeds), 'the same speed at 30 / 60 / 144 fps', str(speeds))

@sequence
def aqua_time_to_death(c):
    """AQUASCN1, the player's Timber Wolf standing (DOS edition: a CT hit goes to RT / CT, rand(2)): the two attackers
    (Gargoyle, Stormcrow) open fire from ~650 m and kill it in DOS-like time. The engine's controller (0x1001a180 ->
    0x1000f990 -> 0x1002f070 / 0x1000f8f0) sets the torso node's (the first THNG node) whole local rotation every frame -
    pitch, twist, roll 0 - so the walk's relative rotation keys on it (0x1000dec0 -> 0x1000f9d0; the Gargoyle's +-4 deg
    yaw) never add up and the AI's eye ray (0x10044950: the eye node's world yaw) points along legs + lagged twist.
    The AI fires through its trigger (controller +0x25): the weapon step (0x100437a0, run before the AI by 0x1001a180)
    fires the selected weapon on the press only and on the release moves the selection on (0x10043f80 with 0; DOS
    0x52080 -> 0x528b0), so an AI fires its weapons in turn - the Stormcrow's UAC/20 one shot in every ~8, not every
    decision (the port had kept the weapon that fired selected: the Stormcrow emptied its 10 UAC rounds within ~10 s of
    reaching 400 m and the player died at ~30 s in 9 of 12 seeds). DOSBox (19 runs): death 25-59.4 s (median 45.5), one
    alive at 90 s; the Stormcrow's UAC sound (MECACAN1) 0-4 times before the player's death (4 video captures).
    The DOSBox runs fly the install's USERSTAR.BWD mech - a MAD DOG MDG00STD (weapon list LPLAS / MPLAS / LRM20, the
    H T A L lengths), not the Timber Wolf the port had been compared with - and DOSBox's game clock runs slow when the
    host is busy (2026-10-20: AQUA, AIs held still, the player at 114 kph readout = 21.2 m/s covered 17.8 m per wall
    second, k 0.84; 0.93-0.95 on a quieter host), so wall times overstate the game time. 8 runs timed by the
    Stormcrow's approach (25.7 m/s game, c22 / g like the player's): death 28.6-87.1 game s, median 41; side torso gone
    ~26 s, CT front armour gone ~33 s (port ~25 / ~30); armour lost by 15 / 21 / 27 s 8 / 70 / 178 (port 16 / 75 / 162).
    Port (Mad Dog, seeds 1-24): 25-52 s, median 32 - the last CT structure lasts ~1 s against DOS ~6 s (open).
    2026-10-21 (DOSBox ZMBV captures, emulated = game time; H T A L read per frame): 12 more runs 29.4-77.5 s, median 45;
    up to ~20 s the H T A L matches the port; with the player's armour x 10 (patched copy, 0x4c7bf) the total armour
    lost matches too (30 / 40 / 50 s: DOS median 238 / 305 / 367, port 262 / 316 / 365), but the port's CT + RT take
    more in 20-25 s (72 against 43 points) and, with the Gargoyle's PPC / pulse lasers out of range in both, the
    Stormcrow's lasers do about twice DOS's damage from 25 s on (by 40 s 147 against 68; UAC/20 shots alike).
    The cause (2026-10-21, DOSBox with the Gargoyle disarmed - its MEK's ER lasers retyped to ER PPCs and the ER PPC /
    pulse laser ranges 0 in a copy; the Stormcrow's ER ML given the cannon sound to count its shots): DOS fires the ER
    ML from ~505 m (21 s, as the port) but those shots miss - the first laser hits come at ~24-29 s (350-400 m); the
    weapon step (0x100437a0) spawns a projectile (0x10043cc0) with life = table +0x4c less slot +0x10, the volley
    timer before the frame's ticks (~54 of an interval-60 laser's 60 at 30 fps): the ER ML reaches ~358 m, not 509 m
    (DOS: ~380 m at its 8-22 fps). Port, the timer kept (seeds 1-24): 24.3-76.5 s, median 43 (was 32); 4 of 24 by 30 s
    (DOSBox 2 of 20; 12 runs 29.4-77.5 s, median 45)"""
    # The first player damage call (0x26270) in the stationary DOS run was at tick 2887.
    # Reuse its frame boundaries (0x275b0) because the cadence changes weapon selection and projectile travel.
    with open(os.path.join(HERE, 'aqua_dos_frame_ticks.txt')) as f:
        frame_ticks = f.read()
    recorded = c.run(suffix='_dos_schedule', secs=18, throttle=0, twist=0, mission='AQUASCN1', dos_look=True,
                     mech='maddog/mdg00std', env={'MW2_AI_AIM_TRACE': '1', 'MW2_TEST_FRAME_TICKS': frame_ticks})
    first_hit = next((float(l.split()[1]) for l in recorded.out.splitlines() if l.startswith('plhit ')), None)
    c(first_hit is not None and abs(first_hit - 2887 / 182) <= 0.02,
      'first player hit within 0.02 s of the recorded DOS hit', str(first_hit))
    ttd, uac, flight_checks, long_shots = [], [], [], []
    # The DOS stream starts at the same index each mission. Frame cadence changes when each unit draws from it.
    for fps in (12, 14, 16, 18, 24, 30):
        r = c.run(suffix='_%d' % fps, secs=90, throttle=0, twist=0, mission='AQUASCN1', dos_look=True, dump='/1',
                  mech='maddog/mdg00std', env={'MW2_AI_AIM_TRACE': '1', 'MW2_TEST_FPS': fps})
        dead = [s['t'] for s in r.states if s.get('dead')]
        ttd.append(dead[0] if dead else 999.0)
        end = dead[0] if dead else 90.0
        aim = [l.split() for l in r.out.splitlines() if l.startswith('aiaim ')]
        # the Stormcrow (actor 1): UAC/20 (weapon 19) and ER medium lasers (23) leaving before the player's death
        e45 = min(end, 45.0)   # DOSBox counted 0-4 UAC sounds before deaths at ~25-60 s
        uac.append((sum(1 for f in aim if f[3] == '1' and f[5] == '19' and float(f[1]) < e45),
                    sum(1 for f in aim if f[3] == '1' and f[5] == '23' and float(f[1]) < e45)))
        # Match each hit to its own projectile since several shots can be in flight.
        ml = [(float(f[1]), math.hypot(float(f[15]) - 127500.0, float(f[17]) - 57000.0) / 100.0) for f in aim
              if f[3] == '1' and f[5] == '23']
        launches = {}
        for l in r.out.splitlines():
            if l.startswith('aishot '):
                f = l.split()
                if f[3] == '1' and f[5] == '23':
                    launches[f[1]] = int(f[7])
            if l.startswith('plhit '):
                f = l.split()
                if f[3] == '1' and f[5] == '23':
                    carry = launches[f[-1]]
                    flight = int(f[-3])
                    frame_ticks = math.ceil(182 * math.ceil(1000 / fps) / 1000)
                    # The original checks impact before expiry on the final frame (0x5091c).
                    limit = 182 - carry + frame_ticks - 1
                    flight_checks.append((flight, limit, carry, frame_ticks))
        long_shots.extend(d for t, d in ml if t < 23.0)
        if fps != 18:
            continue
        pre = r.before((dead[0] if dead else 90.0) - 1.0)
        arm = [float(x) for x in str(pre.get('parmor', '')).split(',') if x]
        full = [float(x) for x in str(r.at(1.0).get('parmor', '')).split(',') if x]
        c(len(arm) == 8 and len(full) == 8 and all(a < f for a, f in zip(arm, full)),
          'every location has lost a little (area damage of the PPC impacts, 0x10046700)', '%s -> %s' % (full, arm))
        by_hit = 'PLAYER DESTROYED' in r.out   # else a critical (ammunition, engine) ended it with armour left
        # DOSBox H T A L: one side torso and the CT take every hit, the other side torso none - every shot enters the
        # torso piece's sphere first (group 3), DOS spreads it to RT / CT (rand(2)); the rest takes only the area damage
        c(not by_hit or (len(arm) == 8 and arm[1] < full[1] * 0.5 and arm[2] < full[2] * 0.5 and
                         all(arm[k] > full[k] * 0.75 for k in (3, 6, 7)) and all(arm[k] > full[k] * 0.4 for k in (4, 5))),
          'RT and CT shot down, LT / legs only grazed by area damage, the arms a few hits close in (DOS: CT hits to RT / CT;'
          ' DOSBox: arm hits within ~200 m)', '%s' % arm)
        c(by_hit or (len(arm) == 8 and arm[2] < full[2]), 'a critical ended it: the CT armour struck', '%s' % arm)
        c(aim and all(abs(float(f[19]) - float(f[21])) < 0.3 for f in aim), 'every AI aim ray along legs + lagged twist (no torso sway; the hips\' carried offsets)')
    outside = [(flight, limit, carry, ticks) for flight, limit, carry, ticks in flight_checks
               if flight > limit or not 60 - ticks <= carry < 60]
    c(flight_checks and not outside, 'each ER ML hit respects its DOS carry and final-frame lifetime', str(outside))
    c(long_shots and max(long_shots) >= 450.0, 'the Stormcrow fires early ER ML shots from beyond 450 m',
      'farthest %.0f m' % max(long_shots or [0]))
    # DOSBox produced a run that was still alive at the 90 s cutoff. Keep the median and early-death checks below.
    c(sum(22.0 <= t <= 90.0 for t in ttd) >= len(ttd) - 1 and all(t >= 22.0 for t in ttd),
      'all but at most one run ends within the DOSBox window', '%s' % ttd)
    st = sorted(ttd)
    c(32.0 <= (st[2] + st[3]) / 2.0 <= 52.0,
      'the median across frame rates is near DOSBox’s 41–45 s', str(ttd))
    c(sum(1 for t in ttd if t <= 30.0) <= 2, 'few early deaths (DOSBox 2 of 20 by 30 s)', '%s' % ttd)
    c(all(u <= 6 and u < m for u, m in uac),
      'the Stormcrow fires its weapons in turn: few UAC/20 rounds by 45 s (DOSBox 0-4 sounds), lasers outnumber them',
      '(uac, ermlas) %s' % uac)


@sequence
def death_explosion_area_damage(c):
    """a mech's death explosion (0x1001be40, the first: effect 0x0d at the unit, 0x10045c30) is a damaging effect type
    (0x1025b180): every unit within its contact radius + the effect's radius (0x0d: 19 m) takes ticks / 256 on every
    location for its 579 ticks (0x10046490 -> 0x10046700) - the port had shown it without the damage. AQUASCN1, the
    player 12 m / 25 m from the Gargoyle's start, every enemy destroyed at 3 s"""
    for dx, near in ((1200, True), (2500, False)):
        r = c.run('_%d' % dx, secs=8, throttle=0, twist=0, mission='AQUASCN1', dump='/1', nostart=True, edition='dos',
                  env={'MW2_DAMAGE_LOG': '1', 'MW2_START': '%d,-20000' % (110000 + dx), 'MW2_TEST_KILL_ALL': '3:0'})
        area = [l.split() for l in r.out.splitlines() if l.startswith('damage area player')]
        if near:
            c(set(int(f[5]) for f in area) == set(range(1, 9)), '12 m: area damage on every location', '%d lines' % len(area))
            h = sum(float(f[-1]) for f in area if f[5] == '1')
            c(0.5 <= h <= 2.0, '12 m: the head ~579 / 1024 (DOS edition, MW2.EXE 0x517c0: a quarter of 579 ticks / 256 - the 3D editions half; more from the wreck\'s later blasts and its ammunition'
              ' cooking off - the wreck takes the area damage too, x 2 in state 4)', '%.3f' % h)
        else:
            c(not area, '25 m: outside (19.1 + 5.45 m)', '%d lines' % len(area))


@sequence
def walk_into_structure(c):
    """walking into a destructible structure damages it (engine 0x10019d84 -> 0x1000c3c0 -> 0x10046c20): YELLARE6's
    chemical plant (S_BCHEMA, a type 0 box with a thing) walked into head-on at FULL (59.5 km/h = 9.08 cm/tick) takes
    (9.08 - 3.069) x 0.0501 x 3 = 0.9 at its centre - the same as the player's own collision damage, and whatever the
    Collision Damage setting; the impact sound is MECBLDC1 0xc8 (the object has a thing, 0x10019cf8; MECMTNHD 0xe5 for
    the terrain or a plain object); the class 0xb0 branch (0x1000c3cb) runs only in the network game (DAT_1024ffcc)"""
    def go(tag, files=None):
        return c.run(tag, secs=13, keys=[(5, '0')], dump='/0.1', nostart=True, files=files,
                     env={'MW2_START': '319122,262000', 'MW2_START_HEADING': 180, 'MW2_DAMAGE_LOG': '1', 'MW2_SFX_LOG': '1'})
    r = go('')
    st = [float(l.split()[-1]) for l in r.out.splitlines() if l.startswith('damage structure Chem.Plant by player')]
    c(st and 0.8 < st[0] < 1.0, 'the plant takes the impact damage (0.9)', str(st))
    snd = [int(m.group(1)) for m in re.finditer(r'SFXLOG -?[\d.]+ snd (\d+)', r.out)]
    c(0xc8 in snd and 0xe5 not in snd, 'the impact sounds MECBLDC1 (a destructible object)', str([hex(x) for x in snd if x in (0xc8, 0xe5)]))
    r = go('_nodmg', files={'MW2DIF.CFG': bytes([0, 0, 1, 0, 1, 1, 0, 0])})
    st = [float(l.split()[-1]) for l in r.out.splitlines() if l.startswith('damage structure Chem.Plant by player')]
    pl = [l for l in r.out.splitlines() if l.startswith('damage terrain player')]
    c(st and 0.8 < st[0] < 1.0 and not pl, 'Collision Damage off: the plant still takes it, the player none', '%s %s' % (st, pl[:2]))


@sequence
def downhill_flight(c):
    """no snap-down (engine 0x10019310 -> 0x10019e28: the unit stands only with its feet at or under the ground, asked at
    its centre height 0x10010080; off anything lower it is airborne, +0x78 clear, and falls at 0.0296 cm/tick^2): CYANSCN1
    straight ahead at FULL, the mech walks up a 37 m rise and leaves its crest at ~25 m/s - airborne ~3.6 s, it lands
    at ~11.5 cm/tick with MECMTNSF 0xe6 (the port had followed the ground down by up to 10 m a frame)"""
    r = c.run(secs=44, throttle=1, twist=0, mission='CYANSCN1', dump='/0.1', env={'MW2_SFX_LOG': '1'})
    top = max(r.span(30, 44), key=lambda s: s['y'])
    c(top['y'] > 3500, 'up the rise', 'top y %d at %.1f s' % (top['y'], top['t']))
    fall = [s for s in r.span(top['t'], 44) if s['vy'] < -1.0]
    c(len(fall) > 20 and min(s['vy'] for s in fall) < -9.0, 'off the crest: a ballistic fall (vy below -9 cm/tick)',
      'vy min %.1f over %d samples' % (min([s['vy'] for s in fall] or [0]), len(fall)))
    snd = [(float(m.group(1)), int(m.group(2))) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd (\d+)', r.out)]
    land = [t for t, i in snd if i == 0xe6 and t > top['t']]
    c(land, 'lands with MECMTNSF', str([(t, hex(i)) for t, i in snd if i in (0xe5, 0xe6)]))
@sequence
def death_stops_or_falls(c):
    """state 4 (destroyed): the physics 0x10019310 (DOS 0x26990) returns at once for a unit in state 4 that is on the
    ground (object +0x78) - no move, no servo: it stops dead where it died (the controller's cleared drive never acts).
    Killed in the air it flies on at its velocity (no drive), falls, and freezes on touching down (0x1000c4d0 sets +0x78;
    no fall damage: it returns before 0x100171d0). Player self-destructs walking at full; a Summoner self-destructs jetting"""
    r = c.run(secs=9, keys=[(0.2, '0'), (2.0, 'ctrl+alt+x')], nostart=True, dump='/0.1')
    d = next((s for s in r.states if s['dead']), None)
    c(d is not None, 'walking: the player self-destructs')
    if not d:
        return
    b = [s for s in r.states if s['t'] < d['t']]
    c(b and b[-1]['kmh'] > 40, 'walking at speed before', str(b[-1]['kmh'] if b else None))
    after = r.span(d['t'], 9.0)
    c(after and len(set((s['x'], s['z']) for s in after)) == 1, 'walking: stops dead at death (x, z frozen)',
      str([(s['x'], s['z']) for s in after[:4]]))
    r2 = c.run('_air', secs=12, mech='summoner/smn00std', keys=[(0.2, '0'), (2.0, 'ctrl+alt+x')], hold=[(2.5, 6.0, 'j')],
               nostart=True, dump='/0.1', env={'MW2_START': '0,0', 'MW2_START_HEADING': '0', 'MW2_TEST_PASSIVE': '1'})
    d2 = next((s for s in r2.states if s['dead']), None)
    c(d2 is not None, 'jetting: the player self-destructs')
    if not d2:
        return
    c(d2['y'] > d2['gnd'] + 100, 'killed in the air', 'y %s gnd %s' % (d2['y'], d2['gnd']))
    land = next((s for s in r2.states if s['t'] > d2['t'] and s['y'] <= s['gnd'] + 1), None)
    c(land is not None, 'falls to the ground')
    if not land:
        return
    c((land['x'], land['z']) != (d2['x'], d2['z']), 'flies on while falling', '%s -> %s' % ((d2['x'], d2['z']), (land['x'], land['z'])))
    rest = r2.span(land['t'] + 0.2, 12.0)
    c(rest and len(set((s['x'], s['z'], s['y']) for s in rest)) == 1, 'frozen after touching down', str([(s['x'], s['z']) for s in rest[:3]]))


@sequence
def jets_climb_and_release_dos(c):
    """directional jets on the ground (DOS 0x26990 / 3Dfx 0x10019310): thrust T = (jump << 16) / walk x 0x1e50 >> 16
    (DOS 0x4ceaa; 3Dfx x 0.1184, 0x10041410), drag f = kS + B toward the terminal speed L = 2.5 x top, k and B in the DOS
    integers (msim_jet_drag: k = 3 for the floats' 3.85 - the floats ran 16 kph ahead at 1.4 s); on release the
    velocity eases to the walking velocity by (target - v) / max(45, frame ticks) per tick. DOSBox ORANSCN1 Nova at
    320x200 (~8-tick frames, ZMBV capture), backward jets (GreyEnd) from rest: 72 / 144 / 207 / 267 / 307 / 337 / 355 /
    372 / 376 kph at 0.42 / 0.92 / 1.42 / 1.92 / 2.42 / 2.92 / 3.42 / 3.92 / 4.12 s; released at 378: 303 / 255 / 192 /
    132 / 85 / 43 / 22 after 0.04 / 0.1 / 0.19 / 0.27 / 0.33 / 0.46 / 0.61 s, 0 by ~1 s. (At 1024x768 DOSBox ran at
    35-75 ticks a frame: the drift vanished in one frame - frames of 45 ticks or more set the velocity outright)"""
    r = c.run(secs=12, hold=[(6, 10.1, 'end')], dump='/1', nostart=True, mission='ORANSCN1', mech='nova/nva00std',
              env={'MW2_KPH_TRACE': '1'})
    k = [(float(m.group(1)), int(m.group(2))) for m in re.finditer(r'^kph (\d+\.\d+)s (-?\d+) kph', r.out, re.M)]
    t0 = next((t for t, v in k if t > 5.9 and v >= 4), None)
    c(t0 is not None, 'the jets push')
    if t0 is None:
        return
    def at(t):
        q = [v for tt, v in k if tt <= t]
        return q[-1] if q else 0
    dos = ((0.42, 72), (0.92, 144), (1.42, 207), (1.92, 267), (2.42, 307), (2.92, 337), (3.42, 355), (3.92, 372), (4.0, 376))
    got = [(d, at(t0 + dt)) for dt, d in dos]
    c(all(abs(g - d) <= 10 for d, g in got), 'climb within 10 kph of DOSBox (the DOS integer drag: the floats ran 16 kph ahead at 1.4 s)', str(got))
    rel = next((t for t, v in k if t > 10.0 and v < at(10.0) - 20), None)
    c(rel is not None, 'released: the reading falls')
    if rel is None:
        return
    a, b, z = at(rel + 0.1), at(rel + 0.33), at(rel + 1.2)
    c(150 <= a <= 320 and 40 <= b <= 140 and z <= 5, 'eases off over ~1 s (DOSBox 255 at 0.1 s, 85 at 0.33 s, 0 by ~1 s)',
      '%d %d %d' % (a, b, z))


@sequence
def player_hit_effect_flag(c):
    """the impact effect of a shot striking the player (engine 0x100453xx -> 0x10045d00): flag 0x2000 - the player's
    own impact types (lasers 0x0e-0x10, missiles 0x11) - only when the part struck is in location 1-4 (head, right /
    centre / left torso: the part's +0x16) and the player is still alive after the hit; arms and legs show the plain unit
    effect (laser 0-2, missile 3 / 4). AQUASCN1, the player standing under fire"""
    PL, PLAIN = (0x0e, 0x0f, 0x10, 0x11, 0x12), (0, 1, 2, 3, 4)   # PPC (6) has no player variant
    # the cockpit's LOD 4 pieces (all CT); the AI aims at the eye, so the limbs are forced (TEST hook) - a leg, an arm
    for suffix, env in (('', {}), ('_leg', {'MW2_TEST_PLHIT_GROUP': '7'}), ('_arm', {'MW2_TEST_PLHIT_GROUP': '5'})):
        env.update({'MW2_FX_TRACE': '1', 'MW2_DEBUG_INVULN': '1'})
        r = c.run(suffix, secs=30, throttle=0, twist=0, mission='AQUASCN1', dump='/1', env=env)
        ev = [tuple(int(x) for x in l.split()[3::2]) for l in r.out.splitlines() if l.startswith('plfx ')]
        torso = [t for g, t in ev if 1 <= g <= 4]
        limbs = [t for g, t in ev if g >= 5]
        c(torso if not suffix else limbs, suffix + ': hits seen', '%d / %d' % (len(torso), len(limbs)))
        c(torso and any(t in PL for t in torso) or suffix, suffix + ': head / torso hits: the player types', str(sorted(set(torso))))
        c(not any(t in PLAIN for t in torso), suffix + ': head / torso hits: no plain types', str(sorted(set(torso))))
        c(not any(t in PL for t in limbs), suffix + ': arm / leg hits: the plain unit types', str(sorted(set(limbs))))


@sequence
def walk_run_carried_offset(c):
    """the engine never sets a node's pose: every key adds its delta (0x1000dec0: +0x18 = the key's delta + what is left,
    applied through 0x1000f850 / 0x1000f9d0; the loader 0x100401c0 keeps the ANIM values), so a transition into a key
    whose table pose differs from the pose reached carries the difference. Mad Dog: walk 5 -> run 16 (MADDANIM, 0x40
    jump at walk key 4 to the run's 0x200 bridge key) leaves one hip 17 degrees while running; the run -> walk jump
    takes it back off"""
    r = c.run(secs=16, mech='maddog/mdg00std', keys=[(0.2, '5'), (6.0, '0'), (11.0, '5')], nostart=True, dump='/0.25')
    walk, run, back = r.span(3.0, 5.9), r.span(9.0, 10.9), r.span(14.5, 16.0)
    c(walk and all(s['pseq'] == 0 and s['poff'] < 0.01 for s in walk), 'walking: no offset', str([(s['pseq'], s['poff']) for s in walk[:3]]))
    c(run and all(s['pseq'] == 1 for s in run), 'running at FULL (sequence 1)', str([s['pseq'] for s in run[:3]]))
    c(run and all(abs(s['poff'] - 17.0) < 0.01 for s in run), 'running: the hip carries 17 degrees', str(sorted(set(s['poff'] for s in run))))
    c(back and all(s['pseq'] == 0 and s['poff'] < 0.01 for s in back), 'back to walking: taken off again', str([(s['pseq'], s['poff']) for s in back[:3]]))

@sequence
def node_task_guard_patrol(c):
    """an enemy star's protect node (kind 4) on a thing (0x10014ba0 -> state 7 with the target, 0x10013f00): four 30 m nav
    points at x - R, z - R, x + R, z + R round it (R 250 m for a thing), the goal the first own point in the nav table; on
    arriving the DEFLT state-7 rule (condition 3, ref 0x2a) re-enters patrol with the target (ref2 0x40): every other
    point deleted (0x10013e90 steps on past each deletion), four more made, the goal again the first left - the -z point
    of the first ring next. SILVSCN1: the Gargoyle (actor 3, table 2) guards silvare2 (3050, -1058) for 30 s - the port
    had left kind 4 unapplied (the leader stood, its wingman followed)"""
    r = c.run(secs=34, throttle=0, twist=0, mission='SILVSCN1', dump='/0.25', nostart=True,
              env={'MW2_WATCH_ACTOR': '3', 'MW2_DEBUG_NODE_TASKS': '1'})
    tasks = [l for l in r.out.splitlines() if l.startswith('node task') and 'kind 0x4 ' in l and 'silvare2' in l]
    c(len(tasks) == 2 and all('-> 7 ' in l for l in tasks), 'both members of table 2 put in state 7 on silvare2', str(tasks))
    # the protect node completes at 31 s (then kind 2 on the userstar): the Gargoyle, online only after its start-up
    # (0x43e + rand(0x16a) ticks, 0x1001ab97), reaches the first point at ~28.5 s - so the turn for the second is checked
    # over the last ~2.5 s, sampled every 0.25 s (the 1 s dump had left one sample there: the test, not the port, was wrong)
    pts = [(s['t'], s['w_x'], s['w_z']) for s in r.states if 'w_x' in s and s['t'] <= 31.0]
    d = [((x + 21950) ** 2 + (z + 1058) ** 2) ** 0.5 for t, x, z in pts]
    k = d.index(min(d)) if d else -1
    c(d and min(d) < 3500, 'reaches the first point, x - 250 m (-21950, -1058)', '%.0f cm' % (min(d) if d else -1))
    later = pts[k + 1:] if k >= 0 else []
    ok = len(later) >= 4 and later[-1][2] < pts[k][2] - 2000
    if ok:   # the last leg's bearing within 30 deg of the second point's (3050, -26058)
        ex, ez = later[-1][1] - later[-5][1], later[-1][2] - later[-5][2]
        gx, gz = 3050 - later[-5][1], -26058 - later[-5][2]
        ok = (ex * gx + ez * gz) / max(1.0, math.hypot(ex, ez) * math.hypot(gx, gz)) > math.cos(math.radians(30))
    c(ok, 'then heads for the second, z - 250 m (3050, -26058)', '%s -> %s' % (pts[k][1:] if k >= 0 else '-', [p[1:] for p in later]))


@sequence
def wreck_takes_area_damage(c):
    """area damage (0x10046700) has no state test and doubles for a unit in state 4 (x DAT_102485f8 = 2): a destroyed mech
    standing in its own death explosion (0x0d, 579 ticks) takes 2 x ticks / 256 on locations 2-8 - about 4.5 each - and
    so loses locations / cooks off its ammunition as the engine's wrecks do. AQUASCN1, every enemy destroyed at 3 s; the
    port had skipped destroyed units"""
    r = c.run(secs=10, throttle=0, twist=0, mission='AQUASCN1', dump='/1', nostart=True, edition='dos',
              env={'MW2_DAMAGE_LOG': '1', 'MW2_TEST_KILL_ALL': '3:0'})
    wreck = [l.split() for l in r.out.splitlines() if l.startswith('damage area wreck')]
    by = {}
    for f in wreck:
        by.setdefault((f[3], int(f[5])), 0.0)
        by[(f[3], int(f[5]))] += float(f[-1])
    leg = [v for (u, loc), v in by.items() if loc == 7]
    c(wreck and leg, 'the wrecks take area damage', '%d lines' % len(wreck))
    c(leg and max(leg) >= 4.0, 'x 2 in state 4: a leg over 4 points from the death explosion (579 x 2 / 256 = 4.5)', '%s' % ['%.2f' % v for v in leg])


@sequence
def dos_renderer_dos_rules(c):
    """the DOS renderer is the DOS edition (the shell sets renderer=dos with MW2_EDITION=dos, portcfg_edition): its rules
    follow whatever MW2_EDITION says - a CT hit to RT / CT only (MW2.EXE 0x263c8 rand(2)); the 3D renderers keep rand(3)"""
    def loc(st, i):
        return float(st['parmor'].split(',')[i])
    r = c.run(secs=6, nostart=True, dos_look=True, env={'MW2_EDITION': 'enhanced', 'MW2_TEST_PHIT': '3:3:23:40'})
    a, b = r.at(2.0), r.at(5.0)
    lost = [loc(a, i) - loc(b, i) for i in (1, 2, 3)]
    c(lost[0] > 0 and lost[1] > 0 and lost[2] == 0, 'DOS renderer: locations 2 and 3 only', '%s' % lost)


@sequence
def mission_config_gravity_override(c):
    """the PLNT handler (0x1003de10) takes the gravity from the mission configuration (DAT_1024ac6c +0xf, 16.16, when not 0;
    +0x13 the temperature) - MW2DIF.CFG read into 0x17 zeroed bytes (0x100408a0). The shell writes 8 bytes, so normally
    the planet's; a 0x17-byte file with 1.2 g on ORANSCN1 (0.6 g) halves the Timber Wolf's top speed (133 kph)"""
    dif = bytearray([0, 0, 1, 1, 1, 1, 0, 0] + [0] * 15)
    dif[0xf:0x13] = int(1.2 * 65536).to_bytes(4, 'little')
    r = c.run(secs=10, keys=[(1, '0')], dump='/1', nostart=True, mission='ORANSCN1', mech='timbrwlf/tbr00std',
              env={'MW2_KPH_TRACE': '1'}, files={'MW2DIF.CFG': bytes(dif)})
    got = kph_at(r, 8.5, 10)
    c(got and 60 <= min(got) <= max(got) <= 70, '1.2 g from MW2DIF +0xf: FULL about 66 kph (133 at 0.6 g)', str(sorted(set(got))))


def full_effects_cfg():
    """Use full effects gain when checking the original mixer levels."""
    with open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb') as source:
        snd = bytearray(source.read())
    struct.pack_into('<I', snd, 4, 0x10000)
    return {'MW2SND.CFG': bytes(snd)}


def dos_voice_cfg(level, enabled):
    with open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb') as source:
        snd = bytearray(source.read())
    struct.pack_into('<I', snd, 8, level)
    snd[16] = (snd[16] & ~2) | (2 if enabled else 0)
    return {'MW2SND.CFG': bytes(snd)}


def voice_off_cfg():
    return dos_voice_cfg(0, False)


@sequence
def dos_voice_enable_is_independent_of_gain(c):
    """DOS reserves the voice channel at zero mixer gain when speech is enabled."""
    frames = ' '.join(map(str, range(168, 1250, 14)))
    for label, level, enabled in (('zero', 0, True), ('quiet', 256, True), ('disabled', 65536, False)):
        run = c.run('_' + label, secs=6, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
                    dump='/0.1', files=dos_voice_cfg(level, enabled),
                    env={'MW2_TEST_RADIO': '2:BET10|Follow-up caption', 'MW2_TEST_FRAME_TICKS': frames,
                         'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'})
        voices = re.findall(r'^SFXLOG [\d.]+ snd (\d+) vol (\d+\.\d+) voice$', run.out, re.M)
        caption = run.msg_time('Follow-up caption')
        if enabled:
            c(voices == [('338', '0.00')] and caption is None and ' BET10 id=' not in run.out,
              label + ' keeps the opening on the channel and the follow-up queued', str((voices, caption)))
        else:
            c(not voices and caption is not None,
              'clearing the voice enable bit bypasses speech at full gain', str((voices, caption)))


@sequence
def dos_audio_menu_preserves_voice_flag(c):
    """Only changing and accepting Voice should change its enable bit."""
    config = 'MW2SND.CFG'
    edits = (
        ('effects', [(1.4, '2'), (1.6, 'left'), (1.8, '0')], 256, False),
        ('cancel', [(1.4, '3'), (1.6, 'esc')], 256, False),
        ('accept', [(1.4, '3'), (1.6, '0')], 256 + 0x199a, True),
    )
    for label, adjustments, level, enabled in edits:
        suffix = '_' + label
        keys = [(1, 'esc'), (1.2, '3'), *adjustments, (2.2, 'esc')]
        run = c.run(suffix, secs=3, mission='YELLSCN1', throttle=0, twist=0,
                    dos_look=True, nostart=True, keys=keys, files=dos_voice_cfg(256, False))
        with open(os.path.join(OUT, c.name + suffix, 'game', config), 'rb') as f:
            settings = f.read()
        saved = (struct.unpack_from('<I', settings, 8)[0], bool(settings[16] & 2))
        c(run.at(1.3)['menu'] == 2 and run.at(2.8)['menu'] == 0,
          label + ' opens Audio Ctrl and returns to the mission')
        c(saved == (level, enabled), label + ' saves the expected Voice level and enable bit', str(saved))

    zero = dos_voice_cfg(0, False)[config][:16]
    for label, original, levels, flags in (
        ('missing', None, (65536, 65536, 65536), 0x0f),
        ('short', zero, struct.unpack_from('<III', zero, 4), 0x0d),
    ):
        suffix = '_' + label
        keys = [(1, 'esc'), (1.2, '4'), (1.4, '0'), (2, 'esc')]
        c.run(suffix, secs=3, mission='YELLSCN1', throttle=0, twist=0,
              dos_look=True, nostart=True, keys=keys, files={config: original})
        with open(os.path.join(OUT, c.name + suffix, 'game', config), 'rb') as f:
            settings = struct.unpack_from('<IIII', f.read(), 4)
        c(settings == (*levels, flags), label + ' keeps its audio levels when Combat Variables saves', str(settings))


@sequence
def dos_objective_radio_captions(c):
    """Simultaneous objectives put their muted radio captions on successive DOS updates."""
    frames = ' '.join(map(str, range(168, 855, 14)))
    run = c.run(secs=5, throttle=0, mech=None, mission='MAR2SCN1', dos_look=True, size='640x480',
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                     'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    expected = ((168, 'Drop Site: Omega successful.'), (182, 'Enemy Destroyed successful.'),
                (196, 'Mission successful.'), (728, 'Press any key to exit...'))
    for tick, caption in expected:
        time = run.msg_time(caption)
        actual = round(time * 182 / 1000) if time is not None else None
        c(actual == tick, f'{caption} appears on the original DOS update', str(actual))

@sequence
def dos_radio_flushes_text_only_objectives(c):
    """DOS Proving Grounds drops the pending text-only captions after the result."""
    frames = ' '.join(map(str, range(168, 855, 14)))
    run = c.run(secs=5, throttle=0, mech='maddog/mdg00std', mission='PROVSCN1', dos_look=True,
                files={name: None for name in no_star_files() if name != 'USERSTAR.BWD'},
                env={'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
    for star, tick in enumerate((168, 182, None, None, None), 1):
        caption = f'Destroy Enemy Mech Star {star} successful.'
        time = run.msg_time(caption)
        actual = round(time * 182 / 1000) if time is not None else None
        c(actual == tick, f'objective {star} follows the original radio queue', str(actual))


@sequence
def dos_muted_radio_uses_shared_caption_slots(c):
    """Muted mission captions reserve slots for duplicate lines and skip silent heads."""
    frames = ' '.join(map(str, range(168, 1100, 14)))
    burst = ['BET10|Caption one', 'BET18', 'BET10|Caption two',
             *[f'bet10|Duplicate {i}' for i in range(5)], 'BET22|Full pool']
    later = ['BET21|Caption three', 'BET19|Caption four', 'BET20|Caption five', 'BET15|Still full']
    script = ','.join([*(f'2:{line}' for line in burst), *(f'3.5:{line}' for line in later)])
    run = c.run(secs=6, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
                env={'MW2_TEST_RADIO': script, 'MW2_TEST_FRAME_TICKS': frames,
                     'MW2_TEST_PASSIVE': '1', 'SDL_AUDIODRIVER': 'none'})
    captions = [run.msg_time(f'Caption {number}') for number in ('one', 'two', 'three', 'four', 'five')]
    c(all(t is not None for t in captions), 'the active caption can be posted again and three slots reopen', str(captions))
    if all(t is not None for t in captions):
        c(75 <= captions[1] - captions[0] <= 78, 'a silent entry does not consume a caption update', str(captions))
    c(all(run.msg_time(name) is None for name in
          [*(f'Duplicate {i}' for i in range(5)), 'Full pool', 'Still full']),
      'duplicates fill five slots without displaying their captions')


@sequence
def dos_radio_counts_playing_line_toward_capacity(c):
    """Eight DOS radio slots include the opening line already playing."""
    burst = ('BET10', 'BET22', 'BET14_1', 'BET14_2', 'BET15', 'BET18', 'BET19', 'BET20')
    next_line = 'BET21'
    frames = ' '.join(map(str, range(168, 6000, 14)))
    script = ','.join([*(f'2:{name}' for name in burst), f'20.5:{next_line}'])
    for label, keys, count, shutdowns in (('radio', [], 7, 0), ('voice_first', [(1.4, 's')], 6, 1),
                                          ('voice_last', [(2.4, 's')], 7, 0)):
        r = c.run('_' + label, secs=32, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
                  dump='/0.1', keys=keys, env={'MW2_TEST_RADIO': script, 'MW2_TEST_FRAME_TICKS': frames,
                                             'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'})
        played = re.findall(r'^RADIO now=\d+ (\S+) id=', r.out, re.M)
        c(played == ['yell00bS', *burst[:count], next_line],
          label + ' admits only lines with a free slot and accepts the later line', str(played))
        lines = re.findall(r'^SFXLOG [\d.]+ snd 14 .* voice$', r.out, re.M)
        c(len(lines) == shutdowns, label + ' uses the same slots for cockpit voices', str(lines))


@sequence
def dos_radio_shared_priority_keeps_posting_order(c):
    """Mission lines and cockpit announcements use the same DOS priority order."""
    frames = ' '.join(map(str, range(168, 5600, 14)))
    r = c.run(secs=29, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
              keys=[(2.4, 's')], dump='/0.1', env={'MW2_TEST_RADIO': '2:BET10,2:BET22,3:BET14_1',
                  'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'})
    played = {name: int(t) * .001 for t, name in re.findall(r'^RADIO now=(\d+) (\S+) id=', r.out, re.M)}
    shutdown = re.search(r'^SFXLOG ([\d.]+) snd 14 .* voice$', r.out, re.M)
    c(shutdown and played.get('BET10', math.inf) < played.get('BET22', math.inf) < float(shutdown[1]) < played.get('BET14_1', -1),
      'three mission lines and the intervening shutdown voice play in posting order', str((played, shutdown and shutdown[1])))


@sequence
def dos_radio_duplicate_cockpit_messages_reserve_slots(c):
    """Rejected duplicate Autopilot announcements occupy DOS radio slots."""
    burst = ('BET10', 'BET22', 'BET14_1', 'BET14_2')
    frames = ' '.join(map(str, range(168, 6000, 14)))
    keys = [((tick - 21) / 182, 'a') for tick in range(1750, 2381, 70)]
    r = c.run(secs=32, mission='YELLSCN1', dos_look=True, throttle=-9, twist=0,
              keys=keys, dump='/0.1', env={'MW2_TEST_RADIO': ','.join(f'25:{name}' for name in burst),
                  'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'},
              files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))})
    rejected = re.findall(r'^VQDROP now=\d+ voice=65 suffix=(\d+)', r.out, re.M)
    c(rejected == ['80', '84', '80', '84', '80'],
      'the five rejected duplicates fill the remaining slots before the final toggles', str(rejected))
    spoken = re.findall(r'^SFXLOG [\d.]+ snd (65|80|84) .* voice$', r.out, re.M)
    c(spoken == ['65', '80', '65', '84'], 'the first engage and disengage announcements play', str(spoken))
    played = re.findall(r'^RADIO now=\d+ (\S+) id=', r.out, re.M)
    c(played == ['yell00bS', *burst[:3]], 'three slots can be reused after playback', str(played))


@sequence
def dos_radio_duplicate_mission_lines_reserve_slots(c):
    """DOS shares duplicate checks and reserved slots across radio sources."""
    frames = ' '.join(map(str, range(168, 7700, 14)))
    burst = ['yell00bS', 'BET10', 'bet10', 'BET10', 'BET10', 'BET10', 'BET10', 'BET22']
    r = c.run(secs=41, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
              env={'MW2_TEST_RADIO': ','.join([*(f'2:{name}' for name in burst), '37:BET21', '37:BET19']),
                   'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1'})
    played = [name.lower() for name in re.findall(r'^RADIO now=\d+ (\S+) id=', r.out, re.M)]
    c(played == ['yell00bs', 'yell00bs', 'bet10', 'bet21', 'bet19'],
      'the active line can be queued again, duplicate queued lines reserve five slots, and slots reopen after playback',
      str(played))


@sequence
def dos_radio_plays_next_when_channel_clears(c):
    """The DOS radio starts the failure line as soon as the previous clip finishes."""
    run = c.run(secs=25, throttle=0, keys=[(8, 'ctrl+alt+x')], nostart=True, dos_look=True,
                env={'MW2_TEST_PASSIVE': '1', 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    preceding = re.search(r'^SFXLOG (\d+\.\d+) snd 16 .* voice$', run.out, re.M)
    failure = re.search(r'^SFXLOG (\d+\.\d+) snd 118 .* voice$', run.out, re.M)
    gap = float(failure[1]) - float(preceding[1]) if preceding and failure else None
    c(gap is not None and 2.3 <= gap < 2.5,
      'the failure line follows the preceding 2.37-second clip', str(gap))


@sequence
def dos_radio_skips_unplayable_entries(c):
    """DOS retires an unreadable radio line and starts the next entry on the same visit."""
    frames = ' '.join(map(str, range(168, 4100, 14)))
    for label, script, keys in (('mission', '2:ZZNOSPEECH,2:BET10', []),
                                ('cockpit', '2:ZZNOSPEECH', [(1757 / 182, 'a')])):
        run = c.run('_' + label, secs=22, mission='YELLSCN1', dos_look=True, throttle=0, twist=0,
                    env={'MW2_TEST_RADIO': script, 'MW2_TEST_FRAME_TICKS': frames,
                         'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'},
                    keys=keys)
        missing = re.search(r'^RADIO now=(\d+) ZZNOSPEECH id=-1$', run.out, re.M)
        if label == 'mission':
            next_line = re.search(r'^RADIO now=(\d+) BET10 id=', run.out, re.M)
            next_ms = int(next_line[1]) if next_line else None
        else:
            next_line = re.search(r'^SFXLOG ([\d.]+) snd 65 .* voice$', run.out, re.M)
            next_ms = round(1000 * float(next_line[1])) if next_line else None
        c(missing is not None and int(missing[1]) == next_ms,
          f'{label} speech starts on the visit that retires the missing entry',
          str((missing and missing[1], next_ms)))


@sequence
def dos_radio_feeds_head_on_next_update(c):
    """The DOS dispatcher reserves a new line after the current audio feed."""
    opening, next_update = 168, 224
    frames = ' '.join(map(str, [opening, *range(next_update, 630, 14)]))
    run = c.run(secs=2, mission='YELLSCN1', dos_look=True, throttle=0, twist=0,
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_PASSIVE': '1',
                     'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'})
    reserve = re.search(r'^RADIO now=(\d+) yell00bS id=338$', run.out, re.M)
    feed = re.search(r'^SFXSTART tick (\d+) snd 338 due -2$', run.out, re.M)
    c(reserve is not None and int(reserve[1]) == (opening * 1000 + 181) // 182
      and feed is not None and int(feed[1]) == next_update,
      'the reserved opening transmission waits for the next audio feed',
      str((reserve and reserve[1], feed and feed[1])))


@sequence
def dos_radio_suffix_survives_a_long_update(c):
    """The first update after a stall feeds the reserved second part."""
    after_stall = 3700
    ticks = [*range(168, 3151, 14), *range(after_stall, 4200, 14)]
    run = c.run(secs=22, mission='YELLSCN1', dos_look=True, throttle=0, twist=0,
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1',
                     'MW2_TEST_RADIO': '17.1:BET10'}, keys=[(1757 / 182, 'a')])
    voices = re.findall(r'^SFXLOG ([\d.]+) snd (65|80) vol ([\d.]+) voice$', run.out, re.M)
    mission = re.search(r'^RADIO now=(\d+) BET10 id=', run.out, re.M)
    resumed_ms = (after_stall * 1000 + 181) // 182
    c([index for _, index, _ in voices] == ['65', '80']
      and round(float(voices[0][0]) * 1000) < resumed_ms
      and abs(round(float(voices[1][0]) * 1000) - resumed_ms) <= 5
      and mission is not None and resumed_ms + 865 <= int(mission[1]) <= resumed_ms + 955,
      'the resumed update feeds the suffix before the queued mission line',
      str((voices, mission and mission[1], resumed_ms)))
    c([volume for _, _, volume in voices] == ['0.79', '0.79']
      and re.search(r'^SFXLOG [\d.]+ snd 338 vol 0\.79 voice$', run.out, re.M),
      'both Autopilot parts and the archived opening transmission use the DOS voice gain', str(voices))


@sequence
def dos_radio_keeps_queued_instructor_speech(c):
    """The DOS end-of-mission flush preserves pending mission speech."""
    run = c.run(secs=62, mission='TNJ1SCN1', dos_look=True, throttle=0, nostart=True,
                keys=[(8, 'ctrl+alt+x')],
                env={'MW2_START': '-14863,46816', 'MW2_START_HEADING': '0', 'MW2_SFX_SIMCLOCK': '1'})
    names = re.findall(r'^RADIO now=\d+ (\S+) id=-?\d+', run.out, re.M)
    c([name.lower() for name in names] == ['trn1_02s', 'trn1_01s', 'gene001f'],
      'the queued instructor clip plays before the failure line', str(names))


@sequence
def dos_timeout_queues_result_under_speech(c):
    """The DOS timeout queues the result on resolution while an earlier line plays."""
    frames = ' '.join(map(str, range(168, 7600, 14)))
    r = c.run(secs=41, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
              dump='/0.1', env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_TIME_LIMIT': '12',
                               'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_RADIO_TRACE': '1'})
    queued = re.findall(r'^radio BET68 at (\d+) ms$', r.out, re.M)
    played = re.findall(r'^RADIO now=(\d+) (\S+) id=', r.out, re.M)
    c(queued == ['12000'], 'the timeout line queues exactly once on the original DOS deadline', str(queued))
    c(played and played[0] == ('924', 'yell00bS'), 'the opening transmission is playing at the deadline', str(played))
    timeout_start = [t for t, name in played if name == 'BET68']
    # The protected opening transmission feeds at tick 182. In the PCM
    # clock replay its 177,152 samples clear before the update at tick 3108.
    c(timeout_start == ['17077'], 'the timeout line is reserved on the update when the opening transmission clears',
      str(timeout_start))
    with open(os.path.join(OUT, r.name, 'game', 'MW2MSN.CFG'), 'rb') as report:
        finished, status = struct.unpack_from('<ii', report.read(20), 12)
    c((finished, status) == (12, 4), 'the debrief records the deadline that decided the result')


@sequence
def dos_result_flush_keeps_priority_lines(c):
    """DOS flushes low-priority speech while the opening line still plays."""
    frames = ' '.join(map(str, range(168, 6800, 14)))
    r = c.run(secs=37, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
              keys=[(3, 'a'), (4, 's')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_TIME_LIMIT': '12',
                  'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1',
                  'MW2_TEST_RADIO': '13:BET10'},
              files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))})
    voices = [int(id_) for id_ in re.findall(r'^SFXLOG [\d.]+ snd (\d+) .* voice$', r.out, re.M)]
    radio = re.findall(r'^RADIO now=\d+ (\S+) id=', r.out, re.M)
    c(14 in voices and 65 not in voices, 'shutdown speech survives and the queued Autopilot line is dropped',
      str(voices))
    c(radio == ['yell00bS', 'BET68'], 'the result survives and subsequent postings are closed', str(radio))


@sequence
def dos_result_flush_skips_head_after_interruption(c):
    """When the DOS flush cuts speech, its unstarted successor gets retired."""
    frames = ' '.join(map(str, range(168, 6800, 14)))
    r = c.run(secs=33, mission='YELLSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
              keys=[(19.55, 'a')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_TIME_LIMIT': '20',
                  'MW2_TEST_PASSIVE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1',
                  'MW2_TEST_RADIO': '19.75:BET10', 'MW2_RADIO_TRACE': '1'},
              files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))})
    voices = [int(id_) for id_ in re.findall(r'^SFXLOG [\d.]+ snd (\d+) .* voice$', r.out, re.M)]
    radio = re.findall(r'^RADIO now=\d+ (\S+) id=', r.out, re.M)
    queued = re.findall(r'^radio (BET10|BET68) at \d+ ms$', r.out, re.M)
    c(queued == ['BET10', 'BET68'], 'both successors were queued before the flush', str(queued))
    c(65 in voices and 80 not in voices, 'the flush interrupts the two-part Autopilot announcement', str(voices))
    c(radio == ['yell00bS', 'BET68'], 'the successor is skipped and the timeout announcement plays', str(radio))


@sequence
def dos_end_prompt(c):
    """the DOS end (MW2.EXE 0x16e80): the player's star resolved (here: self-destruct, failed at once), the radio idle
    (DAT_00097ddc; the voice off so it is idle in simulation time) - "Press any key to exit..." past 3 whole seconds
    (0x11020: 0x1554 ticks, priority 100), never the 3D editions' "Press CTRL-Q to exit..."; with no key the mission ends
    past 0x14 s (DAT_00095864 += 2); a key once the prompt is up ends it at once (0x45d80). DOSBox YELLSCN1 (sound off):
    the prompt 5.4 s after Ctrl+Alt+x, the exit fade 21.0 s after the prompt"""
    SD = 8
    r = c.run(secs=SD + 26, keys=[(SD, 'ctrl+alt+x')], edition='dos', dump='/0.5', files=voice_off_cfg())
    d = next((s for s in r.states if s['dead']), None)
    tp = r.msg_time('Press any key to exit')
    c(d is not None, 'destroyed')
    c(r.msg_time('Press CTRL-Q') is None, 'no CTRL-Q prompt in the DOS look')
    c(tp is not None and d is not None and 3000 <= tp - d['now'] <= 4600, 'the prompt 3-4 s after the end (whole seconds)',
      '%s' % (tp and d and tp - d['now']))
    ov = r.tag('over') or (r.last if r.last.get('over') else None)
    c(ov is not None and d is not None and 20000 <= ov['now'] - d['now'] <= 21600, 'over by itself past 0x14 s',
      '%s' % (ov and d and ov['now'] - d['now']))
    result = os.path.join(OUT, r.name, 'game', 'MW2MSN.CFG')
    with open(result, 'rb') as f:
        result_data = f.read()
    finished, status = struct.unpack_from('<ii', result_data, 12)
    c((finished, status) == (SD, 3), 'DOS debriefing records when the failure was decided', str((finished, status)))
    entries = struct.unpack_from('<I', result_data, 4)[0]
    last_text = 40 + (entries - 1) * 52
    caption = result_data[last_text:last_text + 60].split(b'\0', 1)[0]
    c(b' '.join(caption.split()) == b'Destroy any Targets of Opportunity',
      'the last objective keeps its full DOS caption', repr(caption))
    stats = career(r)
    c(stats is not None and struct.unpack_from('<H', stats, 0x22)[0] == 1,
      'DOS career totals count the player mech removed by self-destruct')
    r2 = c.run('_key', secs=SD + 8, keys=[(SD, 'ctrl+alt+x'), (SD + 6, 'space')], edition='dos', dump='/0.25', files=voice_off_cfg())
    tp2 = r2.msg_time('Press any key to exit')
    o2 = r2.tag('over') or (r2.last if r2.last.get('over') else None)
    c(tp2 is not None and tp2 < (SD + 5.5) * 1000, 'prompt up before the key', '%s' % tp2)
    c(o2 is not None and o2['now'] < (SD + 6.6) * 1000 and r2.before(SD + 5.9)['over'] == 0, 'the key ends the mission',
      '%s' % (o2 and o2['now']))
    r3 = c.run('_3d', secs=12, keys=[(8, 'ctrl+alt+x')], dump='/0.5')
    c(r3.msg_time('Press CTRL-Q') is not None and r3.msg_time('Press any key') is None, '3D editions: CTRL-Q prompt')
    r4 = c.run('_abort', secs=SD + 2, keys=[(SD, 'ctrl+q')], edition='dos', files=voice_off_cfg())
    with open(os.path.join(OUT, r4.name, 'game', 'MW2MSN.CFG'), 'rb') as f:
        finished, status = struct.unpack_from('<ii', f.read(20), 12)
    c((finished, status) == (-1, 0), 'a DOS exit before resolution keeps the result unset', str((finished, status)))


@sequence
def dos_exit_vga_palette(c):
    """The Pyre Light ejection exit uses VGA steps and holds the last camera frame."""
    from PIL import Image

    samples = (
        (2156, (125, 109, 73), 207), (2170, (117, 101, 69), 195),
        (2198, (105, 89, 60), 170), (2240, (81, 73, 48), 134),
        (2268, (65, 56, 36), 105), (2352, (20, 20, 12), 32), (2380, (8, 8, 4), 8),
    )
    shots = [((tick - 21) / 182, str(tick)) for tick, _, _ in samples]
    run = c.run('', secs=13.4, throttle=0, mission='YELLSCN1', dos_look=True, size='640x480',
                keys=[(959 / 182, 'ctrl+alt+e'), (2135 / 182, 'ctrl+q')],
                shots=shots, dump=','.join(str(t) for t, _ in shots), files=voice_off_cfg(),
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, 2801, 14))),
                     'SDL_AUDIODRIVER': 'none'})
    for index, (tick, ground, text) in enumerate(samples):
        state = run.tag(f'at{index}') or {}
        c(state.get('now', -1) * 182 // 1000 == 2156 and state.get('camode') == 4 and state.get('over') == 1,
          f'the ejection view stays at DOS tick 2156 during the fade sample at {tick}')
        with Image.open(run.shots[str(tick)]) as image:
            c(image.getpixel((510, 260)) == ground, f'ground palette at DOS tick {tick}',
              str(image.getpixel((510, 260))))
            c(image.getpixel((35, 20)) == (101, 101, 101), f'the gray message bar stays visible at {tick}')
            ink = image.crop((0, 0, 120, 24)).getcolors(120 * 24)
            c(any(rgb == (0, text, 0) and count > 20 for count, rgb in ink),
              f'the radio text follows the green palette entry at {tick}')
    c((run.tag('over') or {}).get('exitfade') == 1, 'the exit completes after the palette fade')


@sequence
def dos_cockpit_exit_vga_palette(c):
    """Check the native canopy dither, running light and exit palette at 640 x 480."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1555, 14)))
    setup = dict(secs=6, throttle=0, mission='YELLSCN1', dos_look=True, size='640x480',
                 files=voice_off_cfg(), env={'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
    run = c.run(keys=[(791 / 182, 'ctrl+q')], shots=[(784 / 182, 'strut'), (798 / 182, 'light')], **setup)
    with Image.open(run.shots['strut']) as image:
        strut = [image.getpixel((x, 20)) for x in range(136, 144)]
    c(strut == [(44, 52, 60), (40, 48, 56)] * 4,
      'the near-clipped Timber Wolf strut alternates the original 0x4d and 0x4c shades', str(strut))
    with Image.open(run.shots['light']) as image:
        light = {(x, y) for y in range(160, 168) for x in range(294, 301)
                 if image.getpixel((x, y)) == (125, 0, 0)}
    c(light == {(297, 164)}, 'the running light occupies its original SVGA pixel', str(sorted(light)))
    end = run.tag('over') or {}
    c(end.get('now', -1) * 182 // 1000 == 812 and end.get('camode') == 0,
      'the cockpit frame is held at DOS tick 812')
    c(end.get('exitsteps') == 52, 'the fade uses the original 52 palette steps', str(end.get('exitsteps')))

    inset = c.run('_inset', keys=[(644 / 182, 'f7'), (791 / 182, 'ctrl+q')], shots=[(826 / 182, 'fade')], **setup)
    with Image.open(inset.shots['fade']) as image:
        strut = [image.getpixel((x, 20)) for x in range(136, 144)]
    end = inset.tag('over') or {}
    c((end.get('vport'), end.get('exitsteps')) == (1, 53),
      'the rear camera inset stays active through the original 53-step fade')
    c(strut == [(40, 48, 56), (36, 44, 52)] * 4,
      'the inset leaves the main cockpit strut visible through the exit fade', str(strut))


@sequence
def dos_vga_cockpit_raster(c):
    """The 320 x 200 preset keeps the DOS cockpit, textures, sky dither and DropShip light."""
    from PIL import Image

    run = c.run('', secs=6, throttle=0, mission='YELLSCN1', dos_look=True, size='640x480',
                keys=[(791 / 182, 'ctrl+q')], shots=[(784 / 182, 'strut'), (798 / 182, 'light')], files=voice_off_cfg(),
                env={'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none',
                     'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, 1555, 14)))})
    with Image.open(run.shots['strut']) as image:
        strut = [image.getpixel((2 * x + 1, 22)) for x in range(67, 73)]
        sky = [[image.getpixel((2 * x + 1, y)) for x in range(295, 299)] for y in (1, 3, 18, 20)]
    c(strut == [(44, 52, 60), (40, 48, 56)] * 3,
      'native VGA strut pixels keep their alternating shades when stretched to 4:3', str(strut))
    lo, mid, hi = (36, 56, 85), (44, 60, 85), (48, 65, 85)
    c(sky == [[lo, mid] * 2, [mid, lo] * 2, [mid] * 4, [mid, hi] * 2],
      'the native sky keeps the checker phase and shade change at VGA rows 0, 1, 7 and 8', str(sky))
    with Image.open(run.shots['light']) as image:
        light = {(x, y) for y in range(158, 170) for x in range(293, 305)
                 if image.getpixel((x, y)) == (125, 0, 0)}
        terrain = [image.getpixel((2 * x + 1, 171)) for x in range(304, 308)]
        hull = [image.getpixel((2 * x + 1, 25)) for x in range(172, 178)]
        radar = {(x, y): image.getpixel((2 * x + 1, int((y + 0.5) * 2.4)))
                 for y in range(4, 69) for x in range(6, 84)}
    c(light == {(x, y) for y in range(163, 166) for x in (298, 299)},
      'the DropShip light at VGA pixel (149, 68) survives the display stretch', str(sorted(light)))
    c(terrain == [(121, 105, 69), (117, 101, 69)] * 2,
      'the hillside alternates the original 0xd2 and 0xd3 shades', str(terrain))
    c(hull == [(44, 44, 44)] * 5 + [(36, 36, 36)],
      'the DropShip hull matches the original perspective texture block', str(hull))
    ring = {point for point, rgb in radar.items() if rgb == (186, 142, 0)}
    cone = {point for point, rgb in radar.items() if rgb == (117, 97, 0)}
    c(len(ring) == 200 and {(45, 4), (45, 68), (7, 36), (83, 36)} <= ring,
      'the native VGA radar puts its 200 rim pixels around the 38 by 32 ellipse', str(len(ring)))
    c(len(cone) == 55 and {(17, 17), (74, 17), (44, 35), (46, 35)} <= cone,
      'the power-up radar draws the original VGA cone', str(len(cone)))
    end = run.tag('over') or {}
    c(end.get('exitsteps') == 52, 'back-facing DropShip exhaust does not extend the VGA exit fade',
      str(end.get('exitsteps')))


@sequence
def dos_retains_arena_sky_pixels(c):
    """The Falcon Trial preserves pixels outside the sky geometry through palette changes."""
    from PIL import Image

    shots = [(3.7, 'ordinary'), (6.4, 'amplified'), (9.8, 'restored')]
    run = c.run(secs=11, throttle=0, mech='strmcrow/stm00std', mission='CINDSCN1',
                dos_look=True, size='640x480', keys=[(4.3, 'l'), (7.6, 'l')],
                shots=shots, files=voice_off_cfg(),
                env={'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none',
                     'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, 2200, 14)))})
    expected = [(8, 4, 8), (36, 60, 16), (8, 4, 8)]
    for (_, tag), colour in zip(shots, expected):
        with Image.open(run.shots[tag]) as image:
            pixel = image.getpixel((210, 173))
        c(pixel == colour, f'the retained sky pixel follows the {tag} DOS palette', str(pixel))


@sequence
def dos_retains_satellite_pixels_on_return(c):
    """An exposed sky pixel retains its map index when the cockpit palette changes."""
    from PIL import Image

    shots = [(728 / 182, 'map'), (812 / 182, 'cockpit'), (7.3, 'amplified')]
    run = c.run(secs=7.4, throttle=0, mech='strmcrow/stm00std', mission='CINDSCN1',
                dos_look=True, size='640x480', dump='/0.04',
                keys=[(693 / 182, 'f3'), (749 / 182, 'f3'), (945 / 182, 'l')], shots=shots,
                env={'MW2_CLAN': '1', 'MW2_TEST_FPS': '70', 'SDL_AUDIODRIVER': 'none'})
    for (time, name), mode, colour in zip(shots, (1, 0, 0), ((8, 12, 12), (8, 12, 12), (40, 69, 20))):
        state = run.at(time)
        c(state.get('satmap') == mode, name + ' uses the expected view mode', str(state.get('satmap')))
        with Image.open(run.shots[name]) as image:
            pixel = image.getpixel((210, 173))
        c(pixel == colour, name + ' displays the retained DOS palette index', str(pixel))


@sequence
def dos_hostile_exit_palette(c):
    """An automatic ejection into a hostile atmosphere uses the red exit palette."""
    from PIL import Image

    shots = [(10.08, 'start'), (10.35, 'mid'), (11.27, 'late')]
    run = c.run('', secs=11.5, throttle=0, mission='CINDSCN1', dos_look=True, size='640x480', nostart=True,
                keys=[(5, 'ctrl+e'), (10, 'ctrl+q')], files=voice_off_cfg(), shots=shots,
                dump=','.join(str(t) for t, _ in shots), env={'MW2_TEST_FPS': '70', 'MW2_TEST_AMMO': '6',
                                         'MW2_TEST_PLAYER_MECH': 'TIMBRWLF,TBR00STD', 'SDL_AUDIODRIVER': 'none'})
    c(run.msg_time('Atmosphere hostile') is not None, 'the ejection fails in the hostile atmosphere')
    colours = []
    for index, (_, tag) in enumerate(shots):
        state = run.tag(f'at{index}') or {}
        c(state.get('ejected') == 2 and state.get('over') == 1 and state.get('now') == 10033,
          f'the hostile ejection view is held at the {tag} sample')
        with Image.open(run.shots[tag]) as image:
            colours.append(image.getpixel((510, 260)))
            c(image.getpixel((35, 20)) == (101, 101, 101), f'the gray message bar is intact at the {tag} sample')
    c(colours[0][0] < colours[1][0] < colours[2][0] and colours[2][0] >= 240 and max(colours[2][1:]) <= 8,
      'the world fades toward the red palette', str(colours))
    path = os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG')
    with open(path, 'rb') as f:
        status = struct.unpack_from('<i', f.read(20), 16)[0]
    stats = career(run)
    c(status == 3 and stats is not None and stats[0x1d] == 4,
      'the debrief records mission failure and the career records the aborted ejection', str(status))


@sequence
def scrub_patch_follow(c):
    """the scrub patch (TNJ1SCRI's SCRG: 3 x 3 tiles of TNJ1SCR1) follows the camera on a 16384 cm grid (engine
    0x100113f0 / 0x10011570, DOS 0x1f120 / 0x1f270): started 40 km out it moves to the nearest grid point; TERRAIN
    TEXTURES off (MW2SND.CFG +0x18 = 0): unlinked - no scrub billboards drawn (0x100116d0)"""
    r = c.run(secs=1.5, mission='TNJ1SCN1', nostart=True, env={'MW2_START': '40000,-30000'})
    m = re.findall(r'^SCRG now=\d+ at (-?\d+),(-?\d+)', r.out, re.M)
    c(m and m[0] == ('32768', '-32768'), 'the patch at the camera\'s grid point (2, -2) x 16384', '%s' % m[:2])
    c(r.at(1).get('billboards') == 234, 'its billboards drawn', '%s' % r.at(1).get('billboards'))
    snd = bytearray(open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb').read())
    snd[0x18:0x1c] = b'\0\0\0\0'
    r2 = c.run('_off', secs=1.5, mission='TNJ1SCN1', nostart=True, files={'MW2SND.CFG': bytes(snd)})
    c(r2.at(1).get('billboards') == 0, 'TERRAIN TEXTURES off: the patch unlinked', '%s' % r2.at(1).get('billboards'))
def titanium_chase_env(name, tdir, secs):
    """TEXTURES TITANIUM with the external camera (the autopilot's cockpit field 0)"""
    return {'MW2_CONFIG': titanium_cfg(name, tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEXTURES': 'titanium',
            'MW2_AUTOPILOT': '%g,0,-999,0,%s,0,0' % (secs, os.path.join(OUT, name, 'final.ppm'))}


@sequence
def titanium_models(c):
    """TEXTURES TITANIUM draws the Titanium archive's own models with its own texture table, so mechs and buildings take
    the Titanium textures too (they were renamed: the 3D editions' slot names mostly miss): the world objects by record
    and OBJ index (renamed S_B* -> S_1*, the effect pool MW2_SHT1 left alone), the player's Timber Wolf as the Titanium
    TIMBRWLF (its own skeleton offsets, the same ANIM) with the star's CAMO set (CYAN: star 0 -> set 6, plates g); the
    simulation keeps the original data. CYANSCN1 from behind the mech, against TEXTURES ORIGINAL (skipped without the
    titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    shots = [(2.5, 'view')]
    r = c.run(secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, env=titanium_chase_env('titanium_models', tdir, 3))
    m = re.search(r'titanium: (\d+) of (\d+) world objects with a Titanium model', r.out)
    c(m is not None and int(m.group(1)) > 300, 'world objects drawn as their Titanium models', m.group(0) if m else 'no line')
    lm = re.search(r'titanium: lights .* camo ((?:\d+ ?){8})', r.out)
    c(lm is not None and lm.group(1).split()[0] == '6', 'CYAN\'s CAMO chunks read (star 0 -> set 6)', lm.group(0) if lm else 'no line')
    o = c.run('_orig', secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots,
              env={'MW2_AUTOPILOT': '3,0,-999,0,%s,0,0' % os.path.join(OUT, 'titanium_models_orig', 'final.ppm')})
    # the mech, from behind: the ATi Timber Wolf's camouflage is blue-green, the Titanium plates g brown
    teal = lambda R, G, B: (G > R + 8) & (B > R + 8)
    box = (0.35, 0.45, 0.65, 0.85)
    tt, to = count_px(r.shots.get('view'), teal, box), count_px(o.shots.get('view'), teal, box)
    c(to > 500 and 0 <= tt < to // 4, 'the mech in the Titanium plates, not the ATi camouflage', 'blue-green pixels %d (original %d)' % (tt, to))
    d = mean_diff(r.shots.get('view'), o.shots.get('view'), box=box)
    c(r.last.get('t', 0) >= 2.9 and o.last.get('t', 0) >= 2.9, 'both runs go on')
    c.note('%s; mech box: blue-green pixels %d (original %d), mean diff %.1f' % (m.group(0) if m else '?', tt, to, d))


@sequence
def titanium_mech_damage_shading(c):
    """Damage to a Timber Wolf arm darkens its Titanium textures in the chase view."""
    import numpy as np
    from PIL import Image
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    def capture(suffix, hits):
        env = titanium_chase_env(c.name + suffix, tdir, 4)
        env.update(MW2_TEST_PHIT=hits)
        return c.run(suffix, secs=4, mission='YELLSCN1', nostart=True, size='640x480', shots=[(2.8, 'view')], env=env)
    healthy = capture('_healthy', '')
    damaged = capture('_damaged', '2.2:5:23:16')
    armour = lambda r: float(r.at(2.8)['parmor'].split(',')[4])
    c(0 < armour(damaged) < armour(healthy), 'the arm was damaged and remains attached')
    with Image.open(healthy.shots['view']) as before, Image.open(damaged.shots['view']) as after:
        drop = (np.asarray(before, dtype=int) - np.asarray(after, dtype=int)).mean(2)
    c((drop[272:364, 372:432] > 3).sum() > 500, 'the damaged arm darkens')
    c((abs(drop[272:364, 200:260]) > 10).sum() < 30, 'the healthy arm keeps its colour')


@sequence
def titanium_lights(c):
    """the Titanium lights from SKYGND.PAR (mercsw 0x10053dc5..0x10053ec0 -> the light table 0x10097cc0): amb, wa, wb
    divided by 255, a 'P' light a point else a direction; the ground's one colour (0x1005527e) = amb + each directional
    light x |its y| / |its vector| + each point light whole, clamped to 1 - checked against the file for CYAN and TNJ1
    (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    par = {}
    with open(os.path.join(tdir, 'SKYGND.PAR'), errors='replace') as f:
        for line in f:
            line = line.split('#')[0]
            mm = re.match(r'mission=(\w{4})', line.strip())
            if mm and mm.group(1).lower() not in par:
                par[mm.group(1).lower()] = line
    for mission in ('CYANSCN1', 'TNJ1SCN1'):
        line = par.get(mission[:4].lower(), '')
        amb = [int(x) for x in re.search(r'amb=(\d+),(\d+),(\d+)', line).groups()]
        lights = [re.search(r'%s=(\d+),(\d+),(\d+),(\w),([-.\d]+),([-.\d]+),([-.\d]+)' % k, line).groups() for k in ('wa', 'wb')]
        want = []
        for ch in range(3):
            g = amb[ch] / 255.0
            for L in lights:
                col, typ, vec = int(L[ch]) / 255.0, L[3], [float(x) for x in L[4:7]]
                ln = math.sqrt(sum(x * x for x in vec))
                g += col if typ == 'P' else (col * abs(vec[1]) / ln if ln > 0 else 0)
            want.append(min(1.0, g))
        r = c.run('_' + mission[:4].lower(), secs=1, throttle=0, nostart=True, mission=mission,
                  env={'MW2_CONFIG': titanium_cfg('titanium_lights_' + mission[:4].lower(), tdir),
                       'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEXTURES': 'titanium'})
        lm = re.search(r'titanium: lights amb ([\d.]+) ([\d.]+) ([\d.]+) wa (\d) ([\d.]+) ([\d.]+) ([\d.]+) wb (\d) ([\d.]+) ([\d.]+) ([\d.]+) '
                       r'ground ([\d.]+) ([\d.]+) ([\d.]+)', r.out)
        c(lm is not None, '%s: the lights line' % mission)
        if not lm:
            continue
        got = [float(x) for x in lm.groups()]
        c(all(abs(got[i] - amb[i] / 255.0) < 0.002 for i in range(3)), '%s: amb / 255' % mission, str(got[:3]))
        c(int(got[3]) == (2 if lights[0][3] == 'P' else 1) and int(got[7]) == (2 if lights[1][3] == 'P' else 1), '%s: light types' % mission)
        c(all(abs(got[11 + i] - want[i]) < 0.002 for i in range(3)), '%s: the ground colour' % mission, 'got %s want %s' % (got[11:14], want))


@sequence
def titanium_smoke_and_lights(c):
    """TEXTURES TITANIUM, an LRM volley (group fire): the missiles leave the Titanium smoke (particle.PID emitters, mercsw
    0x1004df04 / 0x1004d7ba) and their blasts light the objects (0x100123cd: point lights (0.6, 0.6, 0.2), +-200 m); with
    MW2_NO_PARTICLES none. Needs particle.PID beside the Titanium MW2.PRJ (or in its install folder) - skipped without"""
    tdir = titanium_dir()
    pid = None
    for d in (tdir, os.path.dirname(os.path.realpath(os.path.join(tdir, 'MW2.PRJ'))) if tdir else None):
        if d and os.path.exists(os.path.join(d, 'particle.PID')):
            pid = os.path.join(d, 'particle.PID')
    if not tdir or not pid:
        c.note('no titanium/ folder or no particle.PID: skipped')
        return
    tmp = os.path.join(OUT, 'titanium_smoke_dir')   # the three files side by side
    os.makedirs(tmp, exist_ok=True)
    for fn, src in (('MW2.PRJ', os.path.join(tdir, 'MW2.PRJ')), ('SKYGND.PAR', os.path.join(tdir, 'SKYGND.PAR')), ('particle.PID', pid)):
        dst = os.path.join(tmp, fn)
        if not os.path.exists(dst):
            os.symlink(os.path.realpath(src), dst)
    shots = [(3.6, 'smoke')]
    keys, hold = [(2.5, 'backslash')], [(2.8, 3.0, 'space')]
    env = titanium_chase_env('titanium_smoke', tmp, 4)
    r = c.run(secs=4, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, keys=keys, hold=hold, env=env)
    c(re.search(r'titanium: missile smoke from ([\d.]+) s', r.out) is not None, 'the missiles smoke', r.out[-300:])
    t = c.run('_light', secs=5, throttle=0, nostart=True, mission='CYANSCN1', keys=keys,
              hold=[(1.0, 2.4, 'up')] + hold, env=titanium_chase_env('titanium_smoke_light', tmp, 5))   # (torso down: it lands)
    c('titanium: explosion light at' in t.out, 'an explosion light (the volley\'s blasts on the ground)')
    env2 = titanium_chase_env('titanium_smoke_off', tmp, 4)
    env2['MW2_NO_PARTICLES'] = '1'
    o = c.run('_off', secs=4, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, keys=keys, hold=hold, env=env2)
    c('missile smoke' not in o.out, 'MW2_NO_PARTICLES: none')
    d = mean_diff(r.shots.get('smoke'), o.shots.get('smoke'), box=(0.3, 0.25, 0.7, 0.7))
    c(d > 1.0, 'the trails show (the picture differs from the one without particles)', 'mean diff %.2f' % d)
    c.note('trail box mean diff with / without the particles: %.2f' % d)
@sequence
def powerup_snow_clipped(c):
    """display damage while the windows close / open (0x10021730 / 0x10011aa0 set the window record to the moving box,
    then 0x10021300 / 0x10011720 -> 0x10021710 / 0x10011a40 -> 0x100022f0 draws SNOWCLR at the window's top-left,
    clipped to it): with the target viewer (13) and the viewport window (2) at level 3, the static shows in the
    closing boxes too, and none outside them"""
    grey = lambda r, g, b: (b > r + 60) & (b > g + 60)   # SNOWCLR's blue specks (the sand and the black box have none)
    tbox, tout = (0.06, 0.79, 0.17, 0.83), (0.045, 0.735, 0.19, 0.745)   # target display: centre band / its top rows
    vbox, vout = (0.83, 0.79, 0.95, 0.83), (0.815, 0.733, 0.965, 0.743)
    shots = [(UP - 0.5, 'up'), (UP + 0.15, 'closing'), (UP + 0.3, 'closing2')]
    r = c.run(secs=UP + 1, keys=[(UP - 0.75, 'e'), (UP, 's')], shots=shots, size='1024x768',
              env={'MW2_VPORT': '1', 'MW2_TEST_DISPLAY': '%g:13:3,%g:2:3' % (UP - 3, UP - 3)})
    for nm in ('up', 'closing', 'closing2'):
        c(count_px(r.shots[nm], grey, tbox) > 50, nm + ': static in the target display', '%d px' % count_px(r.shots[nm], grey, tbox))
        c(count_px(r.shots[nm], grey, vbox) > 50, nm + ': static in the viewport window', '%d px' % count_px(r.shots[nm], grey, vbox))
    c(r.at(UP - 0.5).get('tgt', -1) >= 0, 'a target selected', 'tgt %s' % r.at(UP - 0.5).get('tgt'))
    whole = (0.035, 0.73, 0.2, 0.895)
    fu = count_px(r.shots['up'], grey, whole)
    c(fu > 500, 'full size: the static fills the target display', '%d px' % fu)
    for nm in ('closing', 'closing2'):
        c(count_px(r.shots[nm], grey, tout) < 10, nm + ': none outside the closing target box', '%d px' % count_px(r.shots[nm], grey, tout))
        c(count_px(r.shots[nm], grey, vout) < 10, nm + ': none outside the closing viewport box', '%d px' % count_px(r.shots[nm], grey, vout))


@sequence
def damage_outline_from_hud_record(c):
    """the damage outline is the SHP the mech's HUD record names: value 11 (+0x28) = the outline's ID in the 320x200
    set, + 1 / + 2 the 640x480 / 1024x768 sets (loader 0x100403a0 -> 0x101de8e0, read by 0x1001b230 / 0x1001b620 with
    the set index 0x102453c8); values 12 / 13 are 0 in every record and unread. The Warhawk's record names WARKDMG,
    the Timber Wolf's TIMBDMG: each player's outline shows in the bottom-right box"""
    box = (0.80, 0.72, 0.98, 0.92)
    lit = lambda r, g, b: (r + g + b > 150) & ((abs(r - g) > 40) | (abs(g - b) > 40))   # the outline's colours, not the sand
    for mech in ('timbrwlf/tbr00std', 'warhawk/whk00std'):
        nm = mech.split('/')[0]
        r = c.run('_' + nm, secs=UP + 1, mech=mech, shots=[(UP, 'o')], size='1024x768')
        n = count_px(r.shots['o'], lit, box)
        c(n > 300, nm + ': its damage outline drawn', '%d px' % n)


@sequence
def dos_damage_outline_includes_region_edges(c):
    """The damaged Mad Dog torso uses the original inclusive tint rectangle."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1876, 14)))
    run = c.run(secs=1862 / 182, throttle=-9, twist=-999, mission='AMY_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3')],
                hold=[(1561 / 182, 1687 / 182, 'right')],
                shots=[(1827 / 182, 'torso')], env={'MW2_CLAN': '0', 'MW2_RENDER': '640x480',
                                                     'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
    yellow = (255, 215, 0)
    expected = {(573, 358): yellow, (573, 368): yellow,
                (573, 376): yellow, (579, 376): yellow, (583, 376): yellow,
                (570, 376): (60, 44, 44)}
    with Image.open(run.shots['torso']) as image:
        colours = {point: image.getpixel(point) for point in expected}
    c(colours == expected, 'the front torso outline follows the native damage tint', str(colours))


@sequence
def hud_mission_palette(c):
    """the HUD is drawn in the mission's palette, not the COCKPIT record: the engine's 16-bit table 0x10260324 is filled
    only by 0x1002ac40 (RGB555 of the current PALG slot's PAL record), DOS draws in the VGA palette (DOSBox YELLSCN1:
    viewport frame 0,0,199 and the bars' light blue 0,48,215 = YELL_DA 6 / 7; COCKPIT has 0,0,190 / 60,60,255). The
    cold heat bar's light band (index 7): YELL_DA 0,12,53 -> 0,48,215; FUCH 0,12,56 -> 0,48,227; SILV 2,12,49 -> 8,48,199"""
    box = (0.3, 0.75, 0.7, 0.95)
    exact = lambda rgb: (lambda r, g, b: (abs(r - rgb[0]) <= 2) & (abs(g - rgb[1]) <= 2) & (abs(b - rgb[2]) <= 2))
    for scene, rgb in (('YELLSCN1', (0, 48, 215)), ('FUCHSCN1', (0, 48, 227)), ('SILVSCN1', (8, 48, 199))):
        r = c.run('_' + scene, secs=UP + 0.5, mission=scene, shots=[(UP, 'h')], size='1024x768', env={'MW2_DEBUG_HUDPAL': '1'})
        n, old = count_px(r.shots['h'], exact(rgb), box), count_px(r.shots['h'], exact((60, 60, 255)), box)
        c(n > 100 and old < 20, scene + ': the heat bar in the mission palette', '%d px %s, %d px COCKPIT 60,60,255' % (n, rgb, old))


@sequence
def hud_sprite_set_by_size(c):
    """the HUD sprite set (SHP ID + 0 / 1 / 2): the engine takes the entry of 320x200 / 640x480 / 1024x768 (0x102492a0)
    nearest the screen by |dw| + |dh|, the first of equals (0x100024b0 -> 0x102453c8); the port applies it to the
    drawable size: 640x480 and 800x600 the 6 set, 1024x768, 960x720 and 1280x720 the K set"""
    for size, want in (('640x480', '6'), ('800x600', '6'), ('960x720', 'K'), ('1280x720', 'K'), ('1024x768', 'K')):
        r = c.run('_' + size, secs=1, size=size, shots=[(0.5, 's')], nostart=True, env={'MW2_DEBUG_HUDPAL': '1'})
        m = re.search(r"hud set: '(\w*)' for (\d+)x(\d+)", r.out)
        c(m is not None and m.group(1) == want, size + ': the ' + want + ' set', m.group(0) if m else 'no line')


@sequence
def dos_startup_vision(c):
    """DOS accepts light amplification during power-up and delays image enhancement."""
    keys = [(1, 'w'), (2, 'l'), (3, 'w'), (4, 'u'), (4.5, '2'), (5.5, '1'), (10, '2')]
    r = c.run(secs=11, throttle=0, dos_look=True, keys=keys, dump='/0.1', files=voice_off_cfg())
    times = (1.3, 2.3, 3.3, 4.8, 5.8, 10.4)
    states = [r.at(t) for t in times]
    c(all(s.get('pow') == 1 for s in states[:-1]) and states[-1].get('pow') == 2,
      'the test tries both menu and keyboard input during startup')
    vision = [s.get('vision') for s in states]
    c(vision == [0, 1, 1, 1, 0, 2], 'enhancement is blocked during startup and works once online', str(vision))


@sequence
def command_panels(c):
    """the in-mission panels (menu records 0x102653f0; layout 0x10065580, draw 0x10065df0): u (USER_MENU) opens SYSTEMS
    STATUS (menu 5) - Light Amplification / Image Enhancement / HUD / Auto Eject toggled by their digits, the panel
    stays; b the COMMAND COMPUTER root (NO STAR MATES with no live mate), Ctrl+F2 COMMAND POINT 2 (NOT AVAILABLE); a key
    closes its own menu. Layout as DOSBox YELLSCN1 at 1024 x 768: COMMAND POINT 2 title at 225,241 px, rows from 276
    every 23; SYSTEMS STATUS title 563,267, rows from 309 every 28"""
    keys = [(UP, 'u'), (UP + 0.5, '1'), (UP + 1.0, '4'), (UP + 1.5, 'u'), (UP + 2.0, 'b'), (UP + 2.5, 'esc'), (UP + 3.0, 'ctrl+f2')]
    shots = [(UP + 0.3, 'sys'), (UP + 2.3, 'root'), (UP + 3.3, 'pt2')]
    r = c.run(secs=UP + 3.6, keys=keys, shots=shots, size='1024x768', env={'MW2_CC_TRACE': '1'})
    at = lambda t: r.at(t)
    c(at(UP + 0.2).get('cc') == 100, 'u: SYSTEMS STATUS', 'cc %s' % at(UP + 0.2).get('cc'))
    c(at(UP + 0.7).get('vision') == 1 and at(UP + 0.7).get('cc') == 100, '1: light amplification on, the panel stays',
      'vision %s cc %s' % (at(UP + 0.7).get('vision'), at(UP + 0.7).get('cc')))
    c(at(UP + 1.2).get('autoeject') == 1, '4: auto eject on', 'autoeject %s' % at(UP + 1.2).get('autoeject'))
    c(at(UP + 1.7).get('cc') == -1, 'u again: closed', 'cc %s' % at(UP + 1.7).get('cc'))
    c(at(UP + 2.2).get('cc') == 0, 'b: the COMMAND COMPUTER root', 'cc %s' % at(UP + 2.2).get('cc'))
    c(at(UP + 2.7).get('cc') == -1, 'Esc: closed', 'cc %s' % at(UP + 2.7).get('cc'))
    c(at(UP + 3.2).get('cc') == 3, 'Ctrl+F2: COMMAND POINT 2', 'cc %s' % at(UP + 3.2).get('cc'))
    lay = re.findall(r'cc layout: title ([\d.]+),([\d.]+) rows ([\d.]+),([\d.]+) pitch ([\d.]+)', r.out)
    sysl = [tuple(float(x) for x in l) for l in lay if float(l[0]) > 300]
    cpl = [tuple(float(x) for x in l) for l in lay if float(l[0]) < 300]
    c(sysl and abs(sysl[0][0] - 563 * 0.625) < 0.2 and abs(sysl[0][1] - 267 * 0.625) < 0.2 and abs(sysl[0][3] - 309 * 0.625) < 0.2
      and abs(sysl[0][4] - 28 * 0.625) < 0.01, 'SYSTEMS STATUS at the DOS place', str(sysl[:1]))
    c(cpl and abs(cpl[0][0] - 225 * 0.625) < 0.2 and abs(cpl[0][1] - 241 * 0.625) < 0.2 and abs(cpl[0][3] - 276 * 0.625) < 0.2
      and abs(cpl[0][4] - 23 * 0.625) < 0.01, 'COMMAND COMPUTER at the DOS place', str(cpl[:1]))


@sequence
def umber_gunship_target_display(c):
    """Both Umber Wall gunship models stay centred at their posed flight height."""
    from PIL import Image
    for actor in (5, 6):
        run = c.run('_%d' % actor, secs=3, mission='UMBESCN1', dos_look=True, nostart=True, size='640x480',
                    shots=[(1.25, 'early'), (2.5, 'late')],
                    env={'MW2_TEST_TARGET': str(actor), 'MW2_TEST_AIM': '%d,48000,0' % actor})
        for shot in ('early', 'late'):
            with Image.open(run.shots[shot]) as image:
                crop = image.crop((21, 350, 122, 428))
                pixels = crop.load()
                blue = [(x, y) for y in range(crop.height) for x in range(crop.width)
                        if pixels[x, y][0] < 60 and pixels[x, y][1] < 100 and pixels[x, y][2] > 150]
            inside = bool(blue) and all(5 < x < 95 and 15 < y < 64 for x, y in blue)
            c(len(blue) >= 80 and inside, 'gunship %d remains inside the display (%s)' % (actor, shot),
              '%d blue pixels, inside=%s' % (len(blue), inside))


@sequence
def temper_edge_dropship_target_display(c):
    """Friendly targeting F, T, T shows the departing Wolf DropShip in DOS mode."""
    run = c.run(secs=12, mission='TAUPSCN1', dos_look=True, size='640x480',
                keys=[(7.7, 'f'), (8.5, 't'), (9.9, 't')],
                shots=[(10.45, 'near'), (11.8, 'departing')],
                env={'MW2_RENDER': '640x480', 'MW2_TEST_WATCH': '0:2'})
    c([run.at(time)['tgt'] for time in (8.25, 9.05, 10.45)] == [0, 1, 2],
      'the normal target cycle reaches the friendly DropShip')
    for shot in ('near', 'departing'):
        blue = count_px(run.shots[shot], lambda r, g, b: (r < 60) & (g < 90) & (b > 150),
                        (21 / 640, 350 / 480, 122 / 640, 428 / 480))
        c(blue > 300, 'the DropShip wireframe is visible while it departs', '%s %d blue pixels' % (shot, blue))
    near = run.at(10.45)
    distance = math.hypot(near['tgt_range'], near['a_draw'] - near['y'] - 550)
    c(distance - near['tgt_range'] > 2000 and abs(near['viewer_range'] - distance) <= 10,
      'the range readout includes the DropShip flight height', str((near['viewer_range'], distance)))


@sequence
def umber_hovertrain_running_lights(c):
    """The driver's carriage carries two point lights with opposite colour phases."""
    from PIL import Image
    run = c.run(secs=5.1, mission='UMBESCN1', dos_look=True, nostart=True, size='640x480',
                keys=[(1.8, 'l'), (3.67, 'l')],
                shots=[(0.4, 'blue_left'), (0.82, 'red_left'), (3.08, 'amplified'),
                       (3.37, 'amplified_swap'), (4.75, 'returned')],
                env={'MW2_START': '2000,22500', 'MW2_START_HEADING': '0', 'MW2_RENDER': '640x480'})
    reds = {(125, 0, 0), (211, 0, 0), (255, 24, 24)}
    blues = {(0, 0, 199), (0, 48, 215), (0, 85, 223)}
    amplified_reds = {(20, 146, 48), (8, 203, 69), (0, 255, 85)}
    amplified_blues = {(36, 255, 105), (52, 251, 113), (69, 251, 121)}
    expected = [('blue_left', (blues, reds)), ('red_left', (reds, blues)),
                ('amplified', (amplified_reds, amplified_blues)), ('amplified_swap', (amplified_blues, amplified_reds)),
                ('returned', (blues, reds))]
    for shot, colours in expected:
        with Image.open(run.shots[shot]) as image:
            counts = [sum(count for count, colour in image.crop((left, 235, right, 270)).getcolors(2048)
                          if colour in palette)
                      for (left, right), palette in zip(((230, 280), (365, 410)), colours)]
        c(all(1 <= n <= 6 for n in counts), 'both lights use their current animation and palette colours', '%s %s' % (shot, counts))


@sequence
def umber_star_two_retaliation_priority(c):
    """The first Star 2 mech attacked responds, and its mate stays on the Hovertrain."""
    for first, second, bearing in ((1, 2, 0), (2, 1, 90)):
        for actor in (first, second):
            env = {'MW2_TEST_NODE_OK': '2:4:2', 'MW2_TEST_AIM': f'{first},7000,0,{bearing}',
                   'MW2_TEST_WATCH': f'2:{first}', 'MW2_TEST_THREAT': f'5:{second}',
                   'MW2_WATCH_ACTOR': str(actor), 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'}
            run = c.run(f'_{first}_{actor}', secs=6, mission='UMBESCN1', dos_look=True,
                        nostart=True, throttle=0, mech='maddog/mdg00std', dump='/0.1',
                        hold=[(3.7, 4.2, 'space')], env=env)
            before = run.at(3.5)
            hit = run.at(4.4)
            after = run.at(5.5)
            order = before.get('w_order', 0)
            c(order >> 16 == 4 and before.get('w_focus') == -2,
              f'actor {actor} starts on the convoy order', str((order, before.get('w_focus'))))
            c(before.get('a_armor') and hit.get('a_armor') and before['a_armor'] != hit['a_armor'],
              f'player fire damages actor {first}', str((before.get('a_armor'), hit.get('a_armor'))))
            expected = (-1 if actor == first else -2, order)
            for frame in (hit, after):
                actual = frame.get('w_focus'), frame.get('w_order')
                c(actual == expected, f'with actor {first} hit first, actor {actor} has the DOS assignment', str(actual))


@sequence
def target_viewer_camera(c):
    """the target viewer's model (DOS 0x30220 -> 0x28810(7, 0x20000, camera, object); 3Dfx 0x10021300 -> 0x1001bc50): a
    perspective view from 3 x the target's radius back along the player's bearing, level at the target's point, zoom 2
    (focal = the window's width), in colour 7, hidden edges removed (each polygon filled black, back to front) - not fitted
    to the box: DOSBox YELLSCN1 (e, the Nova 1.11 km off) shows the Nova filling the box, its legs cut off by the bottom
    edge (docs/reference/target_viewer_dos_vs_port.png)"""
    blue = lambda r, g, b: (b > 150) & (r < 60) & (g < 90)
    box = (0.035, 0.73, 0.19, 0.9)
    r = c.run(secs=UP + 1.5, shots=[(UP + 1.0, 'tv')], size='1024x768', dos_look=True, env={'MW2_TEST_TARGET': '0'})   # the Nova
    n = count_px(r.shots['tv'], blue, box)
    c(n > 400, 'the wireframe drawn', '%d px' % n)
    dim = count_px(r.shots['tv'], lambda R, G, B: (R == 0) & (B > 0) & (B < 215), (0.035, 0.73, 0.19, 0.89))
    c(dim == 0, 'the DOS wireframe uses solid palette pixels', '%d dim blue pixels' % dim)
    bot = count_px(r.shots['tv'], lambda R, G, B: ((B > 150) & (R < 60) & (G < 90)) | ((R > 150) & (G > 120) & (B < 60)), (0.045, 0.885, 0.185, 0.893))
    c(bot > 5, 'the model reaches the bottom edge (cut off, as DOS)', '%d px on the bottom rows' % bot)


@sequence
def powervr_target_panel(c):
    """Silent Thunder's original targeting display and the Stormcrow's blue-gray cockpit struts."""
    for mode in ('640x480', '1280x720'):
        result = c.run('_' + mode, secs=2, mission='PINKSCN1', look='pvr', nostart=True, size=mode,
                       mech='strmcrow/stm00std',
                       env={'MW2_TEST_TARGET': '0', 'MW2_HUD_LAYOUT': 'wide', 'MW2_CLAN': '1'})
        path = result.shots['final']
        w, h = map(int, mode.split('x'))
        def box(x0, y0, x1, y1):
            return x0 * h / (480 * w), y0 / 480, x1 * h / (480 * w), y1 / 480
        blue = count_px(path, lambda r, g, b: (b > 80) & (b > r + 65) & (b > g + 40), box(37, 357, 123, 444))
        name = count_px(path, lambda r, g, b: (r > 95) & (g < r / 2) & (b < r / 2), box(32, 327, 128, 350))
        distance = count_px(path, lambda r, g, b: (g > 95) & (r < g / 2) & (b < g / 2), box(32, 450, 128, 474))
        c(result.last.get('tgt') == 0 and blue > 600 and name > 25 and distance > 25,
          mode + ' target picture, name and range', f'{blue} blue, {name} red, {distance} green pixels')
        if mode == '640x480':
            struts = count_px(path, lambda r, g, b: (b > r + 10) & (g > r + 5), box(302, 355, 341, 370))
            c(struts > 400, 'Stormcrow uses the cockpit model’s blue-gray material', f'{struts} blue-gray pixels')


@sequence
def stock_3d_cockpit_and_target_panel(c):
    """The five stock accelerator editions agree on the Stormcrow's strut material.
    The four non-SGL editions draw mode 1 as a wireframe and mode 2 as a textured model.
    """
    from PIL import Image, ImageStat
    panes = (21 / 640, 350 / 480, 122 / 640, 428 / 480)
    struts = (302 / 640, 355 / 480, 341 / 640, 370 / 480)
    for ed, options in (('3dfx', {'look3dfx': True}), ('ati', {'lookati': True}),
                        ('s3', {'look': 's3'}), ('mga', {'look': 'mga'})):
        result = c.run('_' + ed, secs=2.5, throttle=0, nostart=True, size='640x480', mission='PINKSCN1',
                       mech='strmcrow/stm00std', keys=[(1.2, 'f4')], shots=[(1, 'wire'), (2.2, 'texture')],
                       env={'MW2_CLAN': '1', 'MW2_TEST_TARGET': '0'}, **options)
        blue_gray = count_px(result.shots['wire'], lambda r, g, b: (b > r + 10) & (g > r + 5), struts)
        blue = count_px(result.shots['wire'], lambda r, g, b: (b > 90) & (b > r + 55) & (b > g + 40), panes)
        coloured = count_px(result.shots['texture'], lambda r, g, b: (r > 25) & (b < r + 30), panes)
        c(blue_gray > 400, ed + ' shows the blue-gray cockpit struts', f'{blue_gray} pixels')
        c(result.last.get('tgt') == 0 and 800 < blue < 1700,
          ed + ' shows the Kit Fox wireframe in the first mode', f'{blue} blue pixels')
        c(coloured > 200, ed + ' still draws the textured Kit Fox in the second mode', f'{coloured} pixels')
        if ed == '3dfx':
            with Image.open(result.shots['wire']) as im:
                underside = sum(ImageStat.Stat(im.crop((80, 220, 220, 260))).mean)
                hull = sum(ImageStat.Stat(im.crop((284, 169, 365, 211))).mean)
            c(hull > 0 and underside / hull < 0.48, 'the DropShip underside stays in shadow',
              f'underside to hull brightness {underside / max(hull, 1):.2f}')


@sequence
def powervr_mission_fog(c):
    """Use each mission's authored density. The Silent Thunder sky veil gently changes its sky color."""
    sky = (570 / 640, 110 / 480, 630 / 640, 145 / 480)
    for mission, expected, clan in (('GOLDSCN1', 0.002415, '0'),
                                    ('PINKSCN1', 0.000148, '1'),
                                    ('FUCHSCN1', 0.0, '1')):
        shots = []
        for kind in ('authored', 'off'):
            env = {'MW2_CLAN': clan, 'MW2_TEST_SKY_STILL': '1'}
            if kind == 'off':
                env['MW2_SKYGND_FOG'] = ''
            result = c.run('_' + mission + '_' + kind, secs=1.3, throttle=0, nostart=True, size='640x480',
                           mission=mission, mech='strmcrow/stm00std', look='pvr', env=env)
            density = expected if kind == 'authored' else 0
            c(abs(result.last.get('fog', -1) - density) < 1e-8, mission + ' ' + kind + ' density')
            if mission == 'GOLDSCN1' and kind == 'authored':
                c(result.last.get('ambient') == 0, 'Golden Spade uses the original zero ambient light')
                c(result.last.get('fog_rgb') == '0.000000,0.015625,0.015625',
                  'Golden Spade fog RGB matches the original SGL call', str(result.last.get('fog_rgb')))
            shots.append(result.shots['final'])
        difference = mean_diff(*shots, (0, 0, 1, 1))
        c(difference > 2 if expected else difference == 0,
          mission + ' authored fog changes the frame only when present', f'RGB difference {difference:.2f}')
        if mission == 'PINKSCN1':
            difference = mean_diff(*shots, sky)
            c(1 < difference < 14, 'the lit haze plane changes the distant sky without bleaching it',
              f'RGB difference {difference:.2f}')


@sequence
def modern_renderer(c):
    """Modern keeps the stock assets, authored fog and simulation while extending the scene range."""
    cfg = os.path.join(OUT, c.name, 'mw2port.cfg')
    os.makedirs(os.path.dirname(cfg), exist_ok=True)
    with open(cfg, 'w') as f:
        f.write('game=%s\naa=4\n' % GAME)
    common = {'MW2_CONFIG': cfg, 'MW2_TEST_SKY_STILL': '1'}
    switched = c.run('_live', secs=3, throttle=0, nostart=True, size='960x540',
                     env=dict(common, MW2_TEST_VIDEO='0.5:modern+titanium,2:enhanced'))
    if 'gpu: OpenGL' in switched.out:
        c('video mode: modern' not in switched.out, 'legacy OpenGL does not switch to Modern')
        return
    c('video mode: modern, textures original' in switched.out and
      'video mode: enhanced, textures original' in switched.out, 'switch to Modern and back during the same flight')
    modern = switched.at(1.5)
    c(modern.get('viewfar') == 50000 and modern.get('draw_far') == 100000,
      'Yellow Jacket extends the scene range from 500 m to 1 km', str(modern.get('draw_far')))
    c('draw_far' not in switched.last and switched.last.get('viewfar') == modern.get('viewfar'),
      'the authored range is preserved through both switches')
    for mission, fog in (('GOLDSCN1', 0.002415), ('PINKSCN1', 0.000148), ('FUCHSCN1', 0.0)):
        result = c.run('_' + mission, secs=0.5, throttle=0, nostart=True, size='960x540', mission=mission,
                       mech='strmcrow/stm00std', edition='modern',
                       env=dict(common, MW2_SKYGND_FOG=os.path.join(GAME, '3d', 'pvr', 'skygnd.par')))
        c(abs(result.last.get('fog', -1) - fog) < 1e-8, mission + ' uses its authored PowerVR fog density')
        if mission == 'GOLDSCN1':
            c(result.last.get('ambient') == 0.35, 'Modern keeps the Enhanced ambient fill on Golden Spade')
        if mission == 'PINKSCN1':
            has_matrox = os.path.exists(os.path.join(GAME, '3d', 'mga', 'MW2.PRJ'))
            expected = '256x256' if has_matrox else '128x128'
            c(result.last.get('ground_tex') == expected,
              'Silent Thunder uses the largest installed stock ground texture', str(result.last.get('ground_tex')))


@sequence
def dos_target_viewer_draw_order(c):
    """All pixels in the original Falcon Firemoth's target display at 640 by 480."""
    from hashlib import sha256
    from PIL import Image
    ticks = ' '.join(str(t) for t in range(168, 1765, 14))
    r = c.run(secs=9.6, dos_look=True, size='640x480', throttle=0, twist=0,
              keys=[(1393 / 182, 'e')], shots=[(1463 / 182, 'firemoth')],
              env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    with Image.open(r.shots['firemoth']) as shot:
        crop = shot.convert('RGB').crop((21, 350, 122, 428))
        digest = sha256(crop.tobytes()).hexdigest()
    native = '867f21c1cc28c33085d8f17a1103e120fbfc49f8a6a568b90fd83eff1803e261'
    c(digest == native, 'the entire Firemoth target display matches DOS', digest)


@sequence
def inspect_target(c):
    """INSPECT_TARGET (i; engine 0x1001d510, DOS 0x2a7xx): inspected when the horizontal distance is under the unit's
    radius (+0xe8 = MGEO int[6], the Nova 600) + 200 m; the viewer's text line (0x10020e40) then shows what the target
    holds - a mech its GPS 4th string (unit +0xfe: the pilot) - for 0x16a ticks; again (inspected before, 3) the same;
    beyond: "Out of range" and "Target is beyond inspection radius" (0x10020eac -> 0x10031870(0x14, -1)); a success posts
    no message (no caller of message 19) """
    env = {'MW2_TEST_TARGET': '0', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_IMMOBILE': '0.1:0'}
    r = c.run(secs=UP + 2, keys=[(UP, 'i'), (UP + 1, 'i')], env=dict(env, MW2_TEST_AIM='0,20500,0'))
    ins = re.findall(r'INSPECT r=(\d) text=(.*)', r.out)
    c(len(ins) == 2 and ins[0] == ('1', 'St.Cpt.Haines') and ins[1][0] == '3', '205 m from the Nova: inspected, the pilot shown; again: 3', str(ins))
    c(r.msg_time('Inspection successful') is None, 'no message (the table\'s entry 19 is never posted: the viewer line only)', str(r.msgs[-3:]))
    r = c.run('_far', secs=UP + 1, keys=[(UP, 'i')], env=dict(env, MW2_TEST_AIM='0,20750,0'))
    ins = re.findall(r'INSPECT r=(\d) text=(.*)', r.out)
    c(ins == [('2', 'Out of range')], '207.5 m: out of range', str(ins))
    c(r.msg_time('beyond inspection radius') is not None, 'the message', str(r.msgs[-3:]))


@sequence
def dos_inspection_requires_intact_mech(c):
    """The original selector rejects a destroyed mech before an inspection can be awarded."""
    for destroyed, expected in ((False, '1'), (True, '0')):
        env = {'MW2_TEST_AIM': '0,5000,0', 'MW2_TEST_TARGET': '0',
               'MW2_TEST_PASSIVE': '1', 'MW2_TEST_WATCH': '0.1:0'}
        if destroyed:
            env['MW2_TEST_AHIT'] = '2:0:3:11:40'
        run = c.run(f'_{destroyed}', secs=3.5, mission='YELLSCN1', dos_look=True, throttle=0,
                    twist=0, nostart=True, keys=[(2.05, 'i')], dump='/0.05', env=env)
        actual = re.findall(r'^INSPECT r=(\d)', run.out, re.M)
        c(run.at(1.5).get('tgt') == 0 and run.last.get('a_dead') == int(destroyed),
          'the target was selected before the inspection attempt')
        c(actual == [expected], 'inspection matches the original result for the target state', str(actual))


@sequence
def key_ramps(c):
    """the key ramp (0x10039ee0 / DOS 0x486e0) with the control table's shifts (0x10256540 +0x18: legs_pan_delta 7,
    pilot_pan 5, zoom_factor 6), per frame at 30 fps: legs (a _delta control: value = 2 x min(value + step, 0.5) a frame)
    reach full turn on the 4th frame - 6-7 frames held turn 11-14 degrees, 11-12 frames 26-29 (DOSBox taps of 0.2 / 0.35 s:
    7-9 / 21 - about 1.5 frames less held); pilot pan 0.15 s a few degrees, 0.6 s about 70 (DOS: a few / well round); a Z
    tap of 3-4 frames zooms 1.00 -> 1.16-1.27 (DOSBox 0.12 s: 1.17)"""
    hold = [(UP, UP + 0.2, 'left'), (UP + 2, UP + 2.35, 'left'), (UP + 4, UP + 4.15, 'ctrl+right'), (UP + 5, UP + 5.6, 'ctrl+left'),
            (UP + 7, UP + 7.12, 'z')]
    r = c.run(secs=UP + 8, throttle=0, hold=hold, env={'MW2_RAMP_TRACE': '1'}, dump='/0.05')
    ramp = [dict((k, float(v)) for k, v in (kv.split('=') for kv in l.split()[1:])) for l in r.out.splitlines() if l.startswith('RAMP ')]
    def at(t, key):
        for d in ramp:
            if d['t'] >= t:
                return d[key]
        return ramp[-1][key] if ramp else 0
    def hd(t):
        return r.at(t)['heading']
    t1 = abs(hd(UP + 1) - hd(UP - 0.2))
    t2 = abs(hd(UP + 3) - hd(UP + 1.8))
    # frames held: 0.2 s = 6-7, 0.35 s = 11-12 (the hold's both ends): 0.071 + 0.213 + 0.497 + 1 + ... of 90 deg/s / 30
    c(9 < t1 < 15, '0.2 s legs tap: 11-14 degrees (DOSBox 7-9, its key timing shorter)', '%.1f' % t1)
    c(22 < t2 < 30, '0.35 s legs tap: 26-29 degrees (DOSBox 21)', '%.1f' % t2)
    p1, p2 = at(UP + 4.5, 'pan'), at(UP + 5.9, 'pan')
    c(0.5 < p1 < 10, 'pilot pan 0.15 s: a few degrees', '%.1f' % p1)
    c(p2 < -50, 'pilot pan 0.6 s back: well round the other way', '%.1f' % p2)
    z = at(UP + 7.5, 'zoom')
    c(1.10 < z < 1.30, 'Z 0.12 s (3-4 frames): zoom 1.16-1.27 (DOSBox 1.17)', '%.3f' % z)
@sequence
def overheat_alarm_and_viewzoom(c):
    """agent U: MECOVHW1 0xe9 - the 3Dfx (0x10015f50) sounds it with the shutdown sequence only (message 3), DOS
    0x00024f90 also with the 66 'Heat level critical' warning (DOSBox YELLSCN1: two alarms 0.7-1.2 s apart, the shutdown
    6 s after the second) - so twice in the DOS look, once in the 3D looks; VIEWZOOM 0x147 on any change of the camera's
    zoom (0x1002df60): the cockpit zoom factor and the external camera's 1.0 (mode 1, 0x1002e280)"""
    def sounds(r, i):
        return [float(m.group(1)) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd %d ' % i, r.out)]
    for dos in (False, True):
        r = c.run('_dos' if dos else '_3d', secs=16, keys=[(8.5, 'backslash')], hold=heat_pulses(9, 13), dos_look=dos,
                  env={'MW2_SFX_LOG': '1'})
        al = sounds(r, 0xe9)
        pend = next((s2['t'] for s2 in r.states if s2.get('pend')), None)
        c(pend is not None, ('DOS' if dos else '3D') + ': shutdown sequence started')
        c(len(al) == (2 if dos else 1), ('DOS' if dos else '3D') + ': MECOVHW1 %s' % ('at the warning and the sequence' if dos else 'with the sequence only'), str(al))
        if al and pend is not None:
            c(abs(al[-1] - pend) < 0.3, ('DOS' if dos else '3D') + ': the last alarm as the sequence starts', '%s vs %.2f' % (al, pend))
    r = c.run('_zoom', secs=12, nostart=True, hold=[(3.0, 3.4, 'z'), (6, 6.05, 'kpmultiply')], keys=[(4.5, 'ctrl+z'), (6.3, 'f10')],
              env={'MW2_SFX_LOG': '1', 'MW2_GROUPS': '1:0,1,2,3,4,5,6,7;3:8,9'})
    vz = sounds(r, 0x147)
    c([t for t in vz if 3.0 <= t < 3.5], 'VIEWZOOM while the zoom key changes the cockpit zoom', str(vz))
    c([t for t in vz if 4.5 <= t < 4.6], 'VIEWZOOM on COCKPIT_RESET_ZOOM', str(vz))
    c(r.at(6.5)['camode'] == 3 and [t for t in vz if 6.3 <= t < 6.45], 'VIEWZOOM entering the ordnance camera (zoom 2.0)', str(vz))
    back = next((s2['t'] for s2 in r.states if s2['t'] > 6.5 and s2['camode'] == 0), None)
    c(back is not None and [t for t in vz if back - 0.3 <= t <= back + 0.05], 'VIEWZOOM back in the cockpit (1.0)', '%s back %s' % (vz, back))


@sequence
def gait_sounds(c):
    """agent U: the player's gait sounds by the engine's rule (0x1000b4e0, table 0x1024b2b8 indexed by the sequence
    playing +0x84 and the one asked for +0x88): full throttle from standing STOP2WLK 302 at once and WALK2RUN 328 as the
    run sequence starts; stop: RUN2WLK 282, then WLK2STOP 335 when the stride has gone back to the walk; reverse from
    standing: STOP2REV 301 as the reverse sequence starts (nothing on the request); stop: REV2STOP 281"""
    r = c.run(secs=31, keys=[(9, '0'), (15, '1'), (20, '5'), (20.034, 'backspace'), (26, '1')], env={'MW2_SFX_LOG': '1', 'MW2_STEP_TRACE': '1'})
    snd = [(float(m.group(1)), int(m.group(2))) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd (\d+)', r.out) if int(m.group(2)) in (281, 282, 301, 302, 328, 335)]
    fw = [x for x in snd if x[0] < 19]
    c([i for t, i in fw] == [302, 328, 282, 335], 'forward: STOP2WLK, WALK2RUN, RUN2WLK, WLK2STOP', str(fw))
    if len(fw) == 4:
        c(9.0 <= fw[0][0] < 9.2, 'STOP2WLK on the throttle', str(fw[0]))
        c(15.0 <= fw[2][0] < 15.6, 'RUN2WLK on the stop', str(fw[2]))
    # 5 then BSP a frame later: the first frame asks for the walk (STOP2WLK), then the reverse (cur 0 -> WLK2STOP)
    rv = [x for x in snd if x[0] >= 19]
    sr = [t for t, i in rv if i == 301]
    c(len(sr) == 1 and 20.0 < sr[0] < 21.5, 'STOP2REV once, as the reverse sequence starts', str(rv))
    c(rv and rv[-1][1] == 281 and 26.0 <= rv[-1][0] < 26.8, 'REV2STOP on the stop', str(rv))


@sequence
def star_in_mw2prm(c):
    """agent U: the star configuration lives where the original keeps it - MW2PRM.CFG record 0x840dc at +0x10 (formation,
    slot, maximum, size, tonnage, 3 x {mech, loadout[16], pilot[16]}; FUN_0003a810 / FUN_0003a850, written at launch,
    read at every shell start). The fixture's pilots load and changing the formation writes it in place."""
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, 'star_in_mw2prm')
    os.makedirs(d, exist_ok=True)
    src = os.path.join(mech2, 'MW2PRM.CFG')
    if not os.path.exists(src):
        c.note('no MW2PRM.CFG in %s: skipped' % mech2)
        return
    dest = os.path.join(d, 'MW2PRM.CFG')
    with open(src, 'rb') as f:
        old = bytearray(f.read())
    c(len(old) == 536, 'the DOS params file is 536 bytes', str(len(old)))
    if len(old) != 536:
        return
    # The disc's stock file leaves the current-record flag clear. Stage the existing-star round trip with it set.
    struct.pack_into('<I', old, 0xc, 1)
    with open(dest, 'wb') as f:
        f.write(old)
    e = dict(os.environ, MW2_STAR_PRM=d, **HEADLESS, MW2_CONFIG=os.path.join(d, 'x.cfg'))
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    out = subprocess.run([shell, mech2], env=e, capture_output=True, text=True, timeout=120).stdout
    lines = [l for l in out.splitlines() if l.startswith('star ')]
    with open(dest, 'rb') as f:
        new = f.read()
    c(len(lines) == 2, 'loaded, saved, reloaded', out[-300:])
    if len(lines) == 2:
        f0 = int(lines[0].split()[2])
        slots = lines[0].split(' | ')[1:]
        stored_names = [bytes(old[p:p + 15]).split(b'\0', 1)[0].decode('latin-1')
                        for p in (0x38, 0x5c, 0x80)]
        c(len(slots) == 3 and all(not name or slot.split(' ', 2)[-1] == name for slot, name in zip(slots, stored_names)),
          'the DOS star loads the fixture pilots', lines[0])
        c(int(lines[1].split()[2]) == (f0 + 1) % 6, 'the changed formation comes back', lines[1])
    diff = [i for i in range(min(len(old), len(new))) if old[i] != new[i]]
    c(len(new) == 536 and diff == [0x10], 'only the formation word changed (536 bytes)', '%d bytes, diff at %s' % (len(new), diff[:8]))


@sequence
def archive_layout(c):
    """agent U: the Archive Holoprojector as DOSBox shows it (docs/reference/dos_archive_*.png): links go to the 1-based
    page (Clan History -> 'The Clans' = page 1), shell font 31 from (88, 70), 12 px lines, 19 a page, 460 px wrap, 36 px
    tabs, grey 5 / white links, the title in font 29 at y 50, no box over the picture; NEXT PAGE's label under the
    pointer. Compared pixel by pixel outside the DOS mouse pointer"""
    from PIL import Image
    import numpy as np
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, 'archive_layout')
    os.makedirs(d, exist_ok=True)
    ref = os.path.join(REPO, 'docs', 'reference')
    for page, refn, mouse, cur in (('0,0', 'dos_archive_0.png', None, (390, 335, 430, 375)), ('2,0', 'dos_archive_2.png', None, (140, 105, 180, 140)),
                                   ('2,1', 'dos_archive_2_next.png', '517,388', (515, 378, 550, 410))):
        out = os.path.join(d, 'p%s.ppm' % page.replace(',', '_'))
        e = dict(os.environ, MW2_ARCH_PAGE=page, MW2_SHELL_SCREEN='5', MW2_SHELL_CLAN='0', MW2_SHELL_FRAMES='2', MW2_SHELL_SHOT=out,
                 **HEADLESS, MW2_CONFIG=os.path.join(d, 'x.cfg'), MW2_BITMAP_TEXT='1')
        if mouse:
            e['MW2_SHELL_MOUSE'] = mouse
        subprocess.run([shell, mech2], env=e, capture_output=True, timeout=120)
        if not os.path.exists(out):
            c(False, 'page %s rendered' % page)
            continue
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        diff = np.abs(a - b).max(2) > 6
        x0, y0, x1, y1 = cur
        diff[y0:y1, x0:x1] = False   # the DOS mouse pointer
        c(int(diff[0:440].sum()) == 0, 'page %s matches DOSBox (%s)' % (page, refn), '%d px differ' % int(diff[0:440].sum()))


def voice_plays(r):
    """[(sim ms, sound id)] of the voice-channel plays (MW2_SFX_LOG; with MW2_SFX_SIMCLOCK a line holds the voice channel
    for its length in sim time - the headless run is faster than real time)"""
    return [(float(m.group(1)) * 1000.0, int(m.group(2))) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd (\d+) vol [\d.]+ voice', r.out)]


@sequence
def kill_messages(c):
    """user report: "Enemy mech destroyed" not said reliably - the port said it only when the player's own shot logged the
    kill. The engine (0x10016280, run once for every unit's death, any cause, any killer) posts 0x10031870 by the dead
    unit's class when its group is of the enemy alliance (0x10019040 == 1): mech 0x15 "Enemy mech destroyed" (voice 70),
    vehicle 0x16 (71), turret 0x19 (73), aircraft 0x17 (72). The voice queue (0x10031150) drops a new entry whose first
    voice matches one already QUEUED (not the one playing) when the voice's limit (table 0x1024e6a8; 70 not listed: -1)
    allows none. DOSBox YELLSCN1: "Enemy mech destroyed." with the player not firing"""
    # a death by damage the player didn't deal (MW2_TEST_AHIT: hits with no shooter), after the 16 s opener
    r = c.run(secs=24, env={'MW2_TEST_AHIT': '18:0:3:9:400', 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    m = re.search(r'MSGV now=(\d+) voice=70 Enemy mech destroyed$', r.out, re.M)
    c(m is not None and 18000 <= int(m.group(1)) <= 18400, 'a kill not by the player is announced', m.group(0) if m else 'none')
    c(any(i == 70 and t >= 18000 for t, i in voice_plays(r)), 'voice 70 said', str(voice_plays(r)))
    # four at once: the first plays, the second waits, the other two duplicate the waiting one and are dropped
    r = c.run('_four', secs=26, env={'MW2_TEST_KILL_ALL': '18:0', 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    said = [t for t, i in voice_plays(r) if i == 70]
    c(len(re.findall(r'MSGV now=\d+ voice=70 ', r.out)) == 4, 'four deaths, four messages posted')
    c(len(said) == 2 and said[1] > said[0] + 500, 'said twice, one after the other', str(said))
    c(len(re.findall(r'VQDROP now=\d+ voice=70', r.out)) == 2, 'two dropped as duplicates of the queued one')
    # by class: GOLDSCN1's turrets (class 3) are "Enemy target destroyed" (0x19, voice 73), its mechs voice 70
    r = c.run('_gold', secs=12, mission='GOLDSCN1', env={'MW2_TEST_KILL_ALL': '10:0'})
    c(re.search(r'MSGV now=\d+ voice=73 Enemy target destroyed', r.out) is not None and
      re.search(r'MSGV now=\d+ voice=70 Enemy mech destroyed', r.out) is not None, 'turrets: "Enemy target destroyed"; mechs: "Enemy mech destroyed"')


@sequence
def chain_fire_message(c):
    """user report: \\ said "chain fire" instead of "chain fire engaged". Engine 0x100437d4: 0x10031870(7 / 6, 1) -
    "Group fire" (voice 19) / "Chain fire" (18) and suffix 1 "engaged" (80) both ways, the two voices said in turn.
    DOSBox YELLSCN1 (no sound, the text): "Group fire engaged." at the first press, "Chain fire engaged." at the second.
    A message's suffix stays with it: autopilot then group fire at once says 65 80 19 80 (the port's single suffix slot
    had said 65 19 80)"""
    r = c.run(secs=UP + 14, keys=[(UP, 'backslash'), (UP + 3, 'backslash')], env={'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    c(re.search(r'MSGV now=\d+ voice=19 Group fire engaged\. \+80', r.out) is not None, '"Group fire engaged." (19 + 80)')
    c(re.search(r'MSGV now=\d+ voice=18 Chain fire engaged\. \+80', r.out) is not None, '"Chain fire engaged." (18 + 80)')
    v = [i for t, i in voice_plays(r) if t > UP * 1000 - 100]
    c(v == [19, 80, 18, 80], 'voices 19 80, 18 80', str(v))
    r = c.run('_queue', secs=UP + 14, keys=[(UP, 'a'), (UP + 0.1, 'backslash')], env={'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    v = [i for t, i in voice_plays(r) if t > UP * 1000 - 100]
    c(v[:4] == [65, 80, 19, 80], 'each suffix after its own line', str(v))


@sequence
def composed_messages(c):
    """audit of the engine's composed messages (message id + second part): MASC off posts nothing (0x10031870 with
    suffix 0 returns) and the MASC sounds are 0xcb on / 0xca off (MECBMAON / MECBMAOF, 0x1001aef0); an ammo critical says
    "Critical hit :" (54) + "internal ammo explosion detected" (48) with the alarm 0xd0 (0x100167b0 -> 0x100318a0(1));
    a starmate lost says "Point n" + "destroyed" (0x10031810(6, point)); the autopilot running out of nav points stops
    silently (0x10015d5c); the messages come from the simulation, the HUD off (F11) or not"""
    r = c.run(secs=12, env={'MW2_TEST_RNG': '9.9:12347', 'MW2_TEST_PHIT': '9:5:10:72,10:5:10:60'})
    c(re.search(r'MSGV now=\d+ voice=54 Critical hit :  internal ammo explosion detected\. \+48', r.out) is not None,
      'ammo critical: "Critical hit :" + "internal ammo explosion detected" (54 + 48)')
    # the sim's messages don't wait for the HUD: with it off (F11) the heat sequence is announced as it starts
    r = c.run('_hudoff', secs=UP + 3, keys=[(UP - 1, 'f11')], env={'MW2_TEST_HEAT': '%g:85' % UP})
    t_seq = r.msg_time('Shutdown sequence initiated')
    c(r.at(UP + 0.5).get('hud_off') == 1 and t_seq is not None and UP * 1000 <= t_seq <= UP * 1000 + 300,
      'HUD off: "Shutdown sequence initiated" at once', str(t_seq))
    r = c.run('_masc', secs=UP + 3, keys=[(UP, 'v'), (UP + 1.5, 'v')], mech='firemoth/frm00std', env={'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    snd = [(float(t) * 1000.0, int(i)) for t, i in re.findall(r'SFXLOG (-?[\d.]+) snd (\d+)', r.out)]
    if 'Not equipped with MASC' in r.out:
        c.note('test mech has no MASC: MASC part skipped')
    else:
        c(re.search(r'MSGV now=\d+ voice=61 MASC engaged\. \+80', r.out) is not None and 'MASC disengaged' not in r.out,
          '"MASC engaged." on, nothing off')
        c([i for t, i in snd if i in (0xca, 0xcb)] == [0xcb, 0xca], 'MECBMAON then MECBMAOF', str(snd))


def missile_paths(r):
    """MW2_MISSILE_TRACE lines: {id: [(t, x, y, z, homing)]}, and the target's [(t, x, z)]"""
    paths, tgt = {}, []
    for l in r.out.splitlines():
        f = l.split()
        if l.startswith('missile ') and len(f) >= 16:
            paths.setdefault(int(f[3]), []).append((float(f[1]), float(f[7]), float(f[8]), float(f[9]), int(f[15])))
        elif l.startswith('mtarget ') and len(f) >= 7:
            tgt.append((float(f[1]), int(f[4]), int(f[6])))
    return paths, tgt


@sequence
def dos_missile_lock_order(c):
    """DOS 0x27836 dispatches fire before 0x27a55 sets the lock. A volley latches the prior frame's lock."""
    env = {'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 16000,
           'MW2_TEST_HOLD_ACTOR': '0', 'MW2_MISSILE_TRACE': '1'}
    select = [(0.15 + 0.25 * i, 0.25 + 0.25 * i, 'enter') for i in range(7)]
    for j, want in enumerate((-2, 0)):
        press = 3.688 + j / 30
        r = c.run('_%d' % j, secs=6, nostart=True, dump='/0.02', dos_look=True, env=env,
                  hold=select + [(press, press + 0.04, 'space')])
        pressed = next((i for i, s in enumerate(r.states) if s['attacks']), 0)
        c(pressed > 0 and r.states[pressed]['lock'] & 0x80 and
          bool(r.states[pressed - 1]['lock'] & 0x80) == (j == 1),
          'fire on the lock acquisition frame or the following frame')
        paths, _ = missile_paths(r)
        home = [p[0][4] for p in paths.values()]
        c(len(home) >= 18 and all(h == want for h in home), 'every missile latches the previous lock', str(home))


@sequence
def dos_missile_warning_window(c):
    """DOS gives one warning when the volley starts, using the convergence point and target in the main view."""
    env = {'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 16000,
           'MW2_TEST_HOLD_ACTOR': '0', 'MW2_MISSILE_TRACE': '1'}
    select = [(0.15 + 0.25 * i, 0.25 + 0.25 * i, 'enter') for i in range(7)]
    for view, glance in ((1, [(4.5, 6, 'kp9')]), (0, [(3, 4.5, 'kp9')])):
        r = c.run('_%d' % view, secs=6, nostart=True, dos_look=True, env=env,
                  hold=select + [(4, 4.08, 'space')] + glance)
        windows = [int(v) for v in re.findall(r'^mwarn unit 0 view (\d+)$', r.out, re.M)]
        paths, _ = missile_paths(r)
        c(len(paths) >= 18, 'the LRM volley fires its missiles', '%d missiles' % len(paths))
        c(windows == [view], 'one warning uses the main camera at the start of the volley', str(windows))


@sequence
def dos_missile_warning_target_handoff(c):
    """Cycling targets during an LRM volley preserves its lock and updates the next warning."""
    select = [(0.15 + 0.25 * i, 0.25 + 0.25 * i, 'enter') for i in range(7)]
    run = c.run(secs=13, throttle=0, nostart=True, dos_look=True, dump='/0.05',
                env={'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 16000,
                     'MW2_TEST_HOLD_ACTOR': '0', 'MW2_TEST_PASSIVE': '1', 'MW2_MISSILE_TRACE': '1'},
                hold=select + [(4, 4.08, 'space'), (11, 11.08, 'space')], keys=[(4.35, 't')])
    c(run.at(3.9)['tgt'] == 0 and run.at(3.9)['lock'] & 0x80 and run.at(4.45)['tgt'] == 2,
      'the live target changes from the locked Nova during the volley')
    warnings = re.findall(r'^mwarn unit (\d+) view (\d+)$', run.out, re.M)
    c(warnings == [('0', '1'), ('2', '0')], 'one warning at each volley start uses its current recipient', str(warnings))
    paths, _ = missile_paths(run)
    late = [path[0][4] for path in paths.values() if 4.45 <= path[0][0] < 6]
    c(len(late) >= 10 and set(late) == {0}, 'missiles launched after the handoff still home on the original target',
      str(late))


@sequence
def missiles_track_strafing_target(c):
    """guided missiles home on a target moving sideways (0x10045910: acceleration unit(target - p) - unit(v), no gravity
    while guided): a Nova 300 m ahead slides east at 5 m/s (test hook MW2_TEST_STRAFE); an LRM 20 volley fired locked
    curves after it (every missile ends east of its launch, near the target) and damages it; the next weapon selected
    mid-volley drops the lock, but the volley's later missiles still home (the target latched in the weapon slot at the
    trigger, 0x100437a0 slot +0x18 / +0x1c). The same volley fired before the lock (0x80) flies straight and misses."""
    env = {'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 30000, 'MW2_TEST_HOLD_ACTOR': '0',
           'MW2_TEST_STRAFE': '0,500,9,30', 'MW2_MISSILE_TRACE': '1'}
    r = c.run(secs=15, env=env, hold=LRM_SELECT + [(11, 11.1, 'space'), (11.5, 11.6, 'enter')])
    c(r.at(10.9)['lock'] & 0x80, 'locked when fired', 'lock 0x%x' % r.at(10.9)['lock'])
    c(r.at(11.9)['lock'] & 0x80 == 0, 'lock dropped by the next weapon', 'lock 0x%x' % r.at(11.9)['lock'])
    paths, _ = missile_paths(r)
    c(len(paths) >= 18, 'an LRM 20 volley in flight', '%d missiles' % len(paths))
    late = [k for k, p in paths.items() if p[0][0] > 11.7]
    c(len(late) >= 5, 'missiles leaving after the lock dropped', str(len(late)))
    c(all(p[0][4] == 0 for p in paths.values()), 'every missile of the volley homes on the latched target',
      str(sorted(set(p[0][4] for p in paths.values()))))
    for k, p in sorted(paths.items()):
        x_end = p[-1][1]
        c(x_end - p[0][1] > 600, 'missile %d curves east after the target' % k,
          'launch x %.0f final sampled x %.0f' % (p[0][1], x_end))
    hits = {int(i) for i in re.findall(r'^mhit [\d.]+ unit 0 .* id (\d+)$', r.out, re.M)}
    c(set(paths) == hits, 'each missile strikes the strafing target', 'missing hits %s' % sorted(paths.keys() - hits))
    h0, h1 = r.at(10.9)['tgt_health'], r.last['tgt_health']
    c(h1 < h0 - 20, 'the volley damages the strafing target', 'health %d -> %d' % (h0, h1))
    cyc = [(8 + 0.4 * i, 8.1 + 0.4 * i, 'enter') for i in range(7)]   # LRM selected at 10.4 s: no lock yet at 11
    r = c.run('_unlocked', secs=15, env=env, hold=cyc + [(11, 11.1, 'space')])
    c(r.at(10.9)['lock'] & 0x80 == 0, 'not yet locked when fired', 'lock 0x%x' % r.at(10.9)['lock'])
    paths, tgt = missile_paths(r)
    c(len(paths) >= 18, 'unlocked: a volley in flight', '%d missiles' % len(paths))
    c(all(q[4] == -2 for p in paths.values() for q in p), 'unlocked: no homing')
    c(all(abs(p[-1][1] - p[0][1]) < 400 for p in paths.values()), 'unlocked: straight on (no turn after the target)',
      str([round(p[-1][1] - p[0][1]) for p in paths.values()][:5]))
    c(r.last['tgt_health'] == r.at(10.9)['tgt_health'], 'unlocked: the volley misses the moving target',
      '%d -> %d' % (r.at(10.9)['tgt_health'], r.last['tgt_health']))


@sequence
def dos_weapon_fire_visible(c):
    """the DOS renderer draws the missiles (the pool MW2_SHT1's MISSLE1 by BTHG kind - the DOS archive has no MISSILE1 /
    MISSILE2 records) with their yellow exhaust disc, and in image enhancement the projectiles (type word 0x400) in red
    (colour 0xb): a Timber Wolf fires everything (group 1, NumLock) at a Nova 120 m ahead (DOSBox YELLSCN1 reference:
    docs/reference/dos_weapon_fire_vision_modes_dosbox_vs_port.png)"""
    env = {'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 30000, 'MW2_TEST_HOLD_ACTOR': '0',
           'MW2_GROUPS': '1:0,1,2,3,4,5,6,7,8,9'}
    box = (0.15, 0.1, 0.85, 0.7)
    exhaust = lambda r_, g, b: (r_ == 255) & (g == 207) & (b == 0)
    red = lambda r_, g, b: (r_ > 200) & (g < 60) & (b < 60)
    r = c.run(secs=12.5, env=env, hold=[(11, 11.1, 'numlock')], shots=[(10.8, 'before'), (11.3, 'after')], dos_look=True)
    g0, g1 = count_px(r.shots['before'], exhaust, box), count_px(r.shots['after'], exhaust, box)
    c(g1 > g0 + 10, 'DOS: the LRMs drawn (exhaust discs)', 'exhaust px %d -> %d' % (g0, g1))
    env['MW2_VISION'] = 2
    r = c.run('_ie', secs=12.5, env=env, hold=[(11, 11.1, 'numlock')], shots=[(10.8, 'before'), (11.3, 'after')], dos_look=True)
    r0, r1 = count_px(r.shots['before'], red, box), count_px(r.shots['after'], red, box)
    c(r1 > r0 + 100, 'DOS image enhancement: lasers and missiles red', 'red px %d -> %d' % (r0, r1))

@sequence
def titanium_sky_scrub(c):
    """TEXTURES TITANIUM (user: "titanium looks buggered", "skybox looks whack"): the Titanium build's scenes include no
    scrub patch (its SCN1 records leave out every xxxxSCRI), so none is drawn - BROWSCN1's Titanium BROWSCR1 cards were
    drawn as blue flat triangles on the ground, the 3D editions' cyan-keyed ORANWD weeds as cards; the sky dome with the
    engine's UV rule (mercsw 0x10001081: type > 0 U = u / w, V = (v - the polygon's least v) / h): TNW1 at the user's
    view near Nav Alpha (heading 310) shows the blue sky, the grey mountain ring above the horizon and the dark ground
    (TNW_GROU, mean 44 / 255) (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    def env(name, extra=None):
        e = {'MW2_CONFIG': titanium_cfg(name, tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEXTURES': 'titanium'}
        e.update(extra or {})
        return e
    shots = [(2.5, 'view')]
    r = c.run(secs=3, throttle=0, nostart=True, mission='BROWSCN1', shots=shots, env=env('titanium_sky_scrub'))
    m = re.search(r'titanium: \d+ of \d+ world objects with a Titanium model, (\d+) scrub-patch objects not drawn', r.out)
    c(m is not None and int(m.group(1)) > 0, 'BROW: its scrub patch not drawn with the Titanium textures', m.group(0) if m else 'no line')
    blue = count_px(r.shots.get('view'), lambda R, G, B: (B > R + 60) & (B > G + 60), (0, 0.55, 0.75, 0.85))
    c(0 <= blue < 10, 'BROW: no blue scrub cards on the ground', 'blue pixels %d' % blue)
    t = c.run('_tnw', secs=2, throttle=0, nostart=True, mission='TNW1SCN1', shots=[(1.5, 'view')],
              env=env('titanium_sky_scrub_tnw', {'MW2_START': '-10620,42573', 'MW2_START_HEADING': '310'}))
    v = t.shots.get('view')
    sky = count_px(v, lambda R, G, B: (B > R + 80) & (B > G + 80), (0.3, 0.2, 0.7, 0.4))
    grey = count_px(v, lambda R, G, B: (abs(R - G) < 12) & (abs(G - B) < 12) & (R > 90), (0, 0.15, 0.25, 0.48))
    dark = count_px(v, lambda R, G, B: (R < 90) & (G < 90) & (B < 90), (0.3, 0.55, 0.7, 0.8))
    c(sky > 2000, 'TNW1: the sky blue (sky=64,64,255 and the clouds)', 'blue pixels %d' % sky)
    c(grey > 1500, 'TNW1: the grey mountain ring (TNW_MNT*) above the horizon on the left', 'grey pixels %d' % grey)
    c(dark > 10000, 'TNW1: the dark Titanium ground (TNW_GROU)', 'dark pixels %d' % dark)
    c.note('%s; BROW blue %d; TNW1 sky %d, mountains %d, ground %d' % (m.group(0) if m else '?', blue, sky, grey, dark))



@sequence
def elemental_fires_both_weapons(c):
    """The DOS Elemental has working arm weapons even though its MEK gives those arms zero internal structure."""
    r = c.run(secs=5, mech='elementl/ele00std', nostart=True, dos_look=True, dump='/0.1',
              hold=[(1, 1.5, 'space'), (2, 2.5, 'space')])
    c(r.at(1.8).get('fired') == 1, 'the first press fires the laser')
    c(r.last.get('fired') == 2 and r.last['w'][1][2] < r.at(0.5)['w'][1][2], 'the second press fires the machine gun')


@sequence
def targeting_waits_for_startup(c):
    keys = [(1, 'e'), (2, 't'), (3, 'q'), (4, 'n'), (5, 'a'), (8.5, 't')]
    r = c.run(secs=10, mission='ORANSCN1', keys=keys, dump='/0.2')
    offline = [st for st in r.states if st.get('pow') == 1]
    c(offline and all(st['tgt'] == st['thing'] == st['nav'] == -1 for st in offline),
      'target and nav selectors stay clear while starting up')
    c(r.last.get('thing', -1) >= 0 or r.last.get('tgt', -1) >= 0, 'T selects a target once online')


@sequence
def golden_spade_native_approach_radio(c):
    """The hidden palace approach triggers the DOS mission voice once."""
    for label, places, expected in (
            ('outside', '3:72000:0', False),
            ('enter_and_reenter', '3:72000:0,4:69000:0,5:72000:0,6:69000:0', True)):
        run = c.run('_' + label, secs=19, mission='GOLDSCN1', dos_look=True, throttle=0, twist=0, nostart=True,
                    env={'MW2_TEST_PLACE_PLAYER': places, 'MW2_TEST_PASSIVE': '1',
                         'MW2_RADIO_TRACE': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1'})
        queued = [int(t) for t in re.findall(r'^radio gold004S at (\d+) ms$', run.out, re.I | re.M)]
        played = re.findall(r'^RADIO now=\d+ gold004S id=169$', run.out, re.I | re.M)
        c(len(queued) == int(expected) and (not queued or 3950 <= queued[0] <= 4150),
          label + ': the palace cue is posted only on the first approach', str(queued))
        c(len(played) == int(expected), label + ': the queued cue plays', str(played))


@sequence
def golden_spade_palace_guards_stay_inside(c):
    """The original DOS mission spawns the palace guards inside the shield sphere."""
    for actor, spawn in ((3, (0, -7600)), (4, (7600, 0)), (5, (7600, -7600))):
        r = c.run('_%d' % actor, secs=2, mission='GOLDSCN1', dos_look=True, env={'MW2_WATCH_ACTOR': actor})
        c(r.states and all((st.get('w_x'), st.get('w_z')) == spawn for st in r.states),
          'guard %d stays at its mission start after collision updates' % actor,
          str((r.last.get('w_x'), r.last.get('w_z'))))


@sequence
def golden_spade_satellite_shield_stays_blue(c):
    r = c.run(secs=2, mission='GOLDSCN1', dos_look=True, nostart=True, size='1024x768',
              keys=[(0.3, 'f3')], shots=[(1.5, 'shield')], env={'MW2_START': '0,15000,5000'})
    dome = (0.30, 0.80, 0.70, 0.99)
    palace = (0.43, 0.67, 0.57, 0.78)
    blue = count_px(r.shots['shield'], lambda r, g, b: (r < 60) & (g < 100) & (b > 110), dome)
    red = count_px(r.shots['shield'], lambda r, g, b: (r > 170) & (g < 60) & (b < 60), palace)
    c(500 < blue < 12000 and red > 300, 'the blue shield outline leaves the red palace visible',
      '%d blue outline pixels, %d red palace pixels' % (blue, red))
    r = c.run('_generator', secs=2, mission='GOLDSCN1', dos_look=True, nostart=True, size='1024x768',
              keys=[(0.3, 'f3')], shots=[(1.5, 'generator')], env={'MW2_START': '-95000,62000,5000'})
    red = count_px(r.shots['generator'], lambda r, g, b: (r > 170) & (g < 60) & (b < 60),
                   (0.42, 0.40, 0.58, 0.57))
    c(red == 0, 'the generator and its converters are absent from the map', '%d red pixels' % red)


@sequence
def golden_spade_shield_fills_background(c):
    """The filled dome replaces the background, leaving the scene geometry visible."""
    def capture(tag, env, dos=True):
        return c.run(tag, secs=1.2, mission='GOLDSCN1', dos_look=dos, nostart=True, size='640x480',
                     throttle=0, twist=0, shots=[(0.5, 'dome')], env=env)

    def crop(shot, x0, y0, x1, y1):
        width, _, data = ppm(shot.shots['dome'])
        for y in range(y0, y1):
            for x in range(x0, x1):
                start = 3 * (width * y + x)
                yield data[start:start + 3]

    def blue(pixel):
        r, g, b = pixel
        return r < 20 and g < 20 and b > 80

    camera = {'MW2_START': '0,-28200,200', 'MW2_START_HEADING': 0}
    live = capture('_live', camera)
    off = capture('_off', {**camera, 'MW2_TEST_BLD_KILL': '0.2:69'})
    def pixels(a, b, box, predicate):
        return sum(predicate(p, q) for p, q in zip(crop(a, *box), crop(b, *box)))

    covered = lambda a, b: blue(a) and a != b
    visible = lambda a, b: not blue(a) and a == b
    c(pixels(live, off, (215, 120, 485, 220), covered) > 15000, 'the shield covers the sky')
    c(pixels(live, off, (215, 255, 485, 265), covered) > 500, 'the shield covers the ground behind it')
    c(pixels(live, off, (215, 270, 485, 280), visible) > 2000, 'the ground in front of the shield stays visible')
    c(pixels(live, off, (395, 220, 455, 240), visible) >= 6, 'guards still draw over the dome')

    camera['MW2_START'] = '0,-25000,1200'
    for dos in (True, False):
        live = capture('_palace_%d' % dos, camera, dos)
        off = capture('_palace_off_%d' % dos, {**camera, 'MW2_TEST_BLD_KILL': '0.2:69'}, dos)
        walls = pixels(live, off, (280, 215, 350, 255), visible)
        c(walls > 2000, 'palace and wall surfaces are visible with the shield active (DOS=%s)' % dos, str(walls))


@sequence
def mirror_cage_dropship_in_repair_group(c):
    for dos in (True, False):
        r = c.run('_%d' % dos, secs=0.5, mission='RED_SCN1', dos_look=dos, nostart=True,
                  throttle=0, env={'MW2_START': '-48707,44000,300', 'MW2_START_HEADING': 0, 'MW2_DEBUG_SPH': 1})
        # The central engine is near RED_STD1, inside the triangle formed by the repair vehicles.
        engine = re.search(r'^sph li1 TE1ENGNI \S+ \S+ (-?\d+) \S+ (-?\d+)', r.out, re.M)
        c(engine is not None and math.hypot(int(engine[1]) + 48707, -int(engine[2]) - 51812) < 100,
          'dropship hull stays at RED_STD1 (DOS=%s)' % dos, engine.group(0) if engine else 'no hull')


@sequence
def hidden_mechs_playable(c):
    """the shell's easter egg (FUN_000295c0: pilot "Enzo" 18 chassis, "Hobbes" 17, "Calvin" 16) is unlocked for good, in
    Instant Action and the campaigns' Mech Lab: Elemental, Tarantula and Battle Master IIC each load and walk in a mission"""
    for m in ('elementl/ele00std', 'tarantul/tar00std', 'bttlmstr/btm00std'):
        r = c.run('_' + m.split('/')[0], secs=14, throttle=1, mech=m)
        last = r.last
        c(last.get('pload', '').lower() == m.split('/')[1], '%s loads' % m, str(last.get('pload')))
        c(last.get('dead') == 0 and last.get('kmh', 0) > 5, '%s walks' % m, 'kmh %s' % last.get('kmh'))
    # the campaign Mech Lab offers them too (user request): the lab reaches all 18 chassis, with their designs
    shell = os.path.join(REPO, 'mw2shell')
    if os.path.exists(shell):
        os.makedirs(os.path.join(OUT, c.name), exist_ok=True)
        gd = install_dir(c.name + '_lab', None)
        cfg = os.path.join(OUT, c.name, 'lab.cfg')
        with open(cfg, 'w') as f:
            f.write('game=%s\n' % gd)
        for k, name in ((15, 'Elemental'), (16, 'Tarantula'), (17, 'Battle Master IIC')):
            e = {q: v for q, v in os.environ.items() if not q.startswith('MW2_')}
            e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SAVE_DIR': gd,
                      'MW2_SHELL_SCREEN': '9', 'MW2_SHELL_CLAN': '0', 'MW2_SHELL_FRAMES': '2', 'MW2_SHELL_LAB_CHASSIS': str(k),
                      'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'lab%d.ppm' % k)})
            p = subprocess.run([shell], env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
            out = p.stdout.decode('latin-1')
            m = re.search(r'lab chassis %d (.+), (\d+) variants' % k, out)
            c(m is not None and m.group(1) == name and int(m.group(2)) > 0, 'Wolf campaign lab: %s with its designs' % name, m.group(0) if m else out[-200:])

@sequence
def autopilot_contact_deflect(c):
    """user decision (2026-10-20): the player's autopilot as the original at obstacles. DOS 0x24ca0 -> 0x2db80 does avoid,
    but its probe's broad phase (0x3a745) drops an object as an "overflow" (the carry of a signed 64-bit add) unless its
    centre lies ahead of the probe in x AND z, so it sees most things only once the probe's start is inside their sphere.
    DOSBox TNJ4 (docs/reference/autopilot_contact_deflect_dos.jpg; a 100 m probe called from the kph readout: 0 all the way
    to S_1BQDAS): straight at full speed until ~216 m from Nav Beta, 12 / 31 kph for ~2 s, turned away to the LEFT, 120
    then 147 kph along the face and on to the nav. TNJ4 from NAV1 toward NAV2: no deflection from range, the quarter
    throttle (0x100) only within the box's sphere (< 35 m from the south face z 166195), slowed for 0.5-4 s, turns left,
    never through the face, the pilot's throttle back (+0x17a) and NAV2 reached, autopilot still on. From the start to
    NAV1 (open desert, the mountains): no deflection (terrain never deflects)"""
    r = c.run(secs=40, keys=[(UP, '0'), (UP + 0.5, 'a')],
              env={'MW2_START': '-133566,141377', 'MW2_START_HEADING': -24.7, 'MW2_TEST_NAVSEEN': '1,3'},
              mission='TNJ4SCN1', dump='/0.1')
    face = 166195
    nav2 = (-153774, 185721)
    brg = lambda s: math.degrees(math.atan2(nav2[0] - s['x'], nav2[1] - s['z']))
    off = lambda s: (s['heading'] - brg(s) + 180) % 360 - 180
    seg = r.span(UP + 1.5, 39.9)
    first = next((s for s in seg if abs(s['throttle'] - 0.25) < 0.01 and s['z'] > face - 3500), None)
    c(first is not None, 'deflects at the box, inside its sphere (quarter throttle 0x100 within 35 m of the face)')
    if first is None:
        return
    t0 = first['t']
    pre = r.span(UP + 1.5, t0 - 0.05)
    blip = [s for s in pre if abs(s['throttle'] - 0.25) < 0.01]
    # from range the box (sphere centre x -140633) passes the DOS broad phase only while its centre is ahead in x as well
    # as z: the moment between the face coming within the probe's ~108 m and the mech passing x -140633 (2 checks)
    c(pre and len(blip) <= 3 and max(abs(off(s)) for s in pre) < 5 and pre[-1]['throttle'] > 0.9 and pre[-1]['kmh'] > 100,
      'straight at the nav and at full speed until then (no deflection from range)',
      '%d quarter-throttle samples before, off course %.1f deg' % (len(blip), max(abs(off(s)) for s in pre)))
    ep = r.span(t0, t0 + 6)
    c(min(s['heading'] for s in ep) < first['heading'] - 20, 'turns away to the left (as DOSBox)',
      'heading %.1f -> min %.1f' % (first['heading'], min(s['heading'] for s in ep)))
    slow = [s for s in ep if s['kmh'] < 60]
    c(slow and 0.5 <= slow[-1]['t'] - slow[0]['t'] <= 4.0, 'slowed for 0.5-4 s (DOSBox ~2 s at 12 / 31 kph)',
      '%.1f s' % (slow[-1]['t'] - slow[0]['t'] if slow else -1))
    c(max(s['z'] for s in r.span(t0, t0 + 4) if abs(s['x'] - first['x']) < 1500) < face, 'never through the face')
    back = next((s for s in r.span(t0, 39.9) if s['throttle'] > 0.9), None)
    c(back is not None and back['t'] - t0 < 5, "the pilot's throttle back within 5 s (+0x17a)", '%.1f s' % ((back['t'] - t0) if back else -1))
    arrive = next((s for s in r.span(t0, 39.9) if s['nav'] != 2), None)
    c(arrive is not None and arrive['t'] - t0 < 15 and all(s['autopilot'] == 1 for s in r.span(t0, arrive['t'])),
      'resumes and reaches NAV2 within 15 s, still engaged', '%.1f s' % ((arrive['t'] - t0) if arrive else -1))
    r = c.run('_desert', secs=78, keys=[(UP, '0'), (UP + 0.5, 'a')], mission='TNJ4SCN1', dump='/0.5')
    seg = r.span(14, 77)
    c(seg and min(s['throttle'] for s in seg) > 0.9, 'start to NAV1 and on: no deflection over open ground / mountains',
      str(sorted(set(round(s['throttle'], 2) for s in seg))))


@sequence
def airborne_move_3d(c):
    """an airborne unit's move is one 3D segment (engine 0x10019310 -> 0x1000b5e0: dx, (v + a t / 2) t, dz from the
    centre, extended along the move by (1 - |u.y|) R + |u.y| H - straight up: H): a Summoner (centre H 10.6 m) jetting
    straight up under AQUA's grounded dropship wing V_BDRPWS (a type 0 box from 16.85 m up) strikes its underside at
    once - the segment reaches 2 H above the feet - and is set back to the touching point (hit - H along the move: down,
    under the ground, so stood on it again), the vertical velocity reflected (r x |v| x -0.25): it never climbs more than
    a few metres while the tank lasts. The port's level test let it rise through the wing (a box the centre starts
    inside refuses only the horizontal move; free, 10 s of jets climb far above 17 m)"""
    r = c.run(secs=UP + 12, mech='summoner/smn00std', mission='AQUASCN1', hold=[(UP, UP + 10, 'j')], dump='/0.1',
              env={'MW2_START': '-72480,-54014,0', 'MW2_START_HEADING': 0})
    s0 = r.at(UP - 0.3)
    c(abs(s0['y']) < 50, 'starts on the ground under the wing', 'y %d' % s0['y'])
    up = r.span(UP + 0.5, UP + 9.5)
    peak = max(s['y'] for s in up)
    c(peak < 600, 'never rises into the wing (bottom 1685)', 'peak feet %d' % peak)
    c(up and up[-1]['fuel'] < up[0]['fuel'] - 500, 'the jets burn meanwhile', 'fuel %.0f -> %.0f' % (up[0]['fuel'], up[-1]['fuel']))
    c(abs(r.last['y']) < 50, 'on the ground once the tank is empty', 'y %d' % r.last['y'])


@sequence
def collision_list_order(c):
    """the collision list's order (walking takes the LAST entry hit whose sphere is entered before the hit so far,
    0x10010530; probes and the ground break ties by it): every entry is put at the head (0x1000db80 / 0x1000dc60), so the
    list runs from the last object created - the loader takes a record's chunks in order and an INCL's record there and
    then (0x10042c60), an OBJ inside a BLK..ENDB block only after the load (0x10024fe0, table order) - and a destroyed
    variant goes to the head when it appears (0x10025180 -> 0x10025450). YELLSCN1: the head is the last block object
    created, YELLDRP1's dropship (V_BDRPWS); structure 5 (Coolant-Piping) destroyed at 11 s - its destroyed variant
    heads the list; its intact S_BCHEMB, a child of the standing Processor, is NOT created again (its entry carries
    0x200, which 0x10025310 skips - see pump_tank_destroyed_stays_gone; this test had expected it back)"""
    r = c.run(secs=13, env={'MW2_CLIST_TRACE': '1', 'MW2_TEST_BLD_KILL': '11:5'}, dump='/1')
    m = re.search(r'clist order YELLSCN1: (\d+) parts, (\d+) objects seen, (\d+) parts unplaced', r.out)
    c(m is not None and m.group(3) == '0', 'every world part placed in the load order', m.group(0) if m else 'no trace')
    heads = [(float(h.group(1)), h.group(2)) for h in re.finditer(r'clist head at ([\d.]+)s: (\S+)\(', r.out)]
    c(heads and heads[0][1] == 'V_BDRPWS', 'at the load: the last block object created first', str(heads[:1]))
    late = [l for l in re.findall(r'clist head at ([\d.]+)s: (.*)', r.out) if float(l[0]) >= 11.0]
    names = re.findall(r'(\S+)\(\S+ seq', late[0][1]) if late else []
    # YELLARE6's chemical plant: SA1CHEMB created at the swap (0x10025180 -> 0x10025450); S_BCHEMB stays gone
    c(names[:1] == ['SA1CHEMB'] and 'S_BCHEMB' not in names, 'after the kill: the destroyed variant first, the intact piping gone', str(names))

@sequence
def probe_unit_pieces(c):
    """the AI's avoidance probes (0x100201c0 -> 0x100103e0) walk the whole collision list, where a unit is its pieces -
    the LOD objects 0x10026430 makes, each collision type 6 (0x1000ffd0(6)): a sphere (0x10029db0 / 0x100107b0), centred
    on the posed piece's box middle with the farthest vertex as radius; the probe's own unit skipped by its id (+0x14).
    The port had tested a unit as a circle of r1 + r2, at any height. YELLSCN1, the standing Timber Wolf: a probe at its
    centre height from 40 m ahead strikes one of its pieces; one 12 m above its centre passes over it"""
    r = c.run(secs=11, env={'MW2_PROBE_TRACE': '1', 'MW2_TEST_PROBE': '10:4000:0:6000,10.5:4000:1200:6000'}, dump='/1')
    res = re.findall(r'^testprobe (\d) at (-?\d+),(-?\d+) \(dz 4000 dy (\d+)\)', r.out, re.M)
    pieces = re.findall(r'^probe [\d.]+s actor -2: unit -1 piece (\S+) r (\d+) at (\d+) of 6000', r.out, re.M)
    lv = [x for x in res if x[3] == '0']
    hi = [x for x in res if x[3] == '1200']
    c(lv and lv[0][0] == '2', 'at the centre height: a unit (its piece)', str(res))
    c(pieces and all(p[0].upper().startswith('TW') for p in pieces), "the Timber Wolf's pieces", str(pieces))
    c(pieces and 4000 - 1500 < int(pieces[-1][2]) < 4000, 'struck at the piece sphere, short of the centre', str(pieces[-1:]))
    c(hi and hi[0][0] == '0', '12 m above its centre: nothing (a circle would have caught it)', str(res))

@sequence
def wedged_between_boxes(c):
    """a unit wider than a gap stays put pushing across it (engine 0x10019310: the impact's second try 0x10019a61, refused
    by ANOTHER object than the first, leaves the unit where it stood - 0x10019a6a / 0x10019a76; DOS 0x26990 the same,
    iStack_4c != iStack_60): SILV's 13.7 m alley between S_BINDPA and S_BINDPD (DOS MW2.PRJ boxes), a Rifleman (R 7.5 m)
    at full throttle facing south does not move; facing east, along the alley, it walks off. DOSBox, SILVSCN1 with the
    start nav patched to the alley and a Rifleman USERSTAR: the same (no motion facing 180 for 12 s, out of the alley
    facing 90). The SILV actor 8 stall of session 15 was this"""
    for h, moves in ((180, False), (90, True)):
        r = c.run('_%d' % h, secs=UP + 12, mech='rifleman/rfl00std', mission='SILVSCN1', keys=[(UP, '0')], dump='/0.5',
                  dos_look=True, nostart=True, env={'MW2_START': '111200,-22892,0', 'MW2_START_HEADING': h})
        a, b2 = r.at(UP + 1), r.at(UP + 11.5)
        d = math.hypot(b2['x'] - a['x'], b2['z'] - a['z'])
        if moves:
            c(d > 5000, 'facing %d: walks along the alley' % h, '%.0f cm' % d)
        else:
            c(d < 100, 'facing %d: stays put' % h, '%.0f cm' % d)

@sequence
def throttle_servo_dos_shortfall(c):
    """the DOS edition's throttle servo is integer (MW2.EXE 0x49b80: step = frame ticks x diff / 36 truncated, tau chop(0.2
    x 182) = 36): it stalls once ticks x |diff| < 36, short of the preset by 5 / 1024 of full at 30 fps (the port normalises
    to 30 fps); the 3D editions keep the 3Dfx float servo (0x1003b7e0). DOSBox YELLSCN1 (Timber Wolf, start heading 158,
    keys 4 / 8 / 0 = presets 3 / 7 / 9 from STOP): MCGA at cycles 40000 (~30 fps) reads 28 / 69 / 90 kph, 1024x768 (~5 fps,
    frames 30+ ticks: 1 unit short) 30 / 70 / 90 - the DOS edition the first, the enhanced edition the second, at 30 and
    60 fps"""
    import collections
    for ed, fps, want in (('dos', 30, (28, 69, 90)), ('dos', 60, (28, 69, 90)), ('enhanced', 30, (30, 70, 90))):
        env = {'MW2_KPH_TRACE': '1'}
        if fps != 30:
            env['MW2_TEST_FPS'] = fps
        r = c.run('_%s%d' % (ed, fps), secs=30, keys=[(5, '4'), (14, '8'), (21, '0')], dump='/1', nostart=True,
                  edition=ed, env=env)
        got = []
        for a, b in ((7.5, 14), (16.5, 21), (23.5, 30)):
            v = collections.Counter(int(m.group(2)) for m in re.finditer(r'^kph ([\d.]+)s (-?\d+) kph', r.out, re.M)
                                    if a < float(m.group(1)) <= b)
            got.append(v.most_common(1)[0][0] if v else None)
        c(tuple(got) == want, '%s edition at %d fps: presets 3 / 7 / 9 read %s kph' % (ed, fps, ' / '.join(map(str, want))), str(got))
@sequence
def walk_run_carried_offset_by_anim(c):
    """the carried walk / run offset comes from the ANIM record each mech names (BWD ANIM chunk -> 0x100401c0): the
    Marauder (MARAANIM, walk 4 -> run 15) carries its hips 15 cm (track 1) while running; the Stormcrow runs on DIREANIM
    (shared with the Warhawk) and carries under 1 (the 28 degrees of STRMANIM, like DAISANIM's 112 cm, belong to records
    no mech uses). DOSBox (patched MADDANIM in a copy, docs/reference/walk_run_carried_offset_dos_vs_port.png): DOS
    MW2.EXE 0x1aad2 adds the key deltas the same way"""
    r = c.run('_mrd', secs=14, mech='marauder/mrd00std', keys=[(0.2, '0')], nostart=True, dump='/0.25')
    run = [s for s in r.span(9.0, 14.0) if s.get('pseq') == 1]
    c(len(run) >= 10, 'Marauder running (sequence 1)', str([s.get('pseq') for s in r.span(9.0, 14.0)][:5]))
    c(run and all(abs(s['poff'] - 15.0) < 0.01 and s['poff_tr'] == 1 for s in run), 'Marauder: the hips carry 15 cm',
      str(sorted(set((s['poff'], s['poff_tr']) for s in run))))
    r2 = c.run('_stm', secs=14, mech='strmcrow/stm00std', keys=[(0.2, '0')], nostart=True, dump='/0.25')
    run2 = [s for s in r2.span(9.0, 14.0) if s.get('pseq') == 1]
    c(len(run2) >= 10, 'Stormcrow running (sequence 1)', str([s.get('pseq') for s in r2.span(9.0, 14.0)][:5]))
    c(run2 and all(s['poff'] < 1.0 for s in run2), 'Stormcrow (DIREANIM): under 1 carried', str(sorted(set(s['poff'] for s in run2))))
@sequence
def missile_lock_structure(c):
    """the missile lock on a targeted structure (kind 0x400): 0x10044560 refuses only no target and nav points (+0xdc &
    0x1100), so a thing locks like a unit - the range window, 16 degrees, 0x16a ticks - at its object's position (0x1001d2d0
    -> 0x100257a0, the model's origin); a locked LRM volley homes on that point (0x10045910 kind 0x400) and damages it.
    YELLSCN1's middle coolant tank (structure 6) from 120 m north of it, targeted with q (0x1001d870), LRM selected as in
    missile_lock"""
    cyc = [(2 + 0.4 * i, 2.1 + 0.4 * i, 'enter') for i in range(7)]
    r = c.run(secs=19, env={'MW2_START': '316839,262000', 'MW2_START_HEADING': 180, 'MW2_MISSILE_TRACE': '1', 'MW2_BLD_TRACE': '1'},
              keys=[(UP - 0.3, 'q'), (UP, 'q')], hold=cyc + [(12.5, 12.6, 'space')])
    s = r.at(UP)
    c(s['w'][s['sel']][0] == 0, 'LRM selected', 'sel %d' % s['sel'])
    c(r.at(12.4)['thing'] == 6, 'q targets the tank (structure 6)', 'thing %d' % r.at(12.4)['thing'])
    on = next((x['t'] for x in r.states if x['lock'] & 0x8000), None)
    lk = next((x['t'] for x in r.states if x['lock'] & 0x80), None)
    c(on is not None, 'on target (0x8000) with a structure')
    c(lk is not None, 'locked (0x80) on a structure')
    if on is not None and lk is not None:
        c(1.5 < lk - on < 2.6, 'lock ~2 s after acquiring (0x16a ticks)', '%.2f s' % (lk - on))
    c(r.at(12.4)['lock'] & 0x80, 'locked when fired', 'lock 0x%x' % r.at(12.4)['lock'])
    hom = [l for l in r.out.splitlines() if l.startswith('missile ') and l.endswith('homing -1006')]
    c(len(hom) > 0, 'the volley homes on the structure (MSIM_TGT_THING(6))', '%d trace lines' % len(hom))
    h0, h1 = r.at(12.4)['thing_hp'], r.at(18.4)['thing_hp']
    hits = [l for l in r.out.splitlines() if l.startswith('bld hit') and l.endswith('by -1')]
    c(len(hits) > 0 and (h1 < h0 or h1 == -1 or r.at(18.4)['thing'] == -1), 'the locked volley damages it',
      'hp %d -> %d, %d hits' % (h0, h1, len(hits)))

    # homing, not the aim: the torso turned 12 degrees west of the tank (inside the 16-degree cone), the tank targeted by
    # the test hook - a locked volley curves onto tank 6 (x 3163..3181 m); one fired before the lock flies straight
    # along the aim into tank 4 to its west
    def hits_x(rr):
        return [float(l.split(' at ')[1].split(',')[0]) for l in rr.out.splitlines() if l.startswith('bld hit') and l.endswith('by -1')]
    # (the Falcon Firemoth, actor 3, held where it starts: walking round the tanks it crossed the volley's path and, its
    # pieces' spheres being the shots' test (0x100103e0), took 3 of the missiles - agent G2)
    env = {'MW2_START': '316839,267000', 'MW2_START_HEADING': 188, 'MW2_TEST_THING': '9.5:6', 'MW2_BLD_TRACE': '1', 'MW2_TEST_HOLD_ACTOR': '3'}
    r = c.run('_off', secs=19, env=env, hold=cyc + [(12.5, 12.6, 'space')])
    c(r.at(12.4)['lock'] & 0x80, 'off-axis: locked when fired', 'lock 0x%x' % r.at(12.4)['lock'])
    hx = hits_x(r)
    c(len(hx) >= 10 and all(316352 <= x <= 318146 for x in hx), 'off-axis: the locked volley homes onto tank 6',
      '%d hits, x %s' % (len(hx), sorted(set(int(x) for x in hx))[:6]))
    r = c.run('_unlocked', secs=16, env=env, hold=cyc + [(10.5, 10.6, 'space')])
    c(r.at(10.4)['lock'] & 0x80 == 0, 'off-axis: not locked when fired early', 'lock 0x%x' % r.at(10.4)['lock'])
    hx = hits_x(r)
    c(not any(316352 <= x <= 318146 for x in hx), 'off-axis: the unlocked volley flies straight past tank 6',
      'x %s' % sorted(set(int(x) for x in hx))[:6])


@sequence
def jets_terminal_from_rest_and_running(c):
    """forward jets (GreyHome) until the tank is empty: the engine keeps ONE velocity vector (+0xf4 / +0xfc, 3Dfx
    0x10019310, DOS 0x26990) and the directional branch's thrust and drag act on all of it, the walking part included -
    the terminal speed is L = 2.5 x the top walking speed whether the jets start from a standstill or from a run (the
    port had dragged only the jets' share and added the walk on top: Nova 559 kph from FULL, user report 530). DOSBox
    ORANSCN1 (MCGA, cycles 40000, ZMBV), forward jets held for 13 s: Nova (NVA00STD) from rest 160 / 277 / 342 / 376 /
    391 / 399 kph at 1 / 2 / 3 / 4 / 5 / 6 s, then 403 until the fuel runs out ~10 s in; from FULL (159) 277 / 342 at 1 /
    2 s, then 403; Summoner (SMN00STD, FULL 132) 336 from rest and from FULL. With the tank empty the mech, carried off
    the falling ground, drops back with its speed held (the readout climbs by the vertical speed) and eases to the
    walking speed on landing"""
    for suf, mech, full, lo, hi, top in (('_nova_rest', 'nova/nva00std', False, 400, 406, 0),
                                          ('_nova_full', 'nova/nva00std', True, 400, 406, 160),
                                          ('_smn_rest', 'summoner/smn00std', False, 333, 339, 0),
                                          ('_smn_full', 'summoner/smn00std', True, 333, 339, 133)):
        r = c.run(suf, secs=24, keys=[(1, '0')] if full else [], hold=[(8, 21, 'home')], dump='/1', nostart=True,
                  mission='ORANSCN1', mech=mech, env={'MW2_KPH_TRACE': '1'})
        k0, k = kph_at(r, 7.0, 7.9), kph_at(r, 8.0, 17.9)
        term = kph_at(r, 15.0, 17.9)
        c(k0 and min(k0) == max(k0) == top, suf + ': before the jets %d kph' % top, str(sorted(set(k0))))
        c(term and lo <= min(term) and max(term) <= hi, suf + ': terminal %d..%d kph (DOSBox 403 / 336)' % (lo, hi),
          str(sorted(set(term))))
        c(k and max(k) <= hi, suf + ': never above the terminal while the jets push (the port had 559 from FULL)', str(max(k or [0])))
        if mech.startswith('nova') and not full:
            dos = ((1.0, 160), (2.0, 277), (3.0, 342), (4.0, 376), (5.0, 391))
            got = [(d, (kph_at(r, 8.0 + t - 0.05, 8.0 + t + 0.05) or [0])[-1]) for t, d in dos]
            c(all(abs(g - d) <= 12 for d, g in got), suf + ': climb within 12 kph of DOSBox', str(got))
        if full:
            got = [(d, (kph_at(r, 8.0 + t - 0.05, 8.0 + t + 0.05) or [0])[-1]) for t, d in ((1.0, 277), (2.0, 342))] if mech.startswith('nova') else []
            c(all(abs(g - d) <= 12 for d, g in got), suf + ': from FULL within 12 kph of DOSBox (277 / 342 at 1 / 2 s)', str(got))
            end = kph_at(r, 23.0, 24.0)
            c(end and min(end) == max(end) == top, suf + ': landed, back to the walking speed', str(sorted(set(end))))


@sequence
def jump_velocity_held_in_air(c):
    """airborne the velocity is not servoed (0x10019310 / DOS 0x26990: the walking approach is in the grounded branch
    only; the throttle servos run on): FULL pressed 1 s into a standing jump changes nothing until touch-down, then the
    speed eases up to FULL's. DOSBox ORANSCN1 Nova, j held 3 s, '0' at +1 s: the readout (the vertical speed only) is
    the same with and without the '0' until landing (129 kph at the top of the climb, 184 just before touch-down), then
    0 -> 159 within ~1 s; without it stays 0"""
    ra = c.run('_full', secs=24, keys=[(9, '0')], hold=[(8, 11, 'j')], dump='/1', nostart=True, mission='ORANSCN1',
               mech='nova/nva00std', env={'MW2_KPH_TRACE': '1'})
    rb = c.run('_none', secs=24, hold=[(8, 11, 'j')], dump='/1', nostart=True, mission='ORANSCN1', mech='nova/nva00std',
               env={'MW2_KPH_TRACE': '1'})
    a, b = kph_at(ra, 8.0, 20.5), kph_at(rb, 8.0, 20.5)
    c(a and a == b, 'in the air: the same readout with and without FULL', '%s / %s' % (a[::30], b[::30]))
    c(a and 120 <= max(kph_at(ra, 10.0, 11.5)) <= 135, 'the climb tops out ~129 kph (vertical, DOSBox 129)', str(max(kph_at(ra, 10.0, 11.5) or [0])))
    ea, eb = kph_at(ra, 23.0, 24.0), kph_at(rb, 23.0, 24.0)
    c(ea and min(ea) == max(ea) == 160, 'landed: eased up to FULL (160)', str(sorted(set(ea))))
    c(eb and max(eb) == 0, 'landed without the throttle: standing', str(sorted(set(eb))))
@sequence
def structure_bracket_zoomed(c):
    """user (2026-10-13, ORANSCN1, TEXTURES TITANIUM, zoomed): a structure targeted with q (TARGET_AT_RETICLE,
    0x1001d870) gets the corner brackets (0x10022830 -> 0x10022ea0) in the main view, not the nav marker - the target
    display showing it is not enough. ORANSCN1's pump station (structure 12, nav Alpha 70 m from it) from 93 m south,
    plain and zoomed x4 (Z held 1.5 s), then no mark once the target is reset (Ctrl+t: the selector empty, no nav
    selected - target_lost_no_marker); the same with the
    Titanium textures when the titanium/ folder is there. DOSBox SILVSCN1 (the other pump-station mission): q on a
    structure draws the red corners round it (docs/reference/structure_bracket_silv_dos.png)"""
    def check(r, what):
        c(r.at(10.5)['thing'] == 12, what + ': q targets the pump station (structure 12)', 'thing %d' % r.at(10.5)['thing'])
        c(r.at(10.5)['bracket'] == 2, what + ': a thing\'s corner brackets, not the nav marker', 'bracket %d' % r.at(10.5)['bracket'])
        c(r.at(12.5)['zoom'] > 3.9 and r.at(12.5)['bracket'] == 2, what + ': zoomed x4: still the brackets',
          'zoom %.2f bracket %d' % (r.at(12.5)['zoom'], r.at(12.5)['bracket']))
        c(r.at(14.5)['thing'] == -1 and r.at(14.5)['bracket'] == 0, what + ': target reset: no mark at all (the selector empty, 0x1001ce80 -> 0x10022830)',
          'thing %d bracket %d' % (r.at(14.5)['thing'], r.at(14.5)['bracket']))
    env = {'MW2_START': '89807,2080', 'MW2_START_HEADING': 0}   # BLKX 359 degrees (pump_tank_destroyed_stays_gone)
    keys = [(9.7, 'q'), (10, 'q'), (14, 'ctrl+t')]   # a plain structure: the second q (DAT_1024c8b0, target_q_twice)
    hold = [(10.6, 12.1, 'z')]
    r = c.run(secs=15, mission='ORANSCN1', env=env, keys=keys, hold=hold, dump='/0.5')
    check(r, 'original')
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: the Titanium run skipped')
        return
    e2 = dict(env, MW2_CONFIG=titanium_cfg('structure_bracket_zoomed_ti', tdir), MW2_SKYGND=os.path.join(tdir, 'SKYGND.PAR'), MW2_TEXTURES='titanium')
    t = c.run('_ti', secs=15, mission='ORANSCN1', env=e2, keys=keys, hold=hold, dump='/0.5')
    check(t, 'titanium')


@sequence
def cockpit_zoom_reset_held(c):
    """The zoom stays at 1× while the reset key is held and accepts a fresh Z press."""
    r = c.run(secs=5, nostart=True, dos_look=True, keys=[(2.1, 'ctrl+z')], dump='/0.1',
              hold=[(1, 2, 'z'), (2.1, 3.1, 'ctrl+z'), (3.6, 4, 'z')])
    c(r.at(1.95)['zoom'] > 3.9, 'the initial zoom reaches 4×')
    reset = r.span(2.2, 3.4)
    c(reset and all(s['zoom'] == 1 for s in reset), 'zoom stays at 1× through and after the reset')
    c(r.at(3.92)['zoom'] > 2, 'a new Z press zooms in again')


@sequence
def dos_satellite_ground_and_rubble(c):
    """The flat map background shares the DOS ground colour, and ruins have no red edges."""
    from collections import Counter
    from PIL import Image

    def pixels(r, tag, box=None):
        with Image.open(r.shots[tag]) as img:
            frame = img.crop(box) if box else img
            return Counter({rgb: count for count, rgb in frame.getcolors(frame.width * frame.height)})

    for mission in ('AQUASCN1', 'YELLSCN1', 'ORANSCN1'):
        r = c.run('_' + mission, secs=3.2, mission=mission, nostart=True, dos_look=True, size='640x480',
                  shots=[(2.9, 'pit'), (3, 'map')], keys=[(2.95, 'f3')])
        pit = pixels(r, 'pit').most_common(1)[0][0]
        sat = pixels(r, 'map').most_common(1)[0][0]
        c(pit == sat, mission + ' uses the cockpit ground colour', '%s / %s' % (pit, sat))
    r = c.run('_rubble', secs=4, mission='SILVSCN1', nostart=True, dos_look=True, size='640x480',
              shots=[(3.8, 'map')], keys=[(3, 'f3')],
              env={'MW2_START': '3050,-8500', 'MW2_TEST_BLD_KILL': '1:40'})
    colours = pixels(r, 'map', (253, 147, 394, 286))
    c(r.last['bld_destroyed'] > 0 and colours[(0, 0, 0)] > 600, 'destroyed plant has a black silhouette')
    c(colours[(207, 24, 24)] == 0, 'destroyed plant has no red edges')


@sequence
def dos_satellite_with_hud_hidden(c):
    """F11 hides the instruments while the overhead view and its map objects stay visible."""
    r = c.run(secs=13.2, throttle=0, mission='BRONSCN1', dos_look=True, size='640x480',
              keys=[(9.66, 'f3'), (10.53, 'x'), (11.15, 'x'), (11.8, 'f11'), (12.42, 'f11')],
              shots=[(11.6, 'map'), (12.2, 'hidden'), (12.8, 'restored')],
              env={'MW2_TEST_PASSIVE': 1})
    for t, shot, hidden in ((11.6, 'map', 0), (12.2, 'hidden', 1), (12.8, 'restored', 0)):
        state = r.at(t)
        c((state.get('satmap'), state.get('sat_i'), state.get('hud_off')) == (1, 2, hidden),
          shot + ' keeps the 250 m map open')
        black = count_px(r.shots[shot], lambda red, green, blue: (red == 0) & (green == 0) & (blue == 0),
                         (160 / 640, 60 / 480, 635 / 640, 405 / 480))
        c(black > 300, shot + ' draws the convoy silhouette', str(black))
        compass = count_px(r.shots[shot], lambda red, green, blue: (red < 25) & (green > 140) & (blue < 25),
                           (235 / 640, 31 / 480, 405 / 640, 59 / 480))
        c(compass < 5 if hidden else compass > 25, shot + ' has the expected compass visibility', str(compass))
        bearing = count_px(r.shots[shot], lambda red, green, blue: (red < 25) & (green > 140) & (blue < 25),
                           (5 / 640, 24 / 480, 120 / 640, 39 / 480))
        c(bearing > 20, shot + ' keeps the map bearing readout', str(bearing))


@sequence
def dos_satellite_readouts_after_startup(c):
    """The open map keeps its readouts through shutdown and a fresh map waits for power."""
    run = c.run(secs=11.4, throttle=0, mission='BROWSCN1', dos_look=True, size='640x480',
                keys=[(3.5, 'f3'), (9.1, 's'), (10.2, 'f3'), (10.75, 'f3')],
                shots=[(4.0, 'starting'), (8.5, 'online'), (9.9, 'shutdown'), (11.15, 'reopened')],
                env={'MW2_TEST_PASSIVE': 1, 'SDL_AUDIODRIVER': 'none'})
    for time, shot, power, readouts in ((4.0, 'starting', 1, False), (8.5, 'online', 2, True),
                                        (9.9, 'shutdown', 3, True), (11.15, 'reopened', 3, False)):
        state = run.at(time)
        c((state.get('satmap'), state.get('pow')) == (1, power), shot + ' keeps the map open')
        bearing = count_px(run.shots[shot], lambda r, g, b: (r < 25) & (g > 140) & (b < 25),
                           (5 / 640, 29 / 480, 120 / 640, 38 / 480))
        c(bearing > 20 if readouts else bearing < 5, shot + ' has the expected bearing readout', str(bearing))


@sequence
def dos_satellite_startup_weapon_deadline(c):
    """The Mad Dog's right LRM 20 name appears after DOS tick 758."""
    frames = ' '.join(map(str, range(168, 827, 14)))
    run = c.run(secs=4.5, throttle=0, twist=0, mission='FUC2SCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(637 / 182, 'f3'), (707 / 182, 'x')],
                shots=[(735 / 182, 'before'), (749 / 182, 'after')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    for shot, expected in (('before', 0), ('after', 127)):
        ink = count_px(run.shots[shot], lambda r, g, b: (r == 0) & (g == 227) & (b == 0),
                       (538 / 640, 84 / 480, 572 / 640, 95 / 480))
        c(ink == expected, shot + ' shows the expected weapon name pixels', str(ink))


@sequence
def dos_radio_outlasts_satellite_view(c):
    """An active radio line remains visible when returning to the cockpit with F11 on."""
    from PIL import Image, ImageChops

    r = c.run(secs=21, throttle=0, dos_look=True, size='640x480', dump='/0.025',
              keys=[(9.0, 'f3'), (9.25, 'f11'), (9.5, 'f3')],
              shots=[(9.4, 'satellite'), (9.7, 'cockpit'), (20.0, 'expired')],
              env={'MW2_TEST_PASSIVE': 1, 'SDL_AUDIODRIVER': 'none'})
    c((r.at(9.4).get('satmap'), r.at(9.7).get('satmap'), r.at(9.7).get('hud_off')) == (1, 0, 1),
      'returned to the cockpit while the instruments are hidden')
    bar = (0, 0, 638, 29)
    with Image.open(r.shots['satellite']) as satellite, Image.open(r.shots['cockpit']) as cockpit, \
            Image.open(r.shots['expired']) as expired:
        message = satellite.crop(bar)
        c(ImageChops.difference(message, cockpit.crop(bar)).getbbox() is None,
          'the satellite message is still visible after closing the map')
        c(cockpit.getpixel((300, 15)) == (101, 101, 101) and
          expired.getpixel((300, 15)) != cockpit.getpixel((300, 15)),
          'the grey message bar disappears after its duration')


@sequence
def dos_satellite_fire_uses_active_palette(c):
    """The fires on Temper Edge follow Light Amplification while the map stays open."""
    r = c.run(secs=16, throttle=0, dos_look=True, mech=None, mission='TAUPSCN1', size='640x480',
              keys=[(9.5, 'f3'), (10.8, 'l'), (13.5, 'l')],
              shots=[(10.2, 'ordinary'), (12.7, 'amplified'), (15.5, 'restored')],
              env={'SDL_AUDIODRIVER': 'none', 'MW2_HUD_LAYOUT': 'original'})
    # Cover the tilted card's full projection and exclude the map's gold view cone.
    def orange(r, g, b):
        return (r > 110) & (g > 32) & (b < 160) & (r - g > 24) & (g - b > 20)

    count = [count_px(r.shots[shot], orange, (120 / 640, 330 / 480, 235 / 640, 1))
             for shot in ('ordinary', 'amplified', 'restored')]
    c(count[0] > 10 and 0 <= count[1] < 3 and count[2] > 10,
      'the visible fires lose their orange palette in Light Amplification and regain it afterwards', str(count))


@sequence
def dos_satellite_keeps_arena_and_training_scenery(c):
    """Hazen Arena's geometry and Cadet Training's unnamed structures stay on the map."""
    arena = c.run('_arena', secs=11, throttle=0, dos_look=True, size='640x480', mission='CINDSCN1',
                  keys=[(9.0, 'f3'), (9.6, 'x')], shots=[(10.3, 'map')])
    dark = lambda r, g, b: (r < 25) & (g < 25) & (b < 25)
    ground = count_px(arena.shots['map'], dark, (0.10, 0.14, 0.34, 0.38))
    apron = count_px(arena.shots['map'], dark, (300 / 640, 197 / 480, 340 / 640, 270 / 480))
    c(ground > 12000 and apron > 2500, 'Hazen Arena floor and entrance apron intersect the 500 m map',
      str((ground, apron)))

    training = c.run('_training', secs=11, throttle=0, dos_look=True, size='640x480', mission='TNJ1SCN1',
                     keys=[(9.0, 'f3'), (9.6, 'x')], shots=[(10.3, 'map')])
    vertical = count_px(training.shots['map'], dark, (99 / 640, 115 / 480, 110 / 640, 245 / 480))
    horizontal = count_px(training.shots['map'], dark, (168 / 640, 294 / 480, 260 / 640, 305 / 480))
    c(vertical > 1250 and horizontal > 880, 'the Cadet Training ramps remain visible as neutral scenery',
      str((vertical, horizontal)))
    platform = count_px(training.shots['map'], lambda r, g, b: (r == 77) & (g == 77) & (b == 77),
                        (115 / 640, 280 / 480, 140 / 640, 320 / 480))
    c(platform >= 950, 'the training platform uses the DOS shade from the authored reversed altitude range', str(platform))


@sequence
def dos_satellite_city_motion(c):
    """Static building edges scroll between DOS simulation updates at 144 Hz."""
    from PIL import Image
    import numpy as np

    cases = (
        ('BLONSCN1', '0,0', '90', (156, 63, 217, 116)),
        ('MAROSCN1', '-77463,-56872', '45', (462, 142, 554, 187)),
    )
    shots = [(4.0 + i / 144, f'map{i:02d}') for i in range(26)]
    for mission, start, heading, crop in cases:
        run = c.run('_' + mission, secs=4.25, mission=mission, dos_look=True, nostart=True,
                    size='640x480', throttle=1, twist=0, keys=[(.4, 'f3')], shots=shots,
                    env={'MW2_START': start, 'MW2_START_HEADING': heading, 'MW2_TEST_PASSIVE': '1',
                         'MW2_TEST_FPS': '144', 'SDL_AUDIODRIVER': 'none'})
        frames = []
        for _, label in shots:
            with Image.open(run.shots[label]) as image:
                frames.append(np.asarray(image.crop(crop), dtype=np.int16))
        changes = [int(np.abs(a - b).sum()) for a, b in zip(frames, frames[1:])]
        c(sum(change > 0 for change in changes) >= 20 and max(changes) < 4 * np.median(changes),
          mission + ' scrolls the sampled facade steadily across display frames', str(changes))


@sequence
def dos_satellite_city_fire_and_smoke(c):
    """The overhead view depth-orders tilted effect cards and mechs with buildings."""
    from PIL import Image

    cases = (
        ('BLONSCN1', '1', {(60, 36): (12, 12, 12), (114, 118): (243, 134, 48),
                           (141, 127): (65, 65, 48), (319, 233): (48, 48, 40),
                           (320, 235): (48, 48, 40), (322, 236): (48, 48, 40)}),
        ('MAROSCN1', '0', {(197, 163): (255, 203, 105), (200, 297): (8, 8, 8),
                           (206, 300): (4, 4, 4)}),
    )
    frames = ' '.join(map(str, range(168, 1555, 14)))
    for mission, clan, expected in cases:
        run = c.run('_' + mission, secs=8.45, throttle=0, twist=0, mission=mission, dos_look=True,
                    size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3'), (1463 / 182, 'x')],
                    shots=[(1505 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': clan,
                                                       'SDL_AUDIODRIVER': 'none'})
        with Image.open(run.shots['map']) as image:
            observed = {point: image.getpixel(point) for point in expected}
        c(observed == expected, mission + ' matches the original city effect and building pixels', str(observed))


@sequence
def dos_satellite_projectile_faces(c):
    """Golden Spade's laser bolts and debris use the DOS pool faces."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 2870, 14)))
    run = c.run(secs=15.6, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True, mech=None,
                size='640x480', keys=[(973 / 182, '5'), (1715 / 182, 'f3'), (2037 / 182, 'x'), (2541 / 182, 'f11')],
                shots=[(2289 / 182, 'lasers'), (2793 / 182, 'debris')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480', 'MW2_CLAN': '0',
                     'SDL_AUDIODRIVER': 'none'})
    gold, terrain = (190, 146, 0), (12, 16, 12)
    expected = {(7, 57): gold, (6, 59): gold, (4, 62): gold, (26, 70): gold, (22, 76): gold,
                (77, 102): gold, (73, 108): gold, (8, 57): terrain, (25, 70): terrain}
    with Image.open(run.shots['lasers']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'the three laser bolts and adjacent terrain match the native frame', str(actual))
    debris = (81, 85, 32)
    expected = {(316, 214): debris, (315, 215): debris, (304, 230): debris, (305, 231): debris,
                (307, 232): debris, (318, 214): terrain, (303, 230): terrain}
    with Image.open(run.shots['debris']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'the tumbling fragments and adjacent terrain match the native frame', str(actual))


@sequence
def dos_satellite_overlapping_impact_cards(c):
    """Two Golden Spade impacts share the original texture timer and draw depth."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 2870, 14)))
    run = c.run(secs=15.6, mission='GOLDSCN1', dos_look=True, mech='maddog/mdg00std', size='640x480',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x'), (2555 / 182, 'f11')],
                shots=[(2793 / 182, 'impacts')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                                                      'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    terrain = (12, 16, 12)
    expected = {(316, 230): terrain, (319, 233): (0, 211, 0),
                (316, 242): (255, 138, 65), (328, 242): terrain,
                (340, 242): terrain, (319, 245): (186, 81, 24)}
    with Image.open(run.shots['impacts']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'both impacts and the visible terrain and hull outline match DOS', str(actual))


@sequence
def dos_satellite_removes_debris_at_second_contact(c):
    """Golden Spade removes the settled fragment before sorting the impact cards."""
    from PIL import Image

    ticks = ' '.join(map(str, range(168, 2870, 14)))
    run = c.run(secs=15.6, mission='GOLDSCN1', dos_look=True, mech='maddog/mdg00std', size='1024x768',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x'), (2555 / 182, 'f11')],
                hold=[(1589 / 182, 1659 / 182, 'right'), (1883 / 182, 2079 / 182, 'space'),
                      (2331 / 182, 2583 / 182, 'space')],
                shots=[(2793 / 182, 'impacts')], env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_RENDER': '1024x768',
                                                      'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    expected = {(511, 390): (150, 73, 24), (510, 393): (186, 81, 24), (511, 398): (255, 170, 89),
                (514, 400): (150, 73, 24), (509, 404): (255, 243, 154)}
    with Image.open(run.shots['impacts']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'the crossing impact cards keep their DOS draw order', str(actual))


@sequence
def dos_heat_rate_uses_simulation_cadence(c):
    """The heat-rate bar uses the recorded heat gain from each DOS update."""
    from PIL import Image

    ticks = ' '.join(map(str, range(168, 2366, 14)))
    run = c.run(secs=12.9, throttle=-9, twist=-999, mission='RED_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x')],
                hold=[(1589 / 182, 1659 / 182, 'right'), (1883 / 182, 2079 / 182, 'space')],
                shots=[(2289 / 182, 'heat')], env={'MW2_CLAN': '1', 'MW2_RENDER': '640x480',
                                                    'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    expected = {(343, 428): (190, 146, 0), (344, 432): (255, 207, 0), (345, 436): (121, 97, 0)}
    with Image.open(run.shots['heat']) as image:
        colours = {point: image.getpixel(point) for point in expected}
    c(colours == expected, 'the heat-rate bar uses the original yellow bands', str(colours))


@sequence
def dos_satellite_keeps_edge_on_radar_face(c):
    """The animated radar face joins the same overhead sort as DOS."""
    from PIL import Image

    ticks = ' '.join(map(str, range(168, 2870, 14)))
    run = c.run(secs=15.6, throttle=-9, twist=-999, mission='FUCHSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x'), (2555 / 182, 'f11')],
                hold=[(1561 / 182, 1687 / 182, 'right'), (2121 / 182, 2191 / 182, 'left')],
                shots=[(2793 / 182, 'radar')], env={'MW2_CLAN': '1', 'MW2_RENDER': '640x480',
                                                     'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    points = ((149, 407), (141, 410), (127, 415), (122, 417))
    with Image.open(run.shots['radar']) as image:
        colours = [image.getpixel(point) for point in points]
    c(colours == [(0, 0, 0)] * len(points), 'the radar face covers its original four map samples', str(colours))


@sequence
def dos_satellite_interleaves_live_effects_and_hulls(c):
    """Aquiline Fire queues the impact objects before authored scenery."""
    from PIL import Image

    ticks = ' '.join(map(str, range(168, 2870, 14)))
    run = c.run(secs=15.6, throttle=-9, twist=-999, mission='AQUASCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x'), (2555 / 182, 'f11')],
                hold=[(1561 / 182, 1687 / 182, 'right'), (2121 / 182, 2191 / 182, 'left')],
                shots=[(2793 / 182, 'map')], env={'MW2_CLAN': '0', 'MW2_RENDER': '640x480',
                                                   'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    points = ((246, 220), (267, 291), (273, 295), (279, 300), (292, 311))
    with Image.open(run.shots['map']) as image:
        colours = [image.getpixel(point) for point in points]
    c(colours == [(0, 0, 0)] * len(points), 'the DropShip fills the same overlap pixels as DOS', str(colours))


@sequence
def dos_satellite_armor_veil_depth_and_waypoints(c):
    """Reject terrain below the planet and place the waypoint on its DOS map pixel."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1624, 14)))
    run = c.run(secs=8.75, throttle=0, twist=0, mission='PUCESCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std',
                keys=[(1393 / 182, 'f3'), (1463 / 182, 'x'), (1533 / 182, 'f11')],
                shots=[(1435 / 182, 'map'), (1505 / 182, 'zoom'), (1561 / 182, 'hidden')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    with Image.open(run.shots['map']) as image:
        for point in ((273, 46), (595, 469)):
            color = image.getpixel(point)
            c(color == (0, 81, 121), 'ground remains visible at %s' % (point,), str(color))
        c(all(image.getpixel((x, 310)) == (0, 0, 0) for x in range(190, 194)),
          'the outline fill includes the four bottom span pixels')
    with Image.open(run.shots['zoom']) as image:
        c(image.getpixel((410, 428)) == (255, 207, 0), 'the waypoint appears at its native 500 m position')
        c(image.getpixel((410, 433)) == (0, 81, 121), 'the previous waypoint pixel shows ground')
    c(run.last.get('hud_off') == 1, 'the instruments are hidden')
    with Image.open(run.shots['hidden']) as image:
        c(image.getpixel((410, 428)) == (255, 207, 0), 'the waypoint remains visible with the instruments hidden')


@sequence
def dos_satellite_below_sea_level(c):
    """Below-sea-level faces retain their place in the DOS map's depth sort."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1527, 14)))
    run = c.run(secs=8.2, throttle=0, twist=0, mission='FUCHSCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3')],
                shots=[(1435 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1',
                                                 'SDL_AUDIODRIVER': 'none'})
    expected = {(2, 183): (101, 146, 142), (3, 183): (97, 134, 134), (17, 189): (97, 134, 134),
                (335, 206): (0, 255, 32), (372, 205): (0, 0, 0)}
    with Image.open(run.shots['map']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'mountain dither and firebase outlines match the native depth order', str(actual))


@sequence
def dos_satellite_background_face_order(c):
    """The Falcon arena's coplanar hex floor sits behind ordinary map faces."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 827, 14)))
    run = c.run(secs=4.05, throttle=0, twist=0, mission='CIN2SCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(637 / 182, 'f3')],
                shots=[(679 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1',
                                                'SDL_AUDIODRIVER': 'none'})
    expected = {(209, 105): (8, 12, 12), (262, 190): (4, 4, 8), (398, 226): (0, 4, 8),
                (97, 303): (20, 20, 20), (395, 422): (0, 0, 0)}
    with Image.open(run.shots['map']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'the floor and overlapping scenery match the native map', str(actual))


@sequence
def dos_satellite_undetached_arena_dome(c):
    """The arena dome has no owning sky tree and stays in the DOS map."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 827, 14)))
    run = c.run(secs=4.5, throttle=0, twist=0, mission='MAR2SCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std',
                keys=[(637 / 182, 'f3'), (707 / 182, 'x'), (763 / 182, 'f11')],
                shots=[(679 / 182, 'wide'), (749 / 182, 'hidden')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    for shot, points in (('wide', ((308, 64), (189, 235), (164, 391))),
                         ('hidden', ((146, 74), (63, 204), (14, 450)))):
        with Image.open(run.shots[shot]) as image:
            actual = [image.getpixel(point) for point in points]
        c(actual == [(97, 121, 130)] * len(points), shot + ' draws the dome edge', str(actual))


@sequence
def dos_satellite_vehicle_light_points(c):
    """The DOS map plots vehicle lights with their current palette indices."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1555, 14)))
    run = c.run(secs=8.55, throttle=0, twist=0, mission='TEALSCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3'), (1463 / 182, 'x')],
                shots=[(1435 / 182, 'wide'), (1505 / 182, 'zoom')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    cases = {
        'wide': {(341, 196): (0, 0, 0), (380, 196): (0, 0, 0),
                 (341, 214): (0, 0, 60), (380, 214): (0, 0, 60)},
        'zoom': dict.fromkeys(((362, 153), (439, 153), (362, 188), (439, 188)), (0, 0, 0)),
    }
    for shot, expected in cases.items():
        with Image.open(run.shots[shot]) as image:
            actual = {point: image.getpixel(point) for point in expected}
        c(actual == expected, shot + ' plots the original point colours', str(actual))


@sequence
def dos_satellite_hidden_unit_roots(c):
    """Hazen Arena's inactive reserve hulls leave their DUMMY roots in the DOS map."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1485, 14)))
    run = c.run(secs=8.2, throttle=0, twist=0, mission='JILLSCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3')],
                shots=[(1435 / 182, 'map')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    expected = {(589, 67): (12, 12, 12), (590, 67): (0, 0, 0),
                (50, 71): (12, 12, 12), (51, 71): (0, 0, 0)}
    with Image.open(run.shots['map']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'the two visible reserve roots draw single black pixels against the floor', str(actual))


@sequence
def dos_satellite_native_resolutions(c):
    """Rasterize the map at the selected VGA or XGA dimensions before presenting it."""
    from PIL import Image

    cases = (
        ('arena-vga', 'JILLSCN1', '320x200', '640x480', 'wide',
         {(50, 85): (12, 12, 12), (156, 214): (56, 40, 40), (544, 123): (60, 48, 44)}),
        ('training-vga', 'TNJ1SCN1', '320x200', '640x480', 'zoom',
         {(126, 37): (0, 0, 0), (48, 46): (85, 85, 85), (130, 104): (81, 81, 81)}),
        ('city-xga', 'BLONSCN1', '1024x768', '1024x768', 'zoom',
         {(188, 183): (146, 73, 28), (707, 200): (65, 65, 48), (310, 465): (203, 203, 203)}),
    )
    frames = ' '.join(map(str, range(168, 1555, 14)))
    for mode, mission, render, window, shot, expected in cases:
        run = c.run('_' + mode, secs=8.55, throttle=0, twist=0, mission=mission, dos_look=True,
                    size=window, mech='maddog/mdg00std', keys=[(1393 / 182, 'f3'), (1463 / 182, 'x')],
                    shots=[(1435 / 182, 'wide'), (1505 / 182, 'zoom')],
                    env={'MW2_RENDER': render, 'MW2_TEST_FRAME_TICKS': frames,
                         'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
        with Image.open(run.shots[shot]) as image:
            actual = {point: image.getpixel(point) for point in expected}
        c(actual == expected, mode + ' uses the original map pixel grid', str(actual))


@sequence
def dos_satellite_low_detail_keeps_startup_order(c):
    """The first full-detail camera establishes the order of later turret swaps."""
    from PIL import Image

    with open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb') as source:
        settings = bytearray(source.read())
    settings[28:32] = bytes(4)
    frames = ' '.join(map(str, range(168, 1471, 14)))
    run = c.run(secs=8.07, throttle=0, twist=0, mission='FUCHSCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3')],
                shots=[(1435 / 182, 'map')], files={'MW2SND.CFG': bytes(settings)},
                env={'MW2_RENDER': '320x200', 'MW2_TEST_FRAME_TICKS': frames,
                     'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    expected = {(70, 85): (101, 146, 142), (462, 159): (81, 117, 113),
                (276, 210): (0, 255, 32), (534, 478): (81, 117, 113)}
    with Image.open(run.shots['map']) as image:
        actual = {point: image.getpixel(point) for point in expected}
    c(actual == expected, 'the turret order preserves the original dither and outlines', str(actual))


@sequence
def dos_satellite_silent_thunder_near_clip(c):
    """Clip terrain at the DOS map's near plane in fixed and scrolling views."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1555, 14)))
    exact = c.run('_native_ticks', secs=8.45, throttle=0, twist=0, mission='PINKSCN1', dos_look=True,
                  size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3'), (1463 / 182, 'x')],
                  shots=[(1505 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1',
                                                     'SDL_AUDIODRIVER': 'none'})
    with Image.open(exact.shots['map']) as photo:
        c(photo.getpixel((64, 469)) == (48, 8, 12), 'the map excludes terrain above its near plane')
        c(photo.getpixel((195, 447)) == (113, 28, 24), 'the visible part of the slope remains shaded')
    shots = [((frame + .2) / 144, str(frame)) for frame in range(288, 312)]
    moving = c.run('_scrolling', secs=2.21, throttle=1, twist=0, mission='PINKSCN1', dos_look=True,
                   size='640x480', mech='maddog/mdg00std', nostart=True, keys=[(.5, 'f3')],
                   shots=shots, dump='/0.00694', env={'MW2_TEST_FPS': '144', 'MW2_SAT_ZOOM': '1',
                                                       'MW2_CLAN': '1', 'MW2_TEST_PASSIVE': '1',
                                                       'SDL_AUDIODRIVER': 'none'})
    crops = []
    for _, label in shots:
        with Image.open(moving.shots[label]) as photo:
            crops.append(photo.crop((0, 380, 240, 480)).tobytes())
    with Image.open(moving.shots[shots[0][1]]) as photo:
        c(photo.getpixel((64, 469)) == (48, 8, 12), 'the scrolling map clips the same slope')
    updates = {state['now'] for state in moving.states if shots[0][0] <= state['t'] <= shots[-1][0]}
    changes = sum(first != second for first, second in zip(crops, crops[1:]))
    c(len(updates) <= 8 and changes >= 13, 'the clipped terrain scrolls between DOS updates',
      f'{len(updates)} updates, {changes} display changes')


@sequence
def dos_satellite_training_roof_edges(c):
    """Match roof edges at the DOS projection and at equal depth."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1624, 14)))
    cases = (('TNJ1SCN1', '1', (56, 44, 32), (85, 85, 85)), ('TNW1SCN1', '0', (52, 36, 20), (0, 0, 0)))
    for mission, clan, ground, edge in cases:
        run = c.run('_' + mission, secs=8.75, throttle=0, twist=0, mission=mission, dos_look=True,
                    size='640x480', mech='maddog/mdg00std',
                    keys=[(1393 / 182, 'f3'), (1463 / 182, 'x'), (1533 / 182, 'f11')],
                    shots=[(1561 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': clan,
                                                       'SDL_AUDIODRIVER': 'none'})
        with Image.open(run.shots['map']) as image:
            c(image.getpixel((115, 350)) == ground, mission + ' shows ground below the platform')
            c(image.getpixel((110, 48)) == (85, 85, 85), mission + ' shows the training complex roof edge')
            c(image.getpixel((124, 69)) == edge, mission + ' draws the tied roof faces in DOS order')


@sequence
def dos_satellite_sight_lines(c):
    """Temper Edge draws both sight lines at the native fixed-point slope."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1555, 14)))
    run = c.run(secs=8.45, throttle=0, twist=0, mission='TAUPSCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3'), (1463 / 182, 'x')],
                shots=[(1505 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '0',
                                                   'SDL_AUDIODRIVER': 'none'})
    points = ((266, 255), (143, 288), (31, 318), (347, 343), (365, 410), (381, 470))
    with Image.open(run.shots['map']) as image:
        for point in points:
            color = image.getpixel(point)
            c(color == (121, 97, 0), 'the sight line crosses %s' % (point,), str(color))


@sequence
def dos_satellite_rotated_scenery(c):
    """Rotated scenery preserves the DOS edge and equal-depth draw order."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1527, 14)))
    cases = {
        'BROWSCN1': {(2, 325): (28, 4, 16), (3, 325): (44, 8, 16),
                     (8, 342): (28, 4, 16), (9, 342): (44, 8, 16),
                     (274, 404): (28, 4, 16), (381, 284): (101, 24, 20)},
        'MAROSCN1': {(144, 132): (16, 16, 16), (144, 133): (20, 20, 20),
                     (90, 202): (0, 255, 85), (245, 248): (0, 255, 85), (246, 248): (0, 255, 85)},
    }
    for mission, expected in cases.items():
        run = c.run('_' + mission, secs=8.2, throttle=0, twist=0, mission=mission, dos_look=True,
                    size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3')],
                    shots=[(1435 / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '0',
                                                    'SDL_AUDIODRIVER': 'none'})
        with Image.open(run.shots['map']) as image:
            actual = {point: image.getpixel(point) for point in expected}
        c(actual == expected, mission + ' matches the original scenery pixels', str(actual))


@sequence
def cadet_outer_windows_stay_in_front(c):
    """Match the upper glass spans from two angles in each DOS Cadet Training map."""
    import numpy as np
    from PIL import Image

    cases = (
        (90, '-23500,0', (367, 123, 393, 134), [(0, 24)] + [(0, 0)] * 6 + [(0, 23), (0, 24), (0, 26), (0, 26)]),
        (96, '-23498,16', (313, 127, 340, 137), [(0, 0)] * 5 + [(9, 27)] * 5),
    )
    config = os.path.join(OUT, c.name, 'exact.cfg')
    os.makedirs(os.path.dirname(config), exist_ok=True)
    with open(config, 'w') as f:
        f.write('render=full-native\ndos_shading=dithered\nhud_layout=original\n')
    frames = ' '.join(map(str, range(168, 966, 14)))
    for mission, clan in (('TNJ1SCN1', '1'), ('TNW1SCN1', '0')):
        for angle, start, box, spans in cases:
            run = c.run(f'_{mission}_{angle}', secs=4.6, mission=mission, dos_look=True, mech=None,
                        size='640x480', throttle=0, shots=[(791 / 182, 'window')],
                        env={'MW2_START': start, 'MW2_START_HEADING': str(angle), 'MW2_CLAN': clan,
                             'MW2_CONFIG': config, 'MW2_RENDER': '640x480', 'MW2_TEST_FRAME_TICKS': frames,
                             'SDL_AUDIODRIVER': 'none'})
            with Image.open(run.shots['window']) as image:
                pixels = np.asarray(image.crop(box), dtype=np.int16)
            glass = (pixels[:, :, 2] - pixels[:, :, 0] > 20) & (pixels[:, :, 2] > 48)
            columns = np.arange(glass.shape[1])
            expected = np.array([(columns >= begin) & (columns < end) for begin, end in spans])
            c(np.array_equal(glass, expected), f'{mission} has the original upper glass at {angle} degrees',
              f'{int((glass != expected).sum())} mismatched pixels')


@sequence
def cadet_lower_windows_native_depth(c):
    """Keep the outer training windows visible at distance, behind the gantry."""
    import numpy as np
    from PIL import Image

    config = os.path.join(OUT, c.name, 'full-native.cfg')
    os.makedirs(os.path.dirname(config), exist_ok=True)
    with open(config, 'w') as f:
        f.write('render=full-native\ndos_shading=dithered\n')
    frames = ' '.join(map(str, range(168, 485, 28)))
    cases = (
        ('TNW1SCN1', '0', 160, '-24477,19169', (940, 519, 947, 524)),
        ('TNW1SCN1', '0', 200, '-10522,19169', (974, 524, 978, 528)),
        ('TNJ1SCN1', '1', 160, '-24477,19169', (940, 519, 947, 524)),
        # Sample below the foreground crossbeam at this angle.
        ('TNW1SCN1', '0', 180, '-17500,42000', (960, 534, 968, 538)),
    )
    for mission, clan, heading, start, box in cases:
        run = c.run(f'_{mission}_{heading}', secs=0.8, mission=mission, dos_look=True,
                    mech=None, size='1920x1080', throttle=0, nostart=True,
                    env={'MW2_START': start, 'MW2_START_HEADING': str(heading), 'MW2_CLAN': clan,
                         'MW2_CONFIG': config, 'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
        if not os.path.isfile(run.shots['final']):
            c(False, f'{mission} produced a window capture at {heading} degrees')
            continue
        with Image.open(run.shots['final']) as image:
            pixels = np.asarray(image.crop(box), dtype=np.int16)
            glass = (pixels[:, :, 2] > pixels[:, :, 0] + 10) & (pixels[:, :, 2] > 46)
            c(glass.mean() >= 0.9, f'{mission} draws the lower glass at {heading} degrees',
              f'{glass.sum()} of {glass.size} glass pixels')
            if heading == 160:
                gantry = np.asarray(image.crop((899, 521, 908, 524)))
                dark = (gantry.max(axis=2) < 26).sum()
                c(dark >= 18, f'{mission} keeps the foreground gantry in front of the glass', str(dark))


@sequence
def dos_satellite_building_detail(c):
    """Bone Machine's firebase structures use the DOS overhead camera's authored detail level."""
    run = c.run(secs=14.3, throttle=0, dos_look=True, size='640x480', mission='FUCHSCN1',
                keys=[(12.4, 'f3'), (13.1, 'x'), (13.68, 'f11')], shots=[(14.08, 'map')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, 2633, 14)))})
    state = run.at(14.08)
    c((state.get('satmap'), state.get('hud_off')) == (1, 1), 'the zoomed map stays visible with the cockpit instruments off')
    # A patch inside the DOS silhouette also avoids renderer-specific line coverage.
    dark = count_px(run.shots['map'], lambda r, g, b: (r < 25) & (g < 25) & (b < 25),
                    (295 / 640, 359 / 480, 304 / 640, 368 / 480))
    c(dark >= 72, 'the firebase uses its simpler overhead silhouette at 500 m', str(dark))


@sequence
def dos_satellite_structure_convergence(c):
    """The map's active building mesh sets the Mad Dog's arm convergence."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 2870, 14)))
    run = c.run(secs=15.6, mission='TEALSCN1', dos_look=True, size='640x480', mech='maddog/mdg00std',
                keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x'), (2555 / 182, 'f11')],
                hold=[(1561 / 182, 1687 / 182, 'right'), (2121 / 182, 2191 / 182, 'left')],
                shots=[(2793 / 182, 'map')], env={'MW2_RENDER': '640x480', 'MW2_TEST_FRAME_TICKS': frames,
                                                   'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    with Image.open(run.shots['map']) as image:
        color = image.getpixel((327, 239))
    c(color == (0, 211, 0), 'the right arm outline reaches its DOS position', str(color))


@sequence
def dos_satellite_clips_waypoint_center(c):
    """Clip an unselected waypoint as soon as its centre leaves the DOS map."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 2870, 14)))
    r = c.run(secs=15.6, mission='PUCESCN1', dos_look=True, size='1024x768', mech='maddog/mdg00std',
              keys=[(1463 / 182, '5'), (1729 / 182, 'f3'), (2051 / 182, 'x'), (2555 / 182, 'f11')],
              hold=[(1561 / 182, 1687 / 182, 'right'), (2121 / 182, 2191 / 182, 'left')],
              shots=[(2779 / 182, 'visible'), (2793 / 182, 'outside')],
              env={'MW2_RENDER': '1024x768', 'MW2_TEST_FRAME_TICKS': frames,
                   'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    with Image.open(r.shots['visible']) as image:
        pixel = image.getpixel((611, 767))
        c(pixel == (255, 207, 0), 'the waypoint can draw through the last visible row', str(pixel))
    with Image.open(r.shots['outside']) as image:
        pixel = image.getpixel((611, 767))
        c(pixel == (0, 81, 121), 'the waypoint disappears when its centre reaches row 768', str(pixel))


@sequence
def dos_satellite_widescreen_edges(c):
    """Place satellite labels and a selected off-map navpoint at the drawable edges."""
    from PIL import Image

    for label, x, edge in (('left', 438000, (0, 220, 20, 260)),
                           ('right', 200000, (940, 220, 960, 260))):
        r = c.run('_' + label, secs=3.2, throttle=0, mission='YELLSCN1', dos_look=True, nostart=True,
                  size='960x480', keys=[(0.6, 'f3'), (1.7, 'n'), (2.7, 'f11')],
                  shots=[(1.3, 'clear'), (2.5, 'target'), (3.0, 'hidden')],
                  env={'MW2_START': f'{x},247736', 'MW2_HUD_LAYOUT': 'wide'}, files=voice_off_cfg())
        c(r.at(2.5).get('nav') >= 0, 'a navpoint is selected')
        c(r.at(3.0).get('hud_off') == 1, 'the instruments are hidden')
        for shot in ('target', 'hidden'):
            with Image.open(r.shots[shot]) as target:
                crop = target.crop(edge)
                columns = [u for u in range(crop.width) if any(
                    crop.getpixel((u, v)) == (0, 211, 0) for v in range(crop.height))]
                inset = (min(columns) if label == 'left' else crop.width - 1 - max(columns)) if columns else None
                c(inset == 2, f'{shot} has the target marker inset from the {label} edge', str(inset))
        green = lambda red, green, blue: (green > 100) & (red < 30) & (blue < 30)
        labels = count_px(r.shots['clear'], green, (0, 0, 115 / 960, 45 / 480))
        c(labels > 50, 'Range and Bearing are drawn at the left edge', str(labels))


@sequence
def dos_satellite_keeps_camera_insets(c):
    """The shaded target and rear camera are composited over the map at both render sizes."""
    from PIL import Image, ImageChops

    keys = [(0.25, 'f'), (0.55, 't'), (0.85, 't'), (1.9, 'f4'), (2.8, 'f7'), (3.5, 'f3')]
    for render in ('640x480', '320x200'):
        r = c.run('_' + render, secs=4, throttle=0, mission='TAUPSCN1', dos_look=True, nostart=True,
                  size='640x480', keys=keys, shots=[(3.1, 'cockpit'), (3.8, 'map')],
                  env={'MW2_RENDER': render})
        state = r.at(3.8)
        c((state.get('tgt'), state.get('tgtdisp'), state.get('vport'), state.get('satmap')) == (2, 2, 1, 1),
          render + ': shaded DropShip and rear view are active over the map')
        with Image.open(r.shots['cockpit']) as cockpit, Image.open(r.shots['map']) as satellite:
            for label, box in (('target', (22, 351, 121, 427)), ('rear', (520, 351, 618, 427))):
                difference = ImageChops.difference(cockpit.crop(box), satellite.crop(box))
                pixels = difference.width * difference.height
                match = sum(n for n, rgb in difference.getcolors(pixels) if rgb == (0, 0, 0))
                c(match >= pixels * 0.9, render + ': the map keeps the ' + label + ' picture',
                  f'{match}/{pixels} identical pixels')


@sequence
def dos_satellite_releases_to_end_camera(c):
    """Ejecting or self-destructing dismisses Satellite View and shows the end camera."""
    for action, camera, ejected in (('e', 4, 1), ('x', 1, 0)):
        r = c.run('_' + action, secs=13.5, throttle=0, dos_look=True,
                  keys=[(8.5, 'f3'), (10, 'ctrl+alt+' + action)])
        c(r.at(9.5).get('satmap') == 1, action + ': the satellite map starts open')
        end = r.at(11.7)
        c((end.get('satmap'), end.get('camode'), end.get('ejected'), end.get('dead')) == (0, camera, ejected, 1),
          action + ': the end camera takes over the view')


@sequence
def dos_satellite_scrolls_between_updates(c):
    """A moving Iron Piston map can redraw between DOS movement updates at 144 fps."""
    shots = [((frame + .2) / 144, str(frame)) for frame in range(732, 764)]
    run = c.run(secs=5.4, mission='BLONSCN1', dos_look=True, mech='timbrwlf/tbr00std',
                size='1280x960', throttle=1, nostart=True, dump='/0.00694', shots=shots,
                env={'MW2_TEST_FPS': '144', 'MW2_RENDER': '1280x960', 'MW2_RADARMODE': '2', 'MW2_SAT_ZOOM': '2',
                     'MW2_TEST_PASSIVE': '1', 'MW2_START': '15000,-25000', 'MW2_START_HEADING': '0'})
    frames = []
    for _, label in shots:
        w, h, pixels = ppm(run.shots[label])
        c((w, h) == (1280, 960), 'the map is rendered at the requested resolution')
        frames.append(b''.join(pixels[3 * (y * w + 150):3 * (y * w + 500)] for y in range(220, 725)))
    rendered_changes = sum(a != b for a, b in zip(frames, frames[1:]))
    updates = {s['now'] for s in run.states if shots[0][0] - .01 <= s['t'] <= shots[-1][0] + .01}
    c(len(updates) <= 8 and rendered_changes >= 13,
      'map terrain moves on more frames than the DOS simulation updates',
      f'{len(updates)} simulation positions, {rendered_changes} frame changes')

    import numpy as np
    from PIL import Image

    shots = [((frame + .2) / 144, str(frame)) for frame in range(728, 760)]
    run = c.run('_hull', secs=5.4, mission='BLONSCN1', dos_look=True, mech='timbrwlf/tbr00std',
                size='640x480', throttle=1, nostart=True, shots=shots,
                env={'MW2_TEST_FPS': '144', 'MW2_RADARMODE': '2', 'MW2_SAT_ZOOM': '2', 'SDL_AUDIODRIVER': 'none',
                     'MW2_TEST_PASSIVE': '1', 'MW2_START': '15000,-25000', 'MW2_START_HEADING': '0'})
    centres = []
    for _, label in shots:
        with Image.open(run.shots[label]) as image:
            r, g, b = np.moveaxis(np.asarray(image.crop((290, 210, 350, 270)), dtype=np.float32), -1, 0)
        hull = np.maximum(g - np.maximum(r, b), 0)
        rows, cols = np.indices(hull.shape)
        centres.append(((cols * hull).sum() / hull.sum(), (rows * hull).sum() / hull.sum()))
    steps = np.linalg.norm(np.diff(centres, axis=0), axis=1)
    c(np.max(steps) < 1.1, 'the moving player hull skips no full map pixels per display frame', str(steps.round(2)))


@sequence
def dos_satellite_filters_ground_edges_without_halos(c):
    """Pyre Light's live map filters the terrain and clear colour together."""
    from PIL import Image

    run = c.run('', secs=4.4, mission='YELLSCN1', dos_look=True, mech=None, size='1920x1080',
                shots=[(4.3, 'map')], throttle=0, nostart=True,
                env={'MW2_TEST_FPS': '144', 'MW2_RADARMODE': '2', 'MW2_SAT_ZOOM': '0', 'MW2_TEST_PASSIVE': '1',
                     'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    with Image.open(run.shots['map']) as image:
        edge = [image.getpixel((604, y)) for y in range(312, 321)]
    c(edge == [(125, 109, 73)] * len(edge), 'the filtered edge stays the same colour as the terrain on both sides',
      str(edge))


@sequence
def dos_satellite_native_hull_edges(c):
    """A zoomed live hull has native outlines on a widescreen display."""
    import numpy as np
    from PIL import Image

    run = c.run(secs=2.8, mission='YELLSCN1', dos_look=True, size='1920x1080', throttle=0,
                nostart=True, shots=[(2.7, 'map')],
                env={'MW2_TEST_FPS': '144', 'MW2_RADARMODE': '2', 'MW2_SAT_ZOOM': '4', 'MW2_TEST_PASSIVE': '1',
                     'MW2_START': '0,0', 'MW2_START_HEADING': '124.6', 'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    with Image.open(run.shots['map']) as image:
        pixels = np.asarray(image.crop((820, 385, 1110, 708)), dtype=np.int16)
    outline = pixels[(pixels[:, :, 1] > 64) & (pixels[:, :, 1] - pixels[:, :, 0] > 50)]
    solid = int(np.all(outline == (0, 211, 0), axis=1).sum())
    c(solid > 500 and solid >= len(outline) * 0.2, 'the hull outlines keep solid palette pixels with antialiasing',
      f'{solid} of {len(outline)} green pixels at the outline colour')


@sequence
def dos_satellite_native_vehicle_motion(c):
    """Even a 640 × 480 native window draws full vehicles between DOS updates."""
    import numpy as np
    from PIL import Image

    shots = [((frame + .2) / 144, str(frame)) for frame in range(180, 204)]
    run = c.run(secs=1.5, throttle=0, nostart=True, dos_look=True, mission='UMBESCN1',
                size='640x480', shots=shots,
                env={'MW2_TEST_FPS': 144, 'MW2_RADARMODE': 2, 'MW2_SAT_ZOOM': 3,
                     'MW2_TEST_AIM': '5,1500,0', 'MW2_TEST_STRAFE': '5,1000,0.4,1.5',
                     'SDL_AUDIODRIVER': 'none'})
    outlines = []
    for _, label in shots:
        with Image.open(run.shots[label]) as image:
            pixels = np.asarray(image.crop((195, 130, 476, 335)))
        red, green, blue = np.moveaxis(pixels, -1, 0)
        outlines.append((red >= 120) & (green < 24) & (blue < 24))
    changes = sum((a != b).any() for a, b in zip(outlines, outlines[1:]))
    c(min(mask.sum() for mask in outlines) > 600 and changes >= 17,
      'the gunship keeps the detailed outline and moves between updates',
      f'{outlines[-1].sum()} outline pixels, {changes} changed frames')


@sequence
def dos_satellite_native_plant_outline(c):
    """Pyre Light's 500 m plant has finer outlines with the same overhead LOD."""
    import numpy as np
    from PIL import Image

    r = c.run(secs=2.1, mission='YELLSCN1', mech='maddog/mdg00std', throttle=0,
              nostart=True, dos_look=True, size='1920x1080', shots=[(2.0, 'plant')],
              env={'MW2_TEST_FPS': 40, 'MW2_RADARMODE': 2, 'MW2_TEST_PASSIVE': 1,
                   'MW2_START': '328000,257500', 'MW2_START_HEADING': 213.3, 'MW2_CLAN': 0,
                   'SDL_AUDIODRIVER': 'none'})
    with Image.open(r.shots['plant']) as image:
        pixels = np.asarray(image.crop((891, 681, 904, 710)), dtype=np.int16)
        interior = image.getpixel((880, 700))
    red, green, blue = np.moveaxis(pixels, -1, 0)
    outline = (red > 145) & (red > green + 50) & (green < 65) & (blue < 65)
    counts = outline.sum(axis=1)
    c(interior == (0, 0, 0) and 1 <= np.median(counts) <= 3,
      'the processor keeps its solid overhead silhouette and a fine red edge',
      f'{interior} fill, median {np.median(counts)} red pixels across edge')


@sequence
def dos_satellite_radar_damage(c):
    """Radar damage can interrupt Satellite View independently of target display static."""
    from PIL import Image

    shots = [(2.5, 'target_damage')]
    shots += [(4.0 + i * 0.45, f'damage{i}') for i in range(30)]
    run = c.run(secs=18.1, mission='YELLSCN1', dos_look=True, mech='jenner/jnr00std',
                size='640x480', throttle=0, nostart=True, shots=shots,
                keys=[(0.5, 'f3'), (1.0, 'shift+x')],
                env={'MW2_TEST_DISPLAY': '1.5:13:3', 'MW2_TEST_PHIT': '3:2:11:4',
                     'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    damaged = run.at(4.0)
    c(damaged['gone'] & 2 and int(damaged['lvl'].split(',')[0]) > 0,
      "damage destroys the Jenner's left torso and hits the radar", str((damaged['gone'], damaged['lvl'])))
    with Image.open(run.shots['target_damage']) as image:
        normal = image.getpixel((48, 180))
    c(max(normal) > 40, 'target display damage leaves the radar picture full size', str(normal))
    widths = set()
    full_size = False
    first_shrink = None
    for time, name in shots[1:]:
        with Image.open(run.shots[name]) as image:
            row = [image.getpixel((x, 180)) for x in range(272)]
        full_size |= row[48] == normal
        if row[48] == (0, 0, 0):
            if first_shrink is None:
                first_shrink = time
            visible = next((x for x in range(48, len(row)) if row[x] == normal), -1)
            if visible > 48:
                widths.add(visible)
    c(first_shrink is not None and first_shrink <= 6.1 and full_size,
      'the radar can glitch within 546 ticks of a critical, then recover', str(first_shrink))
    c(len(widths) >= 3 and min(widths) >= 158,
      'the damaged map changes size and is at most half the viewport width', str(sorted(widths)))


@sequence
def dos_satellite_radar_damage_reentry(c):
    """Leaving Satellite View briefly does not restart the radar's undamaged interval."""
    from PIL import Image

    shots = [(5.35, 'before')]
    shots += [(5.75 + i * .04, f'damage{i}') for i in range(14)]
    r = c.run(secs=6.5, mission='YELLSCN1', dos_look=True, mech='jenner/jnr00std',
              size='640x480', throttle=0, nostart=True, shots=shots,
              keys=[(.5, 'f3'), (1.0, 'shift+x'), (5.4, 'f3'), (5.65, 'f3')],
              dump='5.35,5.55,6', env={'MW2_TEST_DISPLAY': '1.5:13:3',
                                       'MW2_TEST_PHIT': '3:2:11:4', 'MW2_CLAN': 0,
                                       'SDL_AUDIODRIVER': 'none'})
    c([state['satmap'] for state in r.states[:3]] == [1, 0, 1], 'F3 leaves and reopens the map')
    interiors = []
    for _, name in shots:
        with Image.open(r.shots[name]) as image:
            interiors.append(image.getpixel((48, 180)) == (0, 0, 0))
    c(interiors[0] and sum(interiors[1:]) >= 3,
      'the viewport still flickers when the damaged map is reopened', str(interiors))


@sequence
def dos_satellite_terrain_detail_and_dither(c):
    """The DOS overhead camera uses the authored low-detail hill and dithers its palette ramp."""
    from PIL import Image

    tick = 1498
    frames = ' '.join(map(str, range(168, tick + 15, 14)))
    cases = (
        ('JENNSCN1', 18, 150, 116, ((48, 36, 36), (52, 36, 36)),
         {(146, 29): (48, 36, 36), (95, 60): (44, 32, 32), (171, 123): (52, 36, 36)}),
        ('AMY_SCN1', 4, 154, 128, ((77, 60, 52), (77, 60, 56)),
         {(24, 29): (77, 60, 56), (97, 53): (73, 56, 52), (36, 148): (77, 60, 52)}),
    )
    for mission, x, y, width, colours, terrain_edges in cases:
        run = c.run('_' + mission, secs=8.4, throttle=0, twist=0, mission=mission, dos_look=True,
                    size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3')],
                    shots=[(tick / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
        with Image.open(run.shots['map']) as image:
            row = [image.getpixel((column, y)) for column in range(x, x + width)]
            observed_edges = {point: image.getpixel(point) for point in terrain_edges}
            c(observed_edges == terrain_edges, mission + ' draws shared terrain edges in the DOS painter order',
              str(observed_edges))
            compass_rows = (*range(30, 35), *range(39, 47), *range(49, 54))
            compass = [image.getpixel((320, row)) for row in compass_rows]
            corner = image.getpixel((324, 227))
            expected_corner = (32, 48, 65) if mission == 'JENNSCN1' else (48, 65, 85)
            c(corner == expected_corner, mission + ' draws the overlapping wall in DOS depth order', str(corner))
            origin = image.getpixel((320, 240))
            expected_origin = (121, 97, 0) if mission == 'JENNSCN1' else (138, 117, 0)
            c(origin == expected_origin, mission + ' draws the cone at its shared endpoint', str(origin))
            if mission == 'JENNSCN1':
                boundary = [image.getpixel((100, row)) for row in (241, 242)]
                c(boundary == [(4, 4, 8), (32, 48, 65)],
                  'the Wolf Trial apron meets the wall on the original scanline', str(boundary))
        green = (0, 211, 0) if mission == 'JENNSCN1' else (0, 219, 0)
        c(all(colour == green for colour in compass),
          mission + ' draws the compass lettering over the map cone')
        expected = list(colours) * (width // 2)
        c(row == expected, mission + ' matches the DOS hill shade and alternating pixel phase',
          '%d/%d pixels' % (sum(a == b for a, b in zip(row, expected)), width))

    zoom = c.run('_zoom', secs=8.4, throttle=0, twist=0, mission='JENNSCN1', dos_look=True,
                 size='640x480', mech='maddog/mdg00std', keys=[(1393 / 182, 'f3'), (1435 / 182, 'x')],
                 shots=[(tick / 182, 'map')], env={'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
    with Image.open(zoom.shots['map']) as image:
        points = ((350, 250), (344, 234), (318, 229), (314, 233))
        corner = [image.getpixel(point) for point in points]
    c(corner == [(12, 20, 28), (4, 4, 8), (12, 16, 20), (16, 28, 36)],
      'the 500 m map shows the original Wolf Trial wall faces and seam', str(corner))


@sequence
def structure_target_wireframe_blue(c):
    """Silver Staff's Chemical Plant is one blue wireframe, including its attachments."""
    from PIL import Image
    import numpy as np
    r = c.run(secs=4, mission='SILVSCN1', nostart=True, dos_look=True, size='1024x768', shots=[(3.8, 'wire')],
              env={'MW2_TEST_THING': '2:40', 'MW2_START': '3050,-9500', 'MW2_START_HEADING': '0'})
    with Image.open(r.shots['wire']) as img:
        interior = np.asarray(img.crop((42, 568, 186, 677)))
    c(r.last['thing'] == 40 and (interior[:, :, 2] > 100).sum() > 500, 'the plant is rendered in blue')
    c(not (interior[:, :, 0] > interior[:, :, 2]).any(), 'the wireframe interior has no red faces')


@sequence
def zoomed_turn_taps(c):
    """user (2026-10-13): turning left / right while zoomed sometimes did not respond. The key ramp (0x10039ee0) steps
    on every frame a key is seen held - the first too - and zeroes a _delta control's value on the first frame none is;
    the port's ramp ran on a free-running 30 fps clock, so a press waited up to 1/30 s for its first step (a short tap
    between two ticks: no turn at all) and the turn ran on up to 1/30 s after the release - at 144 fps the same 0.05 s tap
    turned anywhere from 0 to ~1.2 degrees. Now the steps start on the press: zoomed x4, every 0.05 s tap turns the
    same (2 steps at 144 fps: 0.071 x 5 + 0.213 x 2 frames of 90 deg/s / 144 = 0.49 degrees; 60 fps: 0.071 x 2 + 0.213 x 1
    frame / 60 = 0.53) and the turn stops with the key"""
    for fps in (144, 60):
        taps = [(11.0 + 0.7 * i + 0.013 * i, 11.05 + 0.7 * i + 0.013 * i, 'left' if i % 2 else 'right') for i in range(8)]
        hold = [(9.2, 10.7, 'z')] + taps
        r = c.run('_%d' % fps, secs=17, env={'MW2_TEST_FPS': fps}, hold=hold, dump='/0.05')
        c(r.at(10.8)['zoom'] > 3.9, '%d fps: zoomed x4' % fps, 'zoom %.2f' % r.at(10.8)['zoom'])
        d = []
        for t0, t1, k in taps:
            a, b = r.before(t0 - 0.01)['heading'], r.at(t1 + 0.3)['heading']
            dd = b - a
            d.append(round(dd, 2))
        mag = [abs(x) for x in d]
        c(min(mag) > 0.3, '%d fps: every 0.05 s tap turns' % fps, str(d))
        c(max(mag) - min(mag) < 0.15, '%d fps: the same turn for every tap (the steps start on the press)' % fps, str(d))
        c(all((x > 0) == (i % 2 == 0) for i, x in enumerate(d)), '%d fps: right taps right, left taps left' % fps, str(d))
        # the turn stops with the key: one dump interval after the release no more change
        t0, t1, k = taps[3]
        h1, h2 = r.at(t1 + 0.05)['heading'], r.at(t1 + 0.3)['heading']
        c(abs(h2 - h1) < 0.02, '%d fps: no turn after the release' % fps, '%.2f -> %.2f' % (h1, h2))
        c.note('%d fps taps: %s' % (fps, d))


@sequence
def pump_tank_destroyed_stays_gone(c):
    """user (2026-10-13, ORANSCN1 = Wolf mission 2, Nova, image enhancement at nav Alpha): "building on second mission
    isn't fully destroyable". ORANARE1's pump-station tanks S_BPUMPE (structures 12 and 14, 100 hit points, destroyed
    variant SA1PUMPE + debris child SCCPUMPE) hang on the station base S_BPUMPB (OBJ parent 1). The swap (0x10025180)
    flags the intact entry 0x200 | 0x800 and 0x10025310 (DOS 0x362d0) creates again only hidden entries WITHOUT 0x200
    under a shown parent - the port showed every hidden child of a shown parent again, so a destroyed tank stayed drawn
    and solid but could no longer be targeted. Now: 12 destroyed -> its tank gone, the other still standing and targeted by
    q; 14 destroyed -> both gone, the base and SA1PUMPE pieces left. Placement (BLKX yaw 16.16, 0x10024e90, turned about
    the BLK centre, 0x10024ba0): ORANMA02's oranare1 at 359 degrees puts tank 12 at ~(897.9, 113.6) m - the port read
    359 x 65536 as degrees (~ -16) and had the station ~45 m off. DOSBox ORANSCN1 (start nav patched to 962,79 m, 297
    degrees, Mad Dog, image enhancement): the station's size and bearing match (docs/reference/pump_tank_dos_vs_port.png);
    one volley destroys the front tank and it is gone, the other stands until hit, then only the base is left"""
    env = {'MW2_START': '93000,10500', 'MW2_START_HEADING': 281.4, 'MW2_TEST_BLD_LIST': '1', 'MW2_BLD_TRACE': '1',
           'MW2_TEST_BLD_KILL': '9:12,12:14'}
    r = c.run(secs=13, mission='ORANSCN1', mech='nova/nva00std', env=env, keys=[(10.2, 'q'), (10.5, 'q')], dump='/0.5')
    m = re.search(r'^BLD 12 hp=100 type=6 x=(-?\d+) z=(-?\d+) PumpStation', r.out, re.M)
    c(m is not None and abs(int(m.group(1)) - 89790) < 300 and abs(int(m.group(2)) - 11380) < 300,
      'tank 12 placed by the 359-degree block (DOSBox view)', m.group(0) if m else 'no BLD line')
    sh = dict((int(a), b.split()) for a, b in re.findall(r'^bld shown ORANARE1 after (\d+): (.*)$', r.out, re.M))
    a12, a14 = sh.get(12, []), sh.get(14, [])
    c(a12 and 'S_BPUMPE/9' not in a12 and 'SA1PUMPE/8' in a12, 'tank 12 destroyed: its intact model gone, SA1PUMPE shown', ' '.join(a12))
    c('S_BPUMPE/13' in a12 and 'S_BPUMPB/1' in a12, 'tank 14 and the base still standing', ' '.join(a12))
    c(r.at(11.0)['thing'] == 14, 'q targets the remaining tank (structure 14)', 'thing %d' % r.at(11.0)['thing'])
    c(a14 and not any(x.startswith('S_BPUMPE/') for x in a14) and 'SA1PUMPE/12' in a14 and 'S_BPUMPB/1' in a14,
      'tank 14 destroyed: no tank left standing, the base remains', ' '.join(a14))
    c(r.at(12.5)['thing'] == -1 and r.at(12.5)['bld_destroyed'] == 2, 'the target dropped, two structures destroyed',
      'thing %d destroyed %d' % (r.at(12.5)['thing'], r.at(12.5)['bld_destroyed']))


@sequence
def blkx_block_yaw(c):
    """a world block's BLKX turn is 16.16 degrees (engine 0x10024e90: x DAT_10247678 = 1/65536) about the centre of the
    included record's BLK box, then its offset (0x10024ba0: T(-c), R, T(t), T(c)). The port read the raw value as
    degrees: -90 / +-45 / 270 came out as whole turns (no turn) and 359 as ~ -16. BROWSCN1's broware1 (-90): the
    Comm. Unit S_BFDHQA lies 68 m west of where the unturned block put it - DOSBox from (2580, 680) m at 285 degrees
    sees it long side on, as the port now does (docs/reference/blkx_rotation_brow_dos_vs_port.png)"""
    r = c.run(secs=2, mission='BROWSCN1', env={'MW2_TEST_BLD_LIST': '1'}, dump='/1')
    m = re.search(r'^BLD 0 hp=25 type=2 x=(-?\d+) z=(-?\d+) Comm\. Unit', r.out, re.M)
    c(m is not None and abs(int(m.group(1)) - 245300) < 300 and abs(int(m.group(2)) - 70770) < 300,
      'the Comm. Unit placed by the turned block', m.group(0) if m else 'no BLD line')

@sequence
def cockpit_sound_rules(c):
    """the engine's sound levels and positional rules. Positional sounds (0x10032bf0 -> 0x10032ad0): level 100 - 100
    (d / 500 m)^2, halved when the caller passes the cockpit-view flag (DAT_1024e678 - every caller: footsteps, gait,
    KICKCHNK, NONPSTRT, landing, AI weapons 0x10043b84, effects 0x10045d00 unless flag 0x4000; MECTURX2 the other way),
    and started distance x 0x1024a984 (1 / 182.15 ticks per cm: 331 m/s) late (0x100328e0: start time +0x3a8; DOS 0x40bc0
    x 0x168 / 65536). Standing before YELL's chem-plant pipe (~41 m) and shooting it: the impacts' sounds start
    ~0.125 s late, at 0.40 in the cockpit, 0.80 in the chase view. Non-positional engine sounds at volume 0x64 (0x10032b60) play at SFX_V64
    (0.80, the level of a positional sound at 0 m - DOSBox SB16 per channel: both 101/128):
    IREDMODE (l, 0x10007aa0); the satellite map (F3) beeps MECOMBEP 0xe8 both ways (descriptor 0x1024a6d0 +0xc / +0x10,
    0x10003521 / 0x100035c0)"""
    settings = full_effects_cfg()
    snd = lambda r: [(float(t), int(i), float(v), float(d) if d else 0.0) for t, i, v, d in
                     re.findall(r'SFXLOG (-?[\d.]+) snd (\d+) vol ([\d.]+)(?: delay ([\d.]+))?', r.out)]
    keys = [(UP - 0.3, 'q'), (UP, 'q'), (UP + 0.3, 'backslash'), (UP + 0.6, 'l'), (UP + 1.0, 'f3'), (UP + 1.5, 'f3')]
    r = c.run(secs=UP + 6, env={'MW2_START': '315212,244208', 'MW2_START_HEADING': 0, 'MW2_SFX_LOG': '1'}, keys=keys,
              hold=pulses(UP + 2, UP + 5, 'space', 1.0, 0.1),
              files=settings)
    s = snd(r)
    pos = [x for x in s if x[3] > 0 and UP + 1.9 < x[0] < UP + 2.4 and x[1] != 259]   # the first volley's (not footsteps NONFOOT)
    c(pos and all(0.10 < x[3] < 0.16 for x in pos), 'the impacts ~41 m off start ~0.125 s late', str(pos[:4]))
    c(pos and all(x[2] < 0.42 for x in pos), 'halved in the cockpit (0.40)', str(sorted(set(x[2] for x in pos))))
    c([x[2] for x in s if x[1] == 0xb2] == [0.80], 'IREDMODE at SFX_V64', str([x for x in s if x[1] == 0xb2]))
    c([x[2] for x in s if x[1] == 0xe8] == [0.80, 0.80], 'the satellite map beeps MECOMBEP on and off', str([x for x in s if x[1] == 0xe8]))
    ext = {'MW2_START': '315212,244208', 'MW2_START_HEADING': 0, 'MW2_SFX_LOG': '1',   # the chase view (MW2_AUTOPILOT cockpit 0)
           'MW2_AUTOPILOT': '%g,-9,-999,0,%s,0,0' % (UP + 6, os.path.join(OUT, c.name + '_ext', 'final.ppm'))}
    r = c.run('_ext', secs=UP + 6, env=ext, keys=keys[:2], hold=pulses(UP + 2, UP + 5, 'space', 1.0, 0.1), files=settings)
    pos = [x for x in snd(r) if x[3] > 0 and UP + 1.9 < x[0] < UP + 2.4 and x[1] != 259]
    c(pos and all(x[2] > 0.75 for x in pos), 'in the chase view not halved (0.80)', str(sorted(set(x[2] for x in pos))))

def userstar_with_mate(skel='timbrwlf', loadout='tbr00std'):
    """USERSTAR.BWD for a star of two: the player's GPS and a copy for an AI starmate (+13 leader 0, +14 2 = AI, as
    lance.c / the shell's FUN_0001d310 write it)"""
    d = bytearray(open(os.path.join(GTEST, 'USERSTAR.BWD'), 'rb').read())
    g = d.find(b'GPS\0')
    n = struct.unpack_from('<I', d, g + 4)[0]
    for off, nm in ((g + 36, skel), (g + 45, loadout)):
        b = nm.lower().encode()[:8]
        d[off:off + 9] = b + b'\0' * (9 - len(b))
    mate = bytearray(d[g:g + n])
    mate[13] = 0
    mate[14] = 2
    out = d[:g + n] + mate + d[g + n:]
    struct.pack_into('<I', out, 4, len(out))
    return bytes(out)


@sequence
def golden_spade_starmate_hits_low_turret(c):
    star = bytearray(userstar_with_mate('maddog', 'mdg00std'))
    mate = star.index(b'GPS\0', star.index(b'GPS\0') + 4)
    struct.pack_into('<H', star, mate + 10, 29)  # MADDOG in the DOS archive
    r = c.run(secs=18, mission='GOLDSCN1', dos_look=True, nostart=True, files={'USERSTAR.BWD': star},
              keys=[(10, 'e'), (10.5, 'ctrl+f2'), (11, '1')],
              env={'MW2_START': '1932,-59000,200', 'MW2_START_HEADING': 0, 'MW2_AI_AIM_TRACE': 1,
                   'MW2_DEBUG_INVULN': 1})
    c(r.msg_time('Point 2 attacking your target') is not None, 'the starmate accepts Attack My Target')
    c(re.search(r'aiaim .* actor 0 .* pitch -[0-9]', r.out) is not None and 'hits Turret (GOLDENT1)' in r.out,
      'the starmate pitches down and lands a shot on the turret')


@sequence
def starmate_attacks_structure(c):
    """Attack My Target from the Command Computer lets Point 2 fire at the selected roadblock."""
    for dos in (False, True):
        star = bytearray(userstar_with_mate('maddog', 'mdg00std'))
        if dos:
            mate = star.index(b'GPS\0', star.index(b'GPS\0') + 4)
            struct.pack_into('<H', star, mate + 10, 29)  # MADDOG in the DOS archive
        # Point 2 approaches from over 500 m out in the DOS replay.
        end = 22 if dos else 15
        r = c.run('_dos' if dos else '_enhanced', secs=end, mission='GOLDSCN1', dos_look=dos, nostart=True,
                  throttle=0, twist=0, files={'USERSTAR.BWD': star}, keys=[(9.25, 'b'), (9.5, '2'), (10, '1')],
                  env={'MW2_START': '585,-59500,200', 'MW2_START_HEADING': 0, 'MW2_TEST_THING': '9:107',
                       'MW2_TEST_BLD_KILL': f'{end - 0.5}:107', 'MW2_DAMAGE_LOG': 1, 'MW2_DEBUG_INVULN': 1})
        c(r.msg_time('Point 2 attacking your target') is not None, 'Point 2 acknowledges the structure order')
        c(r.at(10.25).get('cc') == 0, 'issuing the order returns to the Command Computer root')
        c('damage structure Blocking-Spike by USERSTAR' in r.out, 'Point 2 lands a shot on the roadblock')
        c(r.msg_time('Point 2 reports target destroyed') is not None, 'Point 2 recognizes that its structure target is gone')


@sequence
def dos_enemy_wake_alert_waits_behind_mission_speech(c):
    """DOS queues a wake alert behind the Pyre Light opening transmission."""
    frames = ' '.join(map(str, range(168, 4300, 14)))
    r = c.run(secs=23, mission='YELLSCN1', dos_look=True, throttle=0, twist=0,
              env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_APOWER': '10:0:0,12:0:1',
                   'MW2_TEST_PASSIVE': '1', 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    notices = re.findall(r'^MSGV now=(\d+) voice=74 Enemy power-up detected', r.out, re.M)
    speech = re.findall(r'^SFXLOG ([\d.]+) snd 74 .* voice$', r.out, re.M)
    c(len(notices) == 1 and 11900 <= int(notices[0]) <= 12300, 'the alert is posted when the enemy wakes', str(notices))
    c(speech == ['17.077'], 'the alert reserves the channel when the opening transmission clears', str(speech))


@sequence
def unit_state_messages(c):
    """Deaths are announced once, and an enemy wake is announced when its radar contact appears."""
    r = c.run(secs=22, env={'MW2_TEST_APOWER': '10:0:0,12:0:1', 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    m = re.search(r'MSGV now=(\d+) voice=74 Enemy power-up detected', r.out)
    c(m is not None and 11900 <= int(m.group(1)) <= 12100,
      '"Enemy power-up detected" (74) at the beginning of startup', m.group(0) if m else 'none')
    c(len(re.findall(r'voice=74 ', r.out)) == 1, 'said once')
    audio = re.search(r'SFXLOG (\d+\.\d+) snd 74 .* voice', r.out)
    c(audio is not None and 11.9 <= float(audio[1]) <= 12.1, 'the alert plays immediately over the radio queue')
    r = c.run('_mate', secs=14, files={'USERSTAR.BWD': userstar_with_mate()}, env={'MW2_DEBUG_SPAWN': '1'})
    sp = [l for l in r.out.splitlines() if l.startswith('spawn ')]
    mate = next((i for i, l in enumerate(sp) if l.split()[1].upper() == 'USERSTAR'), None)
    if not c(mate is not None, 'the starmate spawned', str(sp[:6])):
        return
    r = c.run('_mate2', secs=14, files={'USERSTAR.BWD': userstar_with_mate()}, env={'MW2_TEST_AHIT': '11:%d:3:9:400' % mate})
    m = re.search(r'MSGV now=(\d+) voice=264 Point 2 destroyed', r.out)
    c(m is not None and 11000 <= int(m.group(1)) <= 11500, '"Point 2 destroyed" (264 + 0x23) when the starmate dies',
      m.group(0) if m else str([l for l in r.out.splitlines() if 'MSGV' in l][:5]))




def titanium_viewer_shot(name, tdir, record, mission, yaw, heading, extra=None):
    """the single-mech viewer (glview RECORD MISSION) with TEXTURES TITANIUM, a still pose, the camera's orbit yaw and the
    mech's heading (TEST ONLY MW2_TEST_VIEWER), one picture after 1 s; returns (log, picture path)"""
    out = os.path.join(OUT, name, 'view.ppm')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    if os.path.exists(out):
        os.remove(out)
    e = dict(os.environ)
    e.update({'MW2_CONFIG': titanium_cfg(name, tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEXTURES': 'titanium',
              'MW2_INSTALL_DIR': GTEST, **HEADLESS, 'MW2_SIZE': '640x480',
              'MW2_EDITION': 'enhanced', 'MW2_NO_STARTUP': '1', 'MW2_TEST_VIEWER': '%g,10,%g' % (yaw, heading),
              'MW2_AUTOPILOT': '1,0,0,0,%s,0' % out})
    if extra:
        e.update(extra)
    cmd = [GLVIEW, os.path.join(GAME, '3d', 'models.prj'), os.path.join(GAME, '3d', 'textures.prj'), 'ati', record, mission]
    try:
        p = subprocess.run(cmd, env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
        log = p.stdout.decode('latin-1')
    except subprocess.TimeoutExpired as x:
        log = (x.stdout or b'').decode('latin-1') + '\n[TIMEOUT]'
    with open(os.path.join(OUT, name, 'log.txt'), 'w') as f:
        f.write(log)
    return log, out


@sequence
def titanium_model_frame_light(c):
    """the Titanium lights fall on its models' own-frame normals (mercsw 0x1002ecaa reads the vertex +0x40 normal made at
    load, 0x10003df0, which the transform 0x10004934 never turns): a mech lit the same whichever way it faces - the
    single-mech viewer's Titanium Timber Wolf (the record's Titanium model, as the Titanium engine has no other) under
    TNW1's side lights at heading 0 and -90 with the camera turned alike: the torso the same (normals turned as the 3D
    editions do, TEST ONLY MW2_TEST_TI_WORLDN: different) (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    box = (0.40, 0.28, 0.60, 0.40)   # the torso, in front of the background at both turns
    la, a = titanium_viewer_shot('titanium_model_frame_light_0', tdir, 'TIMBRWLF', 'TNW1', 0, 0)
    lb, b = titanium_viewer_shot('titanium_model_frame_light_90', tdir, 'TIMBRWLF', 'TNW1', 90, -90)
    c('titanium: viewer TIMBRWLF as its Titanium model' in la, 'the viewer shows the Titanium model', la[-300:])
    _, wa = titanium_viewer_shot('titanium_model_frame_light_w0', tdir, 'TIMBRWLF', 'TNW1', 0, 0, {'MW2_TEST_TI_WORLDN': '1'})
    _, wb = titanium_viewer_shot('titanium_model_frame_light_w90', tdir, 'TIMBRWLF', 'TNW1', 90, -90, {'MW2_TEST_TI_WORLDN': '1'})
    d, dw = mean_diff(a, b, box=box), mean_diff(wa, wb, box=box)
    c(0 <= d < 3, 'the torso lit the same at both headings (own-frame normals)', 'mean diff %.2f' % d)
    c(dw > 10, 'turned normals would light it differently (the check sees it)', 'mean diff %.2f' % dw)
    m = re.search(r'titanium: shade (\w+) amb (-?\d+) light (\d) dir (\d) vec (-?\d+) (-?\d+) (-?\d+) gi (\d+)', la)
    c(m is not None and m.groups() == ('LITE', '20', '1', '1', '100000', '20000', '0', '60'),
      'TNW1: the type 1 palette shade from its LITE (amb 20, directional 100000 20000 0) and globalintensity 60', m.group(0) if m else 'no line')
    c.note('torso mean diff %.2f (turned normals %.2f)' % (d, dw))


@sequence
def titanium_kinds_debris_lights(c):
    """TEXTURES TITANIUM, its colour kinds as mercsw 0x10053280 draws them: kind 2 has no case there (not drawn) - CYAN's
    tower at (-940, 1726) m is Titanium kind 2 lattice (SAATFBSI / SCFTFBSI 0x24c6) and leaves the sky open where the
    original's girders stand; a blown-off mech part flies as the Titanium mech's own piece; the first projectile of a
    volley carries a light (0x1006cd8b: an LRM's, its pool model starting with a kind 4 polygon, the palette colour / 128)
    (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    env = {'MW2_CONFIG': titanium_cfg('titanium_kinds', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEXTURES': 'titanium',
           'MW2_START': '-93970,169600', 'MW2_START_HEADING': '0'}
    r = c.run(secs=2, throttle=0, nostart=True, mission='CYANSCN1', shots=[(1.5, 'tower')], env=env)
    env_o = dict(env)
    env_o['MW2_TEXTURES'] = 'original'
    o = c.run('_orig', secs=2, throttle=0, nostart=True, mission='CYANSCN1', shots=[(1.5, 'tower')], env=env_o)
    box = (0.30, 0.08, 0.70, 0.30)   # above the horizon, through the cockpit's top window
    bright = lambda R, G, B: (R.astype(int) + G + B) > 300
    nt, no = count_px(r.shots.get('tower'), bright, box), count_px(o.shots.get('tower'), bright, box)
    c(nt > 2 * no + 500, 'the kind 2 lattice not drawn: open sky where the original has girders', 'bright sky pixels %d (original %d)' % (nt, no))
    d = c.run('_debris', secs=6, nostart=True, mission='YELLSCN1',
              env={'MW2_CONFIG': titanium_cfg('titanium_kinds_debris', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'),
                   'MW2_TEXTURES': 'titanium', 'MW2_KILL_ACTOR': '0', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_AHIT': '4:0:3:11:40'})
    m = re.search(r'titanium: blown-off piece (\S+) as (\S+)', d.out)
    c(m is not None, 'a blown-off part drawn as the Titanium piece', m.group(0) if m else d.out[-300:])
    keys, hold = [(2.5, 'backslash')], [(2.8, 3.0, 'space')]
    l = c.run('_lrm', secs=4, throttle=0, nostart=True, mission='CYANSCN1', keys=keys, hold=hold,
              env=titanium_chase_env('titanium_kinds_lrm', tdir, 4))
    m = re.search(r'titanium: projectile light weapon (\d+) colour ([\d.]+) ([\d.]+) ([\d.]+)', l.out)
    c(m is not None, 'a projectile light (the volley\'s first missile)', l.out[-300:])
    c(m is not None and max(float(x) for x in m.groups()[1:]) > 0.25, 'its colour from the pool model\'s palette entry (not the 0.2 grey)',
      m.group(0) if m else '')
    c.note('%s; %s' % (m.group(0) if m else '-', 'sky pixels %d / %d' % (nt, no)))
@sequence
def palette_slots_3d(c):
    """the 3D editions' palette (0x1002ad50 / 0x1002acf0 / 0x1002ac00 -> 0x1002ac40): nothing fades on screen (the Glide
    driver's set-palette entry is empty); the HUD's table and the flat colours are reloaded from a PALG slot only when a
    fade that does not return ends. The time of day is evaluated once (0x100079d0 needs DAT_1024a980 = -1): YELLSCN1 from
    1740 s (dawn, slot 4 YELL_DU) stays dawn past 1750 s (day); light amplification at 20 s: slot 0xc (INFRARED) 0xb5
    ticks later; off at 22.5 s: the time of day re-evaluated (0x10007a50 resets DAT_1024a980) - day, slot 0, 0xb5 ticks
    later. HUD colour 13: YELL_DU (0,35,0) 008e00, INFRARED / YELL_DA (0,39,0) 009e00"""
    r = c.run(secs=24.5, keys=[(20, 'l'), (22.5, 'l')], env={'MW2_TEST_TOD_START': '1740'}, dump='/0.25')
    sl = lambda t: r.at(t).get('hudslot')
    c(sl(5) == 4 and r.at(5).get('hudc13') == 0x008e00, 'start: dawn (slot 4, YELL_DU)', 'slot %s c13 %06x' % (sl(5), r.at(5).get('hudc13', 0)))
    c(sl(19.5) == 4, 'the time of day does not run (1740 + 19 s is day)', 'slot %s' % sl(19.5))
    c(sl(20.75) == 4 and sl(21.25) == 12, 'light amplification: the HUD in slot 0xc after 0xb5 ticks', 'slot %s / %s' % (sl(20.75), sl(21.25)))
    c(sl(23.25) == 12 and sl(23.75) == 0 and r.at(23.75).get('hudc13') == 0x009e00,
      'off: back after 0xb5 ticks, to the time of day then (day, slot 0)', 'slot %s / %s c13 %06x' % (sl(23.25), sl(23.75), r.at(23.75).get('hudc13', 0)))


@sequence
def tod_hud_palette_dos(c):
    """the DOS edition draws the HUD in the VGA palette, so its colours follow the time-of-day fades (0x14f80 ->
    0x3eae0): YELLSCN1 from 1740 s - dawn (YELL_DU, colour 13 (0,35,0)); at the 10 s evaluation 1750 s is day: slot 0
    (YELL_DA, (0,39,0)) over 2730 ticks"""
    r = c.run(secs=29, env={'MW2_TEST_TOD_START': '1740'}, dump='/1', dos_look=True)
    a, b = r.at(8).get('hudc13'), r.at(28).get('hudc13')
    c(a == 0x008e00 and b == 0x009e00, 'the HUD follows the palette: dawn -> day', 'c13 %06x -> %06x' % (a or 0, b or 0))


@sequence
def dos_startup_vga_palette(c):
    """The Umber Wall startup uses the recorded DOS VGA palette steps."""
    from PIL import Image

    samples = [(196, (0, 0, 0)), (210, (4, 0, 0)), (280, (32, 8, 4)),
               (350, (60, 20, 12)), (560, (150, 48, 32))]
    # Capture starts from the clock before the current simulation update.
    shots = [((tick - 21) / 182, str(tick)) for tick, _ in samples]
    frames = ' '.join(map(str, range(168, 603, 14)))
    run = c.run('', secs=3.3, throttle=0, mission='UMBESCN1', dos_look=True, size='640x480',
                shots=shots, dump=','.join(str(t) for t, _ in shots), env={'MW2_TEST_FRAME_TICKS': frames})
    for index, (tick, expected) in enumerate(samples):
        state = run.tag(f'at{index}') or {}
        c(state.get('now', -1) * 182 // 1000 == tick, f'cockpit captured at DOS tick {tick}')
        with Image.open(run.shots[str(tick)]) as image:
            colour = image.getpixel((500, 245))
        c(colour == expected, f'ground palette at DOS tick {tick}', str(colour))


@sequence
def dos_umber_wall_dawn_fade(c):
    """DOS starts the ten-second palette schedule after two updates and rechecks dawn after amplification."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 2535, 14)))
    cases = (
        ('_dawn', [(12.4, 'f3')], [(2338, (150, 48, 32)), (2464, (150, 48, 32)), (2506, (146, 48, 32))]),
        ('_amplification', [(1505 / 182, 'f3'), (1701 / 182, 'l'), (2093 / 182, 'l')],
         [(1806, (97, 73, 36)), (2002, (48, 97, 40)), (2170, (69, 81, 40)),
          (2254, (105, 56, 32)), (2338, (125, 40, 28))]),
    )
    for name, keys, samples in cases:
        # The capture trigger reads the harness clock before the current update
        # is added. Use the midpoint before the preceding recorded frame.
        shots = [((tick - 21) / 182, str(tick)) for tick, _ in samples]
        run = c.run(name, secs=14, throttle=0, mission='UMBESCN1', dos_look=True, size='640x480',
                    keys=keys, shots=shots, dump=','.join(str(t) for t, _ in shots),
                    env={'MW2_TEST_FRAME_TICKS': frames})
        for index, (tick, expected) in enumerate(samples):
            state = run.tag(f'at{index}') or {}
            c(state.get('now', -1) * 182 // 1000 == tick and state.get('satmap') == 1,
              f'Satellite View is active at DOS tick {tick}')
            with Image.open(run.shots[str(tick)]) as image:
                colour = image.getpixel((500, 245))
            c(colour == expected, f'ground palette at DOS tick {tick}', str(colour))


@sequence
def red_flash_hud(c):
    """the damage flash (0x1002ad50(0x11, ..)): the DOS edition fades its whole palette - the HUD reddens; the 3D editions'
    HUD table is untouched by a fade (only the textured polygons take the (255, 8, 8) vertex colour) - the HUD keeps its
    green"""
    env = {'MW2_TEST_PARMOR': '3:0.25', 'MW2_TEST_PHIT': '4:3:4:40'}
    for dos in (False, True):
        r = c.run('_dos' if dos else '_3d', secs=4.3, env=env, nostart=True, shots=[(3.9, 'pre'), (4.17, 'in')], dos_look=dos)
        g0, g1 = hud_green(r.shots['pre']), hud_green(r.shots['in'])
        if dos:
            c(g1 < g0 * 0.5, 'DOS: the HUD fades toward red', 'green px %d -> %d' % (g0, g1))
        else:
            # (0.8: the weapon list itself loses ~500 green px between the two frames - recycling / hit states, not a
            # fade - and the nav arrows are red now (DOSBox), 34 px less green: 0.8515 -> 0.85 had sat on the old 0.85)
            c(g0 > 300 and g1 > g0 * 0.8, '3D: the HUD keeps its colours', 'green px %d -> %d' % (g0, g1))


@sequence
def dos_death_vga_palette(c):
    """The Pyre Light death flash uses the DOS palette and preserves the gray ramp."""
    from PIL import Image

    cases = (
        ('_steady', list(range(168, 2059, 14)),
         [(1820, (125, 109, 73)), (1834, (134, 101, 69)), (1946, (215, 36, 24)),
          (2002, (255, 0, 0)), (2016, (125, 109, 73))]),
        ('_variable', [*range(168, 1920, 14), *range(1924, 1992, 6)],
         [(1954, (255, 0, 0)), (1960, (190, 52, 36)), (1966, (125, 109, 73))]),
    )
    for name, frames, samples in cases:
        # The screenshot trigger reads the clock before the current update.
        previous = {tick: (a + b) / 364 for a, b, tick in zip(frames, frames[1:], frames[2:])}
        shots = [(previous[tick], str(tick)) for tick, _ in samples]
        run = c.run(name, secs=(frames[-1] - 2) / 182, throttle=0, mission='YELLSCN1', dos_look=True, size='640x480',
                    keys=[(1561 / 182, 'f3'), (1813 / 182, 'ctrl+alt+x')],
                    shots=shots, dump=','.join(str(t) for t, _ in shots),
                    env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, frames)), 'SDL_AUDIODRIVER': 'none'})
        for index, (tick, expected) in enumerate(samples):
            state = run.tag(f'at{index}') or {}
            c(state.get('now', -1) * 182 // 1000 == tick and state.get('dead') == int(tick >= 1834),
              f'death camera replay at DOS tick {tick}')
            with Image.open(run.shots[str(tick)]) as image:
                ground, message = image.getpixel((510, 260)), image.getpixel((35, 20))
                if expected == (255, 0, 0):
                    colours = image.getcolors(image.width * image.height)
                    off_palette = sum(count for count, (r, g, b) in colours
                                      if not (r == g == b or (r, g, b) == (255, 0, 0)))
                    c(off_palette == 0, 'the explosion keeps the original palette colours at peak red', str(off_palette))
            c(ground == expected, f'ground palette at DOS tick {tick}', str(ground))
            c(message == (101, 101, 101), f'gray message bar at DOS tick {tick}', str(message))


@sequence
def death_card_world_fixed(c):
    """the death explosion's card DEATH0 (colour 0xbfb9: 0x10026e80 draws 0xb000 as a 3D polygon through 0x1002c880, not
    the 0x3000 billboard) is spawned unrotated (0x10045c30) and has one polygon, drawn from its front only (0x1002b9b0):
    a world-fixed card in the x / y plane seen from +z - spawned 30 m ahead with the torso turned 85 degrees either way
    from heading 158, one side shows it, the other does not"""
    fire = lambda r_, g, b: (r_ > 235) & (g > 200) & (b < 215) & (r_ - b > 40)   # the card's white-hot yellow
    n = {}
    for tw in (85, -85):
        r = c.run('_%d' % (tw + 100), secs=2.65, twist=tw, nostart=True, env={'MW2_FX_TEST': '0d:2.5'}, shots=[(2.6, 's')])
        n[tw] = count_px(r.shots['s'], fire, (0.38, 0.1, 0.62, 0.45))
    c(n[85] > 200 and n[-85] < 20, 'seen from one side only', 'fire px %d / %d' % (n[85], n[-85]))


@sequence
def mech_arm_damage_shading(c):
    """An arm darkens with successive damage levels in the DOS and Enhanced chase views."""
    import numpy as np
    from PIL import Image
    for look in ('dos', 'enhanced'):
        frames = []
        armour = []
        for state, hits in (('healthy', ''), ('damaged', '2.2:5:23:10'), ('heavy', '2.2:5:23:16')):
            r = c.run('_' + look + '_' + state, secs=4, mission='YELLSCN1', nostart=True, size='640x480',
                      dos_look=look == 'dos', keys=[(1, 'c')], shots=[(2.8, 'view')], env={'MW2_TEST_PHIT': hits})
            armour.append(float(r.at(2.8)['parmor'].split(',')[4]))
            with Image.open(r.shots['view']) as frame:
                frames.append(np.asarray(frame, dtype=np.int16))
        c(0 < armour[2] < armour[1] < armour[0], look + ': the damaged arm stays attached')
        first_drop = (frames[0] - frames[1]).mean(2)
        second_drop = (frames[1] - frames[2]).mean(2)
        damaged_arm = np.s_[272:364, 372:432]
        c((first_drop[damaged_arm] > 5).sum() > 500, look + ': the damaged arm darkens')
        c((second_drop[damaged_arm] > 5).sum() > 500, look + ': further damage darkens the arm again')
        healthy_arm = np.s_[272:364, 200:260]
        c((abs(first_drop[healthy_arm] + second_drop[healthy_arm]) > 10).sum() < 30,
          look + ': the healthy arm keeps its colour')


@sequence
def damage_shading(c):
    """the 3D editions light a mech's location pieces (type word 0x100) by their damage nibble n (0x1002b9b0): x (1 - n /
    15), or x (1 + n / 15) capped at full when PLNT +52 (DAT_1024e428) is set - ORANSCN1 (+52 = 0): a damaged Mad Dog
    is darker with the engine's sign than with the other"""
    hits = '4:0:3:11:2,4.1:0:2:11:2,4.2:0:4:11:2,4.3:0:5:11:2,4.4:0:6:11:2,4.5:0:7:11:2,4.6:0:8:11:2,4.7:0:1:11:1'
    m = {}
    for sign in (0, 1):
        r = c.run('_%d' % sign, secs=9, mission='ORANSCN1', nostart=True, size='800x500', shots=[(8.9, 's')],
                  env={'MW2_TEST_PASSIVE': '1', 'MW2_TEST_IMMOBILE': '0.5:0', 'MW2_TEST_AIM': '0,2500,0', 'MW2_TEST_AHIT': hits,
                       'MW2_TEST_DSIGN': sign})
        w, h, px = ppm(r.shots['s'])
        tot = 0
        # The lower legs stay below the dust and smoke crossing the upper body.
        for y in range(int(0.48 * h), int(0.66 * h)):
            row = px[(y * w + int(0.375 * w)) * 3:(y * w + int(0.625 * w)) * 3]
            tot += sum(row)
        m[sign] = tot
    c(m[0] < m[1] * 0.96, 'damaged pieces darker with sign 0', 'sum %d vs %d' % (m[0], m[1]))


@sequence
def titanium_kind2_pool(c):
    """TEXTURES TITANIUM: a colour kind 2 polygon is drawn only where mercsw draws it - not in the normal view (0x10053280
    has no kind 2 case: CYAN's lattice tower leaves the sky open, see titanium_kinds_debris_lights), but in image
    enhancement (0x10055a5d draws every polygon's outline over a black fill: standing 30 m from the tower its black faces
    hide the world's edges right of it); the projectiles and debris chunks take the Titanium archive's own MW2_SHT1 pool
    models (kind 3 = MISSLE1 there, debris the type 0x0b XPLO entries CHUNKER1 / CHUNKER2) (skipped without the titanium/
    folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    env = {'MW2_CONFIG': titanium_cfg('titanium_kind2_pool', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEXTURES': 'titanium',
           'MW2_START': '-93970,169600', 'MW2_START_HEADING': '0', 'MW2_VISION': '2'}
    r = c.run(secs=2, throttle=0, nostart=True, mission='CYANSCN1', shots=[(1.5, 'wire')], env=env)
    e2 = dict(env)
    e2['MW2_TEXTURES'] = 'original'
    o = c.run('_orig', secs=2, throttle=0, nostart=True, mission='CYANSCN1', shots=[(1.5, 'wire')], env=e2)
    box = (0.62, 0.40, 0.95, 0.60)
    edge = lambda R, G, B: ((R.astype(int) + G + B) > 60) & (G < 100)
    nt, no = count_px(r.shots.get('wire'), edge, box), count_px(o.shots.get('wire'), edge, box)
    c(0 <= nt < 500, 'image enhancement: the kind 2 lattice drawn (its black faces hide the world behind)', 'edge px %d (original look %d)' % (nt, no))
    l = c.run('_lrm', secs=4, throttle=0, nostart=True, mission='CYANSCN1', keys=[(2.5, 'backslash')], hold=[(2.8, 3.0, 'space')],
              env=titanium_chase_env('titanium_kind2_pool_lrm', tdir, 4))
    m = re.search(r'titanium: pool models (\S+) (\S+) (\S+) (\S+) (\S+) (\S+) (\S+), debris (\S+) (\S+)', l.out)
    c(m is not None and m.group(4) == 'MISSLE1' and m.group(7) == 'MISSLE1', 'the Titanium pool: LRM and SRM both MISSLE1', m.group(0) if m else l.out[-300:])
    c(m is not None and (m.group(8), m.group(9)) == ('CHUNKER1', 'CHUNKER2'), 'debris: the pool\'s type 0x0b chunks', m.group(0) if m else '')
    c('titanium: shot drawn as pool model' in l.out, 'a shot drawn with the Titanium pool model', l.out[-300:])
    c.note('%s; edge px %d / %d' % (m.group(0) if m else '-', nt, no))
@sequence
def tod_start_3d_pinned(c):
    """the 3D editions' start time (0x10007870): the dword at 0x1007b068 + 4 x INIT +8 in MW2.DLL - 0..3 the boundary
    table (JACK 0: 5 h of 6000 -> 1250, dawn); past it .bss as FirstEnvironment() finds it: YELL 1500 -> the camera-shake
    list (0x1007c718, 0) -> night, slot 8; CYAN 100 -> a KEATING file name's ".SFL" (0x4c46532e) -> 230 of 1000, dawn;
    MARO 300 -> 530 of 900, day; PROV -20000 -> .text 0x100677e8 (0x07dc7805) -> 39157 of 50000, dusk. The DOS look
    keeps INIT +8 as seconds (YELL 1500 s, dawn)"""
    want = {'YELLSCN1': (8, 0), 'CYANSCN1': (4, 0x4c46532e), 'MAROSCN1': (0, 0x4c46532e), 'PROVSCN1': (4, 0x07dc7805),
            'JACKSCN1': (4, 1250)}
    for scene, (slot, start) in want.items():
        r = c.run('_' + scene, secs=0.3, mission=scene, nostart=True, env={'MW2_DEBUG_HUDPAL': '1'})
        m = re.search(r'hud palette: \w+ slot (\d+) \(\w+\) start (-?\d+)', r.out)
        c(m is not None and int(m.group(1)) == slot and int(m.group(2)) == start, scene + ': slot %d, start %d' % (slot, start),
          m.group(0) if m else 'no line')
    r = c.run('_dos', secs=0.3, nostart=True, dos_look=True, env={'MW2_DEBUG_HUDPAL': '1'})
    m = re.search(r'hud palette: \w+ slot (\d+) \(\w+\) start (-?\d+)', r.out)
    c(m is not None and int(m.group(1)) == 4 and int(m.group(2)) == 1500, 'DOS look: YELL from 1500 s (dawn)', m.group(0) if m else 'no line')


@sequence
def effect_card_pool_slots(c):
    """effect cards take the first free pool slot of their type (0x10045d00; the pool in MW2_SHT1's XPLO order, 0x1003ed70)
    and that slot's own model: muzzle flash type 0x17 slot 0 MZL0_1 has both windings, slot 1 MZL0_2 one polygon
    (0,1,2,3) - drawn from one side only (0x1002b9b0). The flash spawned unrotated 30 m ahead (MW2_FX_TEST type:secs:n -
    n - 1 of the type first, behind the player)"""
    def card(r, slot):
        return [(int(m.group(1)), int(m.group(2))) for m in re.finditer(r'FXCARD now=\d+ type 17 slot %d polys (\d+) drawn (\d+)' % slot, r.out)]
    r1 = c.run('_s0', secs=2.6, twist=85, nostart=True, env={'MW2_FX_TEST': '17:2.5:1'}, dump='/1')
    r2 = c.run('_s1', secs=2.6, twist=85, nostart=True, env={'MW2_FX_TEST': '17:2.5:2'}, dump='/1')
    r3 = c.run('_s1b', secs=2.6, twist=-85, nostart=True, env={'MW2_FX_TEST': '17:2.5:2'}, dump='/1')
    a, b, d = card(r1, 0), card(r2, 1), card(r3, 1)
    c(a and a[0] == (2, 1), 'slot 0 (MZL0_1): two polygons, seen', str(a[:1]))
    c(b and b[0] == (1, 0), 'slot 1 (MZL0_2): one polygon, not seen from this side', str(b[:1]))
    c(d and d[0] == (1, 1), 'slot 1 from the other side: seen', str(d[:1]))


@sequence
def locked_lrm_hits_trainer(c):
    """user report "missiles are not hitting enemies properly.. they seem to land near their feet" (TNJ trainers at
    600-750 m, locked LRMs, missile camera): the guidance (0x10045910; DOS 0x50d50) steers at the unit OBJECT's position
    +0x50..+0x58, whose height is the feet + the MGEO centre height (the move 0x10019310 stores object y = ground + controller
    +0xcc at 0x10019fad; +0xcc = MGEO int[0], 0x100400b0) - not the feet. DOSBox TNJ6 (the instructor moved 700 m north of
    the start in a copy of MW2.PRJ): the locked LRM 10 volley flies level at hip height and bursts in the Mad Dog's middle.
    Here TNJ6's instructor (Mad Dog, centre 550) 700 m south of the player on open ground: every missile strikes the mech
    about 5.5 m up (none at the feet, none on the ground) and damages it; the same with the instructor walking sideways
    at 5 m/s (MW2_TEST_STRAFE)"""
    env = {'MW2_START': '-18364,79502', 'MW2_START_HEADING': 180, 'MW2_TEST_TARGET': '0', 'MW2_TEST_HOLD_ACTOR': '0',
           'MW2_MISSILE_TRACE': '1'}
    sel = [(6 + 0.4 * i, 6.1 + 0.4 * i, 'enter') for i in range(4)]   # TNJ6 Mad Dog MDG02TRN (LRM 10 x2): sel 1 -> 5
    for suffix, extra, dos_look in (('', {}, False), ('_walking', {'MW2_TEST_STRAFE': '0,500,9,30'}, False),
                                    ('_dos', {}, True)):
        offset = 1.5 if dos_look else 0.0
        selected = [(start + offset, end + offset, key) for start, end, key in sel]
        fire = 11 + offset
        r = c.run(suffix, secs=18 + offset, env=dict(env, **extra), mission='TNJ6SCN1',
                  hold=selected + [(fire, fire + 0.1, 'space')],
                  dos_look=dos_look)
        before = r.at(fire - 0.1)
        c(before['lock'] & 0x80, suffix + ' locked when fired', 'lock 0x%x' % before['lock'])
        paths, tgt = missile_paths(r)
        c(len(paths) >= 10, suffix + ' an LRM 10 volley in flight', '%d missiles' % len(paths))
        unit = [l.split() for l in r.out.splitlines() if l.startswith('mhit ') and ' unit ' in l]
        other = [l for l in r.out.splitlines() if l.startswith('mhit ') and ' unit ' not in l]
        ups = sorted(int(f[9]) for f in unit)
        c.notes.append('%s: %d unit hits, %d ground / objects; groups %s; heights %s' % (suffix or 'standing', len(unit), len(other),
                                                                                      sorted(set(int(f[5]) for f in unit)), ups))
        c(len(unit) >= 9, suffix + ' the volley strikes the trainer', '%d unit hits, %d other' % (len(unit), len(other)))
        c(len(other) <= 1, suffix + ' no ground impacts in front of it', '\n'.join(other[:3]))
        c(ups and ups[0] > 250, suffix + ' every hit well above the feet (> 2.5 m; centre 5.5 m)', str(ups))
        h0, h1 = before['tgt_health'], r.last['tgt_health']
        c(h1 < h0 - 10, suffix + ' the volley damages the trainer', 'health %d -> %d' % (h0, h1))


@sequence
def archive_jade_falcon(c):
    """agent SH: the Jade Falcon Archive as DOSBox shows it (docs/reference/dos_archive_jf_*.png, 2026-10-13): the text box
    FUN_0003c410(.., 0x58, 0x46, 0x1d2, 0xde) as Wolf's, a word wrapped when it and its following spaces pass 466 px (Clan
    Origins page 3: "...and his Clans." ends a paragraph at 463 px and stays); BACK (FUN_00027160 case 3) on a later
    sub-page -> the entry's first, then -> the page the link came from, and on the Archive's first page it leaves for
    the hall as EXIT does (-2 out of FUN_00026b50). Pixel compare outside the DOS pointer (parked at 600, 60)"""
    from PIL import Image
    import numpy as np
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, 'archive_jade_falcon')
    os.makedirs(d, exist_ok=True)
    ref = os.path.join(REPO, 'docs', 'reference')
    for name, env, refn in (('first', dict(MW2_ARCH_PAGE='0,0'), 'dos_archive_jf_0.png'),
                            ('origins3', dict(MW2_ARCH_PAGE='2,2'), 'dos_archive_jf_origins_3.png'),
                            ('back1', dict(MW2_ARCH_PAGE='2,2', MW2_ARCH_FROM='1,0', MW2_ARCH_BACK='1'), 'dos_archive_jf_back1.png'),
                            ('back2', dict(MW2_ARCH_PAGE='2,2', MW2_ARCH_FROM='1,0', MW2_ARCH_BACK='2'), 'dos_archive_jf_back2.png'),
                            ('back3', dict(MW2_ARCH_PAGE='2,2', MW2_ARCH_FROM='1,0', MW2_ARCH_BACK='3'), None)):
        out = os.path.join(d, name + '.ppm')
        e = dict(os.environ, MW2_SHELL_SCREEN='5', MW2_SHELL_CLAN='1', MW2_SHELL_FRAMES='5', MW2_SHELL_SHOT=out,
                 **HEADLESS, MW2_CONFIG=os.path.join(d, 'x.cfg'), MW2_BITMAP_TEXT='1', **env)
        r = subprocess.run([shell, mech2], env=e, capture_output=True, text=True, timeout=120)
        if refn is None:
            c('archive back: page 1 sub 0 next 1' in r.stdout, 'BACK on the first page leaves the Archive (EXIT)', r.stdout[-300:])
            continue
        if not os.path.exists(out):
            c(False, '%s rendered' % name)
            continue
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        diff = np.abs(a - b).max(2) > 6
        diff[45:95, 590:640] = False   # the DOS mouse pointer
        c(int(diff[0:440].sum()) == 0, '%s matches DOSBox (%s)' % (name, refn), '%d px differ' % int(diff[0:440].sum()))


@sequence
def input_sinks(c):
    """agent SH: the throttle and the torso as the engine's analog sinks (0x10039ee0 / 0x1003a0a0, control table
    0x10256540), per frame at 30 fps (182 / 30 ticks): a held key adds (ticks x 3) << shift to the velocity, the value
    (-1..1) by the velocity. Throttle (shift 6, 0..1024 = floor(512 (v + 1))): from rest '=' held 0.3 s (9-10 frames)
    -> 40-49 %, full on the 15th frame (0.5 s; DOSBox YELLSCN1: the same ramp at 17 fps full in ~0.65 s, at 4 fps a 1 s
    hold 65 %). torso_pan (shift 3, +-90): '.' 0.5 s (15-16 frames) -> 24.0-27.2 degrees (DOSBox at 4 fps: 1 / 4 / 8 / 14.8
    degrees a frame = this ramp). torso_tilt (shift 4, +-60, positive down): Up tilts down. The mouse (MOUSE.DLL: a 1024
    box, a mickey a unit; MOUSE.MAP torso_pan + Left/Right, torso_tilt - Up/Down): 128 counts right -> 22.5 degrees
    (180 / 1024 a count; DOSBox unlocked moves 1/8 unit a pixel: 128 px -> 2.8 degrees measured), back 64 -> 11.25;
    64 counts down -> the torso up 7.5 degrees (120 / 1024 a count; DOSBox: the mouse down tilts up)"""
    t0 = UP
    hold = [(t0, t0 + 0.3, 'equal'), (t0 + 1.5, t0 + 2.0, 'period'), (t0 + 2.5, t0 + 2.6, 'kp5'), (t0 + 3.0, t0 + 3.3, 'up'),
            (t0 + 3.8, t0 + 3.9, 'kp5')]
    mouse = '%g:0:0,%g:128:0,%g:-64:0,%g:0:64' % (t0 + 3.9, t0 + 4.5, t0 + 5.5, t0 + 6.5)
    r = c.run(secs=t0 + 7.5, throttle=-9, hold=hold, env={'MW2_SINK_TRACE': '1', 'MW2_MOUSE': mouse}, dump='/0.25')
    sk = []
    for l in r.out.splitlines():
        if l.startswith('SINK '):
            sk.append(dict((k, float(v.split(',')[0])) for k, v in (kv.split('=') for kv in l.split()[1:])))
    def at(t):
        for d in sk:
            if d['t'] >= t:
                return d
        return sk[-1] if sk else {}
    if not sk:
        c(False, 'SINK trace')
        return
    thr = [d['thr'] for d in sk]
    c(0.39 <= (at(t0 + 0.5)['thr'] + 1) / 2 <= 0.50, "'=' 0.3 s from rest: 40-49 %", '%.3f' % ((at(t0 + 0.5)['thr'] + 1) / 2))
    s6 = 3 * (182 / 30) * 64 / 65536
    n_full = next(n for n in range(1, 40) if s6 * n * (n + 1) / 2 >= 2)
    c(n_full == 15, 'full throttle on the 15th frame held (0.5 s)', str(n_full))
    # the sinks give the demands (dtw / dpi); the torso's twist / pitch follow through the servos (torso_servo)
    tw = at(t0 + 2.4)['dtw']
    c(23.5 <= tw <= 27.5, "'.' 0.5 s: torso 24-27 degrees (shift 3)", '%.2f' % tw)
    p = at(t0 + 3.6)['dpi']
    c(-12 <= p <= -6, 'Up 0.3 s tilts the torso down (shift 4: 7-10 degrees)', '%.2f' % p)
    c(abs(at(t0 + 4.2)['dtw']) < 0.01 and abs(at(t0 + 4.2)['dpi']) < 0.01, 'Keypad 5 recentres', '%.2f %.2f' % (at(t0 + 4.2)['dtw'], at(t0 + 4.2)['dpi']))
    c(abs(at(t0 + 5.2)['dtw'] - 22.5) < 0.05, 'mouse 128 counts right: 22.5 degrees (180 / 1024 a count)', '%.2f' % at(t0 + 5.2)['dtw'])
    c(abs(at(t0 + 6.2)['dtw'] - 11.25) < 0.05, 'mouse back 64: 11.25', '%.2f' % at(t0 + 6.2)['dtw'])
    c(abs(at(t0 + 7.2)['dpi'] - 7.5) < 0.05, 'mouse 64 down: the torso up 7.5 degrees (120 / 1024 a count)', '%.2f' % at(t0 + 7.2)['dpi'])


@sequence
def engine_sound_levels(c):
    """the engine's levels and pans for the non-positional sounds (0x10032b60 / 0x10032ba0: AIL volume, pan 0..127; the
    DOS mixer 0x79110: (volume + 1) / 128 per channel, the far side x T[pan] / T[127 - pan], T[i] = 2i up to 62 -> a
    centred sound is full on both sides; port scale 0.8 = volume 100). DOSBox YELLSCN1 SB16, each channel fitted: every
    volume-0x64 sound 101/128 like MECTURX2 at 0 m. Cockpit view: the display toggle click 0xdc (0x10037880) only once
    up, 0.80; MECBSYRX 0xce 0.80 pan 0x2f (+0.27); the lock tones (0x1001e6c0) MECBYHLX 0xcf once as acquiring starts
    (0.80, pan 0x1f +0.52), MECXLOCK 0xfe once on locking (0.80, pan 0x5f -0.50); the player's weapon (0x1001bc30) at
    volume 0x32 = 0.40, pan by location (LA 0x4f -0.25, RA 0x2f +0.27, LT centred); the player's footsteps (positional
    at the mech, halved in the cockpit) 0.40. Chase view: weapon and footsteps 0.80 centred, no lock / state tones."""
    settings = full_effects_cfg()
    snd = lambda r: [(float(t), int(i), float(v), float(p) if p else 0.0) for t, i, v, p in
                     re.findall(r'SFXLOG (-?[\d.]+) snd (\d+) vol ([\d.]+)(?: delay [\d.]+)?(?: pan (-?[\d.]+))?', r.out)]
    cyc = [(UP + 0.4 * i, UP + 0.1 + 0.4 * i, 'enter') for i in range(7)]   # to the LRM once up: acquiring starts then
    r = c.run(secs=UP + 7, env={'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 16000, 'MW2_TEST_HOLD_ACTOR': '0',
                            'MW2_SFX_LOG': '1'}, keys=[(4.5, 'f5'), (UP + 0.2, 'f5')], hold=cyc + [(UP + 5.8, UP + 5.9, 'space')],
              files=settings)
    s = snd(r)
    up = next((x['now'] / 1000.0 for x in r.states if x.get('pow') == 2), None)
    clk = [x for x in s if x[1] == 0xdc]
    c(len(clk) == 1 and clk[0][0] > UP and clk[0][2] == 0.80 and clk[0][3] == 0, 'the display click only once up, 0.80 centred', str(clk))
    bz = [x for x in s if x[1] == 0xce]
    c(len(bz) == 1 and bz[0][2] == 0.80 and bz[0][3] == 0.27, 'MECBSYRX 0.80 pan +0.27 (0x2f)', str(bz))
    trk, lck = [x for x in s if x[1] == 0xcf], [x for x in s if x[1] == 0xfe]
    c(len(trk) == 1 and trk[0][2] == 0.80 and trk[0][3] == 0.52, 'MECBYHLX once, 0.80 pan +0.52 (0x1f)', str(trk))
    c(len(lck) == 1 and lck[0][2] == 0.80 and lck[0][3] == -0.50, 'MECXLOCK once, 0.80 pan -0.50 (0x5f)', str(lck))
    if trk and lck and up:
        c(up <= trk[0][0] and 1.5 < lck[0][0] - trk[0][0] < 2.6, 'acquiring after online, the lock ~2 s later', 'up %.2f %s %s' % (up, trk, lck))
    lrm = [x for x in s if x[1] == 189 and x[0] > UP + 5.7]
    c(lrm and lrm[0][2] == 0.40 and lrm[0][3] == 0, 'the LRM (left torso) volley 0.40 centred', str(lrm[:2]))
    keys, hold = [(UP + 2.5, '4')], [(UP + 0.5, UP + 0.6, 'space'), (UP + 1.5, UP + 1.6, 'space')]   # chain fire: weapons 0, 1
    r = c.run('_cockpit', secs=UP + 6, env={'MW2_SFX_LOG': '1'}, keys=keys, hold=hold, files=settings)
    s = snd(r)
    la = [x for x in s if x[1] == 199]
    c(len(la) >= 2 and la[0][2] == 0.40 and la[0][3] == -0.25 and la[1][2] == 0.40 and la[1][3] == 0.27,
      'cockpit: ER large lasers 0.40, left arm pan -0.25 (0x4f), right arm +0.27 (0x2f)', str(la[:2]))
    fs = [x for x in s if x[1] == 214]
    c(fs and all(x[2] == 0.40 and abs(x[3]) <= 0.1 for x in fs), 'cockpit: footsteps MECFSMED 0.40 about centred (heard from the eye)', str(fs[:3]))
    ext = {'MW2_SFX_LOG': '1', 'MW2_AUTOPILOT': '%g,-9,-999,0,%s,0,0' % (UP + 6, os.path.join(OUT, c.name + '_ext', 'final.ppm'))}
    r = c.run('_ext', secs=UP + 6, env=ext, keys=keys, hold=hold, files=settings)
    s = snd(r)
    la = [x for x in s if x[1] == 199]
    c(len(la) >= 2 and all(x[2] == 0.80 and abs(x[3]) <= 0.05 for x in la[:2]), 'chase view: the lasers at the mech, 0.80 (the camera behind)', str(la[:2]))
    fs = [x for x in s if x[1] == 214]
    c(fs and all(x[2] == 0.80 for x in fs), 'chase view: footsteps 0.80', str(fs[:3]))
    c(not [x for x in s if x[1] in (0xce, 0xcf, 0xfe)], 'chase view: no MECBSYRX / lock tones (0x1001e6c0 needs the cockpit view)')


@sequence
def archive_grey_topics(c):
    """agent ARC, user report "can't click on anything not white" (Wolf Archive first page): the grey topics are plain
    text, not locked links. FUN_00026b50 opens ARCHWO / ARCHJF (0x7d464 + clan) at entry 1 with nothing from the pilot;
    FUN_00027510 / FUN_0003ca70 make a word a link only when \\aNN marks it (drawn white) - "The Exodus Years", "Codex
    Listing" etc. have no link and no page in the file. DOSBox 2026-10-19 (docs/reference/dos_archive_w15_*.png,
    dos_archive_jf15_*.png, a pilot 15 missions in, Nova Colonel): clicking every grey topic leaves the page unchanged
    (identical to the first page with a new pilot, dos_archive_0.png / dos_archive_jf_0.png), a white one follows its
    link. Also the hidden links on the dots of Wolf "8." and Falcon "4." / "13." (the white dots in DOSBox)"""
    from PIL import Image
    import numpy as np
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, 'archive_grey_topics')
    os.makedirs(d, exist_ok=True)
    ref = os.path.join(REPO, 'docs', 'reference')
    def y(line):
        return 70 + 12 * line + 5
    # (clan, name, clicks, the expected targets (0-based pages, -1 none), the DOSBox reference after the clicks)
    wolf_grey = [(x, y(l)) for l in (6, 8, 11, 12) for x in (130, 200, 260)]
    jf_grey = [(x, y(l)) for l in (7, 8, 9, 11, 12, 14, 15, 16, 17, 18) for x in (130, 190)]
    for clan, name, clicks, want, refn in (
            (0, 'wolf_grey', wolf_grey, [-1] * len(wolf_grey), 'dos_archive_w15_0.png'),
            (0, 'wolf_link', wolf_grey[:2] + [(140, y(7))], [-1, -1, 17], 'dos_archive_w15_link.png'),
            (1, 'jf_grey', jf_grey, [-1] * len(jf_grey), 'dos_archive_jf15_0.png'),
            (1, 'jf_link', jf_grey[:2] + [(150, y(10))], [-1, -1, 22], 'dos_archive_jf15_link.png'),
            (0, 'wolf_dot', [(96, y(12))], [67], None),
            (1, 'jf_dot4', [(95, y(8))], [66], None),
            (1, 'jf_dot13', [(99, y(17))], [65], None)):
        out = os.path.join(d, name + '.ppm')
        e = dict(os.environ, MW2_SHELL_SCREEN='5', MW2_SHELL_CLAN=str(clan), MW2_SHELL_FRAMES=str(len(clicks) + 3), MW2_SHELL_SHOT=out,
                 **HEADLESS, MW2_CONFIG=os.path.join(d, 'x.cfg'), MW2_BITMAP_TEXT='1',
                 MW2_ARCH_CLICK=';'.join('%d,%d' % xy for xy in clicks))
        r = subprocess.run([shell, mech2], env=e, capture_output=True, text=True, timeout=120)
        got = [int(m) for m in re.findall(r'archive click: \d+,\d+ -> (-?\d+)', r.stdout)]
        c(got == want, '%s: clicks -> %s' % (name, want), str(got))
        if refn is None:
            continue
        if not os.path.exists(out):
            c(False, '%s rendered' % name)
            continue
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        diff = np.abs(a - b).max(2) > 6
        diff[45:95, 590:640] = False   # the DOS mouse pointer
        c(int(diff[0:440].sum()) == 0, '%s matches DOSBox (%s)' % (name, refn), '%d px differ' % int(diff[0:440].sum()))


@sequence
def scrub_patch_not_billboard(c):
    """the scrub records' ground patches with colour 0xbxxx (TNW1SCR1 0xbc38, RUSTSCR1 / SABLSCR1 0xbc39) are textured
    polygons lying on the ground (0x10026e80 case 0xb000 -> 0x1002c880: slot 0x100 + low byte, unlit), not colour type 3
    billboards: at the start of the Wolf training missions 1 / 2 (no shots) and RUSTSCN1 the 3D look shows no square
    fire cards standing on the ground (they had been drawn as screen squares of bank-0 bitmap 0xc3, an explosion)"""
    fire = lambda r_, g, b: (r_ > 180) & (g > 70) & (b < 90) & (r_ - b > 120)
    for m in ('TNW1SCN1', 'TNW2SCN1', 'RUSTSCN1'):
        r = c.run('_' + m, secs=1.6, throttle=0, mission=m, nostart=True, size='960x540', shots=[(1.5, 's')])
        n = count_px(r.shots['s'], fire, (0, 0.4, 1, 0.8))
        c(0 <= n < 40, '%s: no fire cards on the ground at the start' % m, 'fire px %d' % n)


@sequence
def stop_and_reverse_momentum(c):
    """user report "stopping is almost instant" (TNJ1 Firemoth, FRM00TRN, on the flat at heading 0). STOP (1) from FULL:
    the throttle servo T 36.2 ticks, the drive servo T 90.5 and the velocity's 1/45 a tick (msim_drive_step) - DOSBox TNJ1
    (SVGA, ~20 fps, readout 150 at heading ~39): 93 / 84 / 74 / 61 / 49 / 40 / 33 / 22 / 12 % at 0.14 / 0.25 / 0.38 /
    0.51 / 0.64 / 0.74 / 0.85 / 1.05 / 1.35 s, 0 at 2.4 s (the port at 30 fps ~0.1 s behind: the engine's per-frame
    steps are larger at DOSBox's frame rate). REVERSE_DIRECTION (BSP / `) from FULL: the throttle is unsigned (input +8);
    the flag only asks for the reverse walk (0x1000b3a0), and the drive turns x -0.5 once that sequence plays (+0x84 == 2,
    0x1001a90a) - DOSBox: 153 kph held 1.7 s while the stride goes run -> walk -> reverse, then 133 / 114 / 93 / 61 / 39
    in 0.35 s and backwards. The port had flipped the drive at the key: stopped and backing within 1 s"""
    env = {'MW2_START': '16441,12000', 'MW2_KPH_TRACE': '1'}
    r = c.run(secs=10, keys=[(1, '0'), (6, '1')], dump='/0.1', nostart=True, mission='TNJ1SCN1', mech=None, env=env)
    full = r.before(5.95)['kmh']
    f = lambda t: r.at(6 + t)['kmh'] / full if full else 0
    c(abs(full - 107.3) < 1, 'FULL: 107.3 km/h true (readout 160 at heading 0)', '%.1f' % full)
    c(f(0.25) > 0.85, 'not instant: still over 85 %% at 0.25 s', '%.2f' % f(0.25))
    c(0.55 < f(0.5) < 0.78 and 0.30 < f(0.75) < 0.55 and 0.17 < f(1.05) < 0.34, 'the DOSBox curve: ~61-68 %% at 0.5 s, ~40-49 %% at 0.75, ~22-29 %% at 1.05',
      '%.2f %.2f %.2f' % (f(0.5), f(0.75), f(1.05)))
    c(f(1.5) < 0.15 and f(3.5) < 0.01, 'stopped by ~2.5 s', '%.2f %.2f' % (f(1.5), f(3.5)))
    glide = math.hypot(r.at(9.9)['x'] - r.at(6.0)['x'], r.at(9.9)['z'] - r.at(6.0)['z'])
    c(1800 < glide < 3000, 'glides ~23 m after STOP', '%d cm' % glide)
    r2 = c.run('_rev', secs=10, keys=[(1, '0'), (6, 'backspace')], dump='/0.1', nostart=True, mission='TNJ1SCN1', mech=None, env=env)
    full = r2.before(5.95)['kmh']
    held = [s['kmh'] for s in r2.span(6.0, 7.4)]
    c(held and min(held) > full - 0.5, 'reverse: FULL speed held while the stride turns (DOSBox 1.7 s)', '%.1f..%.1f' % (min(held), max(held)) if held else '')
    flip = next((s['t'] for s in r2.states if s['t'] > 6 and s['kmh'] < full * 0.9), None)
    c(flip is not None and 7.4 < flip < 8.2, 'the drive turns as the reverse sequence starts (1.4-2.2 s after the key)', str(flip))
    neg = next((s['t'] for s in r2.states if s['t'] > 6 and s['kmh'] < 0), None)
    c(neg is not None and flip is not None and neg - flip < 1.0, 'then backwards within 1 s (DOSBox 0.45 s at ~13 fps)', '%s %s' % (flip, neg))
    c(abs(r2.last['kmh'] + full * 1017 / 1024 / 2) < 3 or r2.last['kmh'] < -45, 'backing at half speed', '%.1f' % r2.last['kmh'])


@sequence
def nav_first_press(c):
    """user report: TNJ1 "N goes to Beta". The player's target selector starts as nothing (+0xdc = 0x1000, 0x100237fe);
    NEXT_NAVPOINT / PREV_NAVPOINT from nothing restart at the first entry going forward (0x1001cca0: step 1), the first
    shown nav point - Nav Alpha (TNJ1's nav 0 "Bay" is not shown). DOSBox TNJ1: the target viewer empty at the start,
    N -> "Nav Alpha 528m", N -> "Nav Beta"; then Shift+N steps back"""
    r = c.run(secs=4.5, keys=[(1, 'n'), (2, 'n'), (3, 'shift+n')], dump='/0.5', nostart=True, mission='TNJ1SCN1', mech=None)
    c(r.at(0.5)['nav'] == -1, 'nothing selected at the start', str(r.at(0.5)['nav']))
    c(r.at(1.5)['nav'] == 1, 'first N: Nav Alpha (nav 1)', str(r.at(1.5)['nav']))
    c(r.at(2.5)['nav'] == 2, 'second N: Nav Beta', str(r.at(2.5)['nav']))
    c(r.at(3.5)['nav'] == 1, 'Shift+N: back to Alpha', str(r.at(3.5)['nav']))
    r2 = c.run('_prev', secs=2, keys=[(1, 'shift+n')], dump='/0.5', nostart=True, mission='TNJ1SCN1', mech=None)
    c(r2.at(1.5)['nav'] == 1, 'Shift+N from nothing: also the first (0x1001cca0 forces step 1)', str(r2.at(1.5)['nav']))


@sequence
def firemoth_readout_heading(c):
    """user question "Fire Moth in training goes 150 kph - correct?": yes. FULL = 10 MP x 105.49 / 64 cm/tick (16.48 x
    182 = 108 km/h true), the readout x 1.5 of the DOS estimate (4 max + mid + min) / 4 of |vx|, |vy|, |vz| (0x32085,
    0x10030330), so it depends on the heading: 160 at 0 / 90 degrees, up to 165 near 14 degrees, down to 143 at 45. DOSBox
    TNJ1 SVGA: 165 a few degrees off the start heading, 150 at ~39 degrees"""
    for hd, want in ((0, 160), (14, 165), (39, 150)):
        r = c.run('_%d' % hd, secs=10, keys=[(1, '0')], dump='/1', nostart=True, mission='TNJ1SCN1', mech=None,
                  env={'MW2_KPH_TRACE': '1', 'MW2_START': '16441,12000', 'MW2_START_HEADING': str(hd)})
        got = kph_at(r, 8.5, 10)
        c(got and min(got) == max(got) == want, 'heading %d: %d kph' % (hd, want), str(sorted(set(got))))


@sequence
def ai_jump_glide(c):
    """an AI mech out of weapons with jets (0x10020880) jumps (manoeuvre 4, 0x1001fdd0: straight up 20 m, legs and
    throttle untouched) then manoeuvre 5 (0x1001fe30): the forward or the backward jet (0x100208e0 sets +0x21 = !+0x20,
    never neither) - a directional jet gives no lift (0x10019310), so it glides at about the top of the jump and moves
    horizontally; done on the ground. The port had left neither jet set while not closing: the jets lifted it straight
    up through the whole manoeuvre (PLUM's Jenner 253 m, FUCH's Nova 225 m in sweep_ai). YELL's Jenner (actor 2)
    disarmed at 12 s, jets kept"""
    env = {'MW2_TEST_DISARM': '12:2', 'MW2_START': '330000,262000', 'MW2_START_HEADING': 180, 'MW2_TEST_RNG': '11.9:1',
           'MW2_TEST_WATCH': '1:2', 'MW2_AI_TRACE': '2'}
    r = c.run(secs=30, env=env, dump='/0.1')
    mans = [(float(m.group(1)), int(m.group(2))) for m in re.finditer(r'^ai ([\d.]+)s actor 2 \w+ man (-?\d+) ', r.out, re.M)]
    t4 = next((t for t, m in mans if m == 4), None)
    t5 = next((t for t, m in mans if m == 5), None)
    c(t4 is not None and t5 is not None and t5 > t4, 'manoeuvre 4 then 5', '4 at %s, 5 at %s' % (t4, t5))
    if t4 is None or t5 is None:
        return
    end5 = next((t for t, m in mans if t > t5 and m != 5), r.states[-1]['t'])
    hs = [(s['t'], s['a_y'] - s['a_ground'], s['a_x'], s['a_z']) for s in r.states if 'a_y' in s and t4 - 0.5 <= s['t'] <= end5 + 1]
    top = max(h for _, h, _, _ in hs)
    c(1900 <= top <= 3500, 'tops out about the jump\'s 20 m (no climb in 5)', 'max %.0f cm' % top)
    g = [(x, z) for t, _, x, z in hs if t5 <= t <= end5]
    moved = math.hypot(g[-1][0] - g[0][0], g[-1][1] - g[0][1]) if len(g) > 1 else 0
    c(moved > 500, 'the directional jet moves it in 5', '%.0f cm' % moved)


def ai_trace(r, actor):
    """MW2_AI_TRACE lines of one actor: [(t, x, z, y, heading, man, speed, rev)] (every 10th step)"""
    pos, out = {}, []
    for m in re.finditer(r'^ai ([\d.]+)s actor %d at (-?\d+),(-?\d+) y (-?\d+) immobile \d+ heading (-?[\d.]+)' % actor, r.out, re.M):
        pos[m.group(1)] = (int(m.group(2)), int(m.group(3)), int(m.group(4)), float(m.group(5)))
    for m in re.finditer(r'^ai ([\d.]+)s actor %d \w+ man (-?\d+) \(prev -?\d+\) thr [\d.]+( REV)? speed (-?\d+)' % actor, r.out, re.M):
        if m.group(1) in pos:
            x, z, y, h = pos[m.group(1)]
            out.append((float(m.group(1)), x, z, y, h, int(m.group(2)), float(m.group(4)), bool(m.group(3))))
    return out


@sequence
def ai_ground_jets_build_up(c):
    """AI directional jets on the ground (0x10019310: one velocity; the jets firing hold it - no walking approach - and
    the directional thrust and drag act on all of it, terminal 2.5 x the top speed; no lift with a directional jet held).
    YELL's Jenner (actor 2) sent into manoeuvre 11 (0x1001fe10: the LEFT jet, +0xc = 0, 362 ticks) at 10 s: it slides
    left along the ground, its speed building over the 2 s. The port had restarted each grounded frame from the walking
    speed (the thrust never built up) and pushed the side jets along the heading on the ground"""
    env = {'MW2_START': '330000,262000', 'MW2_START_HEADING': 180, 'MW2_TEST_RNG': '9.9:1', 'MW2_TEST_MAN': '10:2:11',
           'MW2_AI_TRACE': '2', 'MW2_TEST_WATCH': '1:2'}
    r = c.run(secs=16, env=env, dump='/0.1')
    tr = ai_trace(r, 2)
    s11 = [e for e in tr if e[5] == 11]
    c(len(s11) >= 5, 'manoeuvre 11 runs ~2 s', '%d trace rows' % len(s11))
    if len(s11) < 5:
        return
    t0, x0, z0, _, h0 = s11[0][:5]
    hr = math.radians(h0)
    lat = []   # displacement to the LEFT of the heading (-cos h, +sin h), cm
    for e in s11:
        lat.append(-(e[1] - x0) * math.cos(hr) + (e[2] - z0) * math.sin(hr))
    steps = [b - a for a, b in zip(lat, lat[1:])]
    c(lat[-1] > 2000, 'slides left over 20 m in the manoeuvre', '%.0f cm (rows %s)' % (lat[-1], ['%.0f' % v for v in lat]))
    c(len(steps) >= 3 and steps[-1] > steps[0] * 1.5, 'its speed builds (thrust accumulates)', ' '.join('%.0f' % s for s in steps))
    ys = [s['a_y'] - s['a_ground'] for s in r.states if 'a_y' in s and t0 <= s['t'] <= s11[-1][0]]
    c(ys and max(ys) < 100, 'no lift with the side jet held', 'max %.0f cm' % (max(ys) if ys else -1))


@sequence
def ai_reverse_momentum(c):
    """the AI's reverse (input +0x2f, manoeuvres 8 / 10) only asks for the reverse sequence (0x1000b3a0 +0x88 = 2); the
    drive turns x -0.5 once it PLAYS (0x1001a90a +0x84 == 2), as the player's (stop_and_reverse_momentum): from a run the
    Jenner keeps moving forward while its stride goes run -> walk -> reverse, then backs. The port had flipped the
    drive at once (from 20 m/s: below zero within 0.7 s). YELL's Jenner (actor 2) running at the player, its first
    manoeuvre 8 (full reverse, ~8.3 s)"""
    env = {'MW2_START': '330000,262000', 'MW2_START_HEADING': 180, 'MW2_AI_TRACE': '2'}
    r = c.run(secs=12, env=env)
    tr = ai_trace(r, 2)
    s8 = [e for e in tr if e[5] == 8]
    c(len(s8) >= 5, 'manoeuvre 8 runs', '%d trace rows' % len(s8))
    if len(s8) < 5:
        return
    t0, v0 = s8[0][0], s8[0][6]
    c(v0 > 500, 'moving forward when the reverse starts', '%.0f cm/s' % v0)
    late = next((e for e in s8 if e[0] >= t0 + 0.6), None)
    c(late is not None and late[6] > v0 * 0.5, 'forward drive kept while the stride turns to the reverse walk',
      '%s: %s' % ('%.2f s' % (late[0] - t0) if late else '-', ' '.join('%.2f:%.0f' % (e[0], e[6]) for e in s8[:8])))
    c(min(e[6] for e in s8) < -200, 'then backs', 'min %.0f cm/s' % min(e[6] for e in s8))




@sequence
def dos_jenner_lod_at_450m(c):
    """The original DOS selector used representation 2 for this Blade Splint Jenner at 449.96 m."""
    r = c.run(secs=1.5, mission='TEALSCN1', nostart=True, dos_look=True, size='1024x768', mech='maddog/mdg00std',
              env={'MW2_START': '-47561,0,110', 'MW2_START_HEADING': '90', 'MW2_LOD_TRACE': '1'})
    reprs = set(re.findall(r'^lod actor 3 JENNER 450 m -> repr (\d)', r.out, re.M))
    c(reprs == {'2'}, 'the Jenner uses representation 2 at 450 m', str(reprs))


@sequence
def dos_detail_uses_render_preset(c):
    """DOS uses the preset's focal length for model and collision detail."""
    cases = (
        ('vga', '320x200', '640x480', 30000, '3'),
        ('vga_switch', '320x200', '1024x768', 30000, '3'),
        ('svga', '640x480', '640x480', 30000, '2'),
        ('svga_far', '640x480', '640x480', 55000, '3'),
        ('svga_large', '1024x768', '640x480', 55000, '2'),
    )
    for name, preset, window, distance, expected in cases:
        env = {'MW2_RENDER': preset, 'MW2_TEST_AIM': f'0,{distance},0',
               'MW2_LOD_TRACE': '1', 'SDL_AUDIODRIVER': 'none'}
        switching = name == 'vga_switch'
        if switching:
            env['MW2_TEST_VIDEO'] = '1:enhanced,2:dos'
        r = c.run('_' + name, secs=3 if switching else 1.5, throttle=0, nostart=True,
                  mission='YELLSCN1', dos_look=True, size=window, env=env)
        phases = [r.out]
        if switching:
            before, first, rest = r.out.partition('video mode: enhanced, textures original')
            enhanced, second, after = rest.partition('video mode: dos, textures original')
            if not c(first and second, 'switch from DOS to Enhanced and back in the same mission'):
                continue
            phases = [before, enhanced, after]
        for phase in phases:
            reprs = set(re.findall(r'^lod actor 0 NOVA \d+ m -> repr (\d)', phase, re.M))
            c(reprs == {expected}, f'{name} uses representation {expected}', str(reprs))


@sequence
def dos_player_lod_in_ordnance_camera(c):
    """The cockpit uses its own hull. The DOS ordnance camera ranks the player's exterior by distance."""
    select = [(0.15 + 0.25 * i, 0.25 + 0.25 * i, 'enter') for i in range(7)]
    r = c.run(secs=14, nostart=True, dos_look=True, env={'MW2_LOD_TRACE': '1'}, keys=[(6.3, 'f10')],
              hold=select + [(6, 6.08, 'space')], dump='/0.1')
    c(any(s['camode'] == 3 and s['follow'] > 0 for s in r.states), 'F10 rides the LRM')
    reprs = set(re.findall(r'^lod actor 64 TIMBRWLF .* -> repr (\d)', r.out, re.M))
    c(bool(reprs & {'1', '2', '3'}), 'the player uses an exterior LOD as the missile flies away', str(reprs))
    c(r.last['camode'] == 0, 'the cockpit returns when the missile is gone', str(r.last['camode']))


@sequence
def shot_hits_piece_spheres(c):
    """a shot against a unit is tested against its pieces' bounding spheres only (0x10044f60 -> 0x100103e0): each piece is
    a type 6 object (0x10026430 -> 0x1000ffd0(6)) with no test of its own in 0x1024b3a8, so 0x10010650 -> 0x100107b0 takes
    the sphere's entry (0x10029db0: projection - radius; centre the vertex box's middle, radius the farthest vertex,
    0x10029060) as the hit - no polygon test; the nearest piece wins and its location (+0x16, OBJL) takes the damage
    (0x100171d0). YELLSCN1's Nova (actor 0, standing; its polygons end 7.7 m up; hips / torso spheres reach 9.6 m):
    a step 9 and 9.5 m above its feet still strikes it, on the centre torso group (3); 10 m up passes over; 5 m up strikes
    it (the port had tested the polygons: nothing above 7.7 m). Agent GC: the pieces are those of the level of detail the
    Nova is DRAWN at (0x100267d0 -> 0x10026330 -> 0x10026430 swaps them in the collision list): seen from 30 m (MW2_TEST_AIM)
    its full model (repr 0) as above (the player 30 m north); from the start, 1.1 km off, repr 3 (NV4_*: the torso's sphere 2.6 m against NV1's 3.6)
    - 5 and 9 m up meet the right arm's sphere (5), 9.5 m the torso, 10 m passes over"""
    seg = ','.join('9:0:%d:0' % dy for dy in (500, 900, 950, 1000))
    for near in (True, False):
        env = {'MW2_TEST_SHOTSEG': seg, 'MW2_TEST_IMMOBILE': '0:0'}
        if near:
            env['MW2_TEST_AIM'] = '0,-3000,500'   # 30 m north: the step from the south meets the Nova first
        r = c.run('_near' if near else '_far', secs=10, env=env)
        res = {int(m.group(4)): (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(5)))
               for m in re.finditer(r'^testshot (\d) unit (-?\d+) loc (\d+) z -?\d+ \(dy (\d+) dx 0\) repr (\d)', r.out, re.M)}
        tag = 'near (repr 0)' if near else 'far (repr 3)'
        c(len(res) == 4 and all(v[3] == (0 if near else 3) for v in res.values()), tag + ': four test steps, the Nova at that level of detail', str(res))
        c(res.get(500, (0,))[0] == 1 and res[500][1] == 0, tag + ': 5 m up: the Nova struck', str(res.get(500)))
        if near:
            c(res.get(900, ())[:3] == (1, 0, 3) and res.get(950, ())[:3] == (1, 0, 3), tag + ': 9 / 9.5 m up (over its polygons): its hips / '
              'torso sphere, the centre torso', '%s %s' % (res.get(900), res.get(950)))
        else:
            c(res.get(900, ())[:3] == (1, 0, 5) and res.get(950, ())[:3] == (1, 0, 3), tag + ': 9 m up the right arm (NV4_RARM), 9.5 m the '
              'torso', '%s %s' % (res.get(900), res.get(950)))
        c(res.get(1000, (1, 0))[1] != 0, tag + ': 10 m up: passes over the Nova (near: on to the player, 30 m on)', str(res.get(1000)))


@sequence
def tnj6_slide_round_instructor(c):
    """TNJ6: the Mad Dog passes on the right in a run near the captured DOS cadence (median 13 ticks)."""
    r, contacts = training_slide(c, 'TNJ6SCN1', 0, 14)
    if not contacts:
        return
    first, last = contacts[0], contacts[-1]
    c(12.6 < first['t'] < 13.4 and 5.0 < last['t'] - first['t'] < 9.0,
      'contact starts near 13 s and repeats over several seconds', '%.2f..%.2f' % (first['t'], last['t']))
    c(last['x'] > first['x'] + 450 and last['a_z'] > first['a_z'] + 75,
      'the player slides right and pushes the instructor forward',
      'player x %d -> %d, instructor z %d -> %d' % (first['x'], last['x'], first['a_z'], last['a_z']))
    finish = r.at(24)
    c(finish['kmh'] > 50 and finish['z'] > finish['a_z'] + 2500,
      'the player clears the instructor and returns to full speed', str((finish['kmh'], finish['z'], finish['a_z'])))
    c(finish['parmor'] == r.at(9.6)['parmor'], 'the slide does no armour damage')


@sequence
def airborne_press_face_drops(c):
    """an airborne unit pressing a near-vertical face (TAN's cliff, normal y 0.07; Nova jetting 3 s into it, DOS MW2.PRJ):
    each impact sets the velocity to r x |v| x -0.25 (3D 0x1000b5e0 / 0x10247144, DOS 0x1fca0: -(approx |v|) >> 2) - the
    original's own sign: the fall is turned into a slow rise and the push back into the face, both quartered at every
    impact, so the hang lasts a few frames and the unit drops. |v| is the frame's END velocity (0x10019310 adds a t
    before the move: param_1[0x40..0x42]) and the whole vector is held in the air - the part across the heading too (the
    port had used the start-of-frame vy and dropped the across part in the air). After the jets: down on the ground
    within 3.5 s, never rising while falling"""
    r = c.run(secs=UP + 14, mech='nova/nva00std', mission='TAN_SCN1', keys=[(UP, '0')], hold=[(UP + 4, UP + 7, 'j')], dump='/0.1',
              dos_look=True, nostart=True, env={'MW2_START': '-56983,-118833', 'MW2_START_HEADING': '36.9'})
    air = r.span(UP + 7, UP + 13)
    top = max(air, key=lambda s: s['y']) if air else None
    c(top and top['y'] > 1800, 'up the cliff face on the jets', str(top and top['y']))
    if not top:
        return
    fall = [s for s in air if s['t'] >= top['t']]
    down = [s for s in fall if s['y'] <= s.get('gnd', s['y']) + 30]
    c(down and down[0]['t'] - (UP + 7) < 3.5, 'back on the ground within 3.5 s of the jets', str(down[:1]))
    falling = [s for s in fall if not down or s['t'] < down[0]['t']]
    c(all(b['y'] <= a['y'] + 20 for a, b in zip(falling, falling[1:])), 'no hover: never rising while it falls',
      str([(s['t'], s['y']) for s in falling[:8]]))




@sequence
def dos_warhawk_torso_reversal(c):
    """The stock Warhawk follows the captured DOS servo and motor at two game cadences."""
    from bisect import bisect_left

    cases = (
        (6, 2196, 2520, ((2250, -80.3767), (2310, -53.2924), (2400, 23.9014), (2520, 87.9438))),
        (14, 2212, 2632, ((2240, -87.3056), (2310, -74.6358), (2548, 54.2473), (2632, 87.9528))),
    )
    for step, first, last, samples in cases:
        ticks = list(range(168, 2820, step))
        def after_key(tick):
            i = bisect_left(ticks, tick)
            return (ticks[i] + ticks[i + 1]) / 364.0
        r = c.run('_%d' % step, secs=ticks[-1] / 182, throttle=0, mech='warhawk/whk00std',
                  mission='TNJ1SCN1', dos_look=True, files=full_effects_cfg(),
                  hold=[(after_key(1440), after_key(1950), 'comma'),
                        (after_key(2166), after_key(2700), 'period')],
                  env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SINK_TRACE': '1',
                       'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_CLAN': '1'})
        pose = {round(float(t) * 182): float(a)
                for t, a in re.findall(r'^SINK t=([.\d]+).*? twist=([-.\d]+)', r.out, re.M)}
        motors = [round(float(t) * 182) for t in re.findall(r'^SFXLOG ([.\d]+) snd 316 vol', r.out, re.M)
                  if round(float(t) * 182) > 2166]
        c(all(t in pose and abs(pose[t] - a) <= 0.01 for t, a in samples),
          f'{step} ticks per update: torso crosses the original angles',
          str([(t, pose.get(t), a) for t, a in samples]))
        c(motors == list(range(first, last + 1, step)),
          f'{step} ticks per update: motor requests start and end on the same DOS ticks', str(motors))


@sequence
def dos_cockpit_turns_between_updates(c):
    """At 144 Hz steering and torso input move the world between DOS updates."""
    import numpy as np
    from PIL import Image

    fps = 144
    for key in ('right', 'period'):
        shots = [((frame + .2) / fps, str(frame)) for frame in range(460, 483)]
        r = c.run('_' + key, secs=3.5, throttle=0, nostart=True, dos_look=True,
                  mission='BLONSCN1', mech='warhawk/whk00std', size='480x360',
                  hold=[(2.7, 3.5, key)], shots=shots, dump='/0.00694',
                  env={'MW2_TEST_FPS': str(fps), 'MW2_TEST_SKY_STILL': '1',
                       'MW2_TEST_PASSIVE': '1', 'SDL_AUDIODRIVER': 'none'})
        frames, reticle_x = [], []
        for _, label in shots:
            with Image.open(r.shots[label]) as image:
                frames.append(image.crop((131, 105, 341, 150)).tobytes())
                pixels = np.asarray(image.crop((205, 155, 275, 200)))
            red, green, blue = np.moveaxis(pixels, -1, 0)
            _, columns = np.where((green > 100) & (red < 60) & (blue < 55))
            if columns.size:
                reticle_x.append(float(columns.mean()))
        changes = sum(a != b for a, b in zip(frames, frames[1:]))
        updates = {state['now'] for state in r.states if shots[0][0] <= state['t'] <= shots[-1][0]}
        c(len(updates) <= 7 and changes >= 15,
          f'{key} moves the cockpit scenery between simulation updates',
          f'{changes} changed frames across {len(updates)} simulation poses')

        c(len(reticle_x) == len(shots) and np.ptp(reticle_x) <= 1.0,
          f'{key} keeps the main reticle centred during the turn',
          str([round(x, 2) for x in reticle_x]))


@sequence
def torso_servo(c):
    """the player's torso servos (0x100190d0: controller +4 twist / +0x14 pitch, T = 0.2 s x 181 = 36.2 ticks; stepped a frame
    by 0x1003b7e0 in 0x10019310; DOS 0x266e0 / 0x49b80: T 36 in 16.16 degrees): the sinks set the demands c[2] / c[6], the
    twist c[3] and pitch c[7] (view, aim, compass band) follow by frame ticks / T of the gap. At 30 fps DOS advances
    by 6 or 7 whole ticks. '.' held 1 s: the twist lags the demand and goes on easing after release; Keypad 5 held
    0.2 s zeros the demands and the twist and pitch ease toward them. DOSBox YELLSCN1 (ZMBV, 10.4-tick frames): the compass band
    38 -> 50 degrees over ~0.4 s after Period's release (the engine's ramp + servo at those frames: 39.8 -> 51), Keypad 5
    held: 31 -> 22 -> 16 -> 12 -> 9 (0.71 = 1 - 10.4 / 36.2 a frame) to 0; a sub-frame tap (xdotool) is not seen at all"""
    t0 = UP
    hold = [(t0, t0 + 1.0, 'period'), (t0 + 0.5, t0 + 0.8, 'up'), (t0 + 2.5, t0 + 2.7, 'kp5')]
    for ed in ('enhanced', 'dos'):
        r = c.run('_' + ed, secs=t0 + 4, throttle=-9, hold=hold, env={'MW2_SINK_TRACE': '1'}, edition=ed)
        sk = []
        for l in r.out.splitlines():
            if l.startswith('SINK '):
                sk.append(dict((k, float(v.split(',')[0])) for k, v in (kv.split('=') for kv in l.split()[1:])))
        if not sk:
            c(False, '%s: SINK trace' % ed)
            continue
        def at(t):
            return next((d for d in sk if d['t'] >= t), sk[-1])
        rel = at(t0 + 1.05)
        c(rel['twist'] < rel['dtw'] - 3, '%s: at the release the twist lags its demand' % ed, '%.2f / %.2f' % (rel['twist'], rel['dtw']))
        c(abs(at(t0 + 2.4)['twist'] - at(t0 + 2.4)['dtw']) < 0.05 and abs(at(t0 + 2.4)['dtw'] - rel['dtw']) < 1e-3,
          '%s: the demand held after release, the twist eased onto it' % ed, '%.2f / %.2f' % (at(t0 + 2.4)['twist'], at(t0 + 2.4)['dtw']))
        errors = {'twist': [], 'pitch': []}
        for a, b, after in zip(sk, sk[1:], sk[2:]):
            if not t0 + 2.55 <= a['t'] <= t0 + 3.0:
                continue
            # The trace prints the pose after the update with the timestamp at the start of that frame.
            ticks = round(after['t'] * 1000) * 182 // 1000 - round(b['t'] * 1000) * 182 // 1000
            k = 1 - ticks / 36 if ed == 'dos' else 1 - (182.0 / 30) / 36.2
            demand_frame = a if ed == 'dos' else b
            for angle, demand in (('twist', 'dtw'), ('pitch', 'dpi')):
                if abs(a[angle]) > 0.5 and demand_frame[demand] == 0:
                    errors[angle].append(abs(b[angle] - a[angle] * k))
        for angle, minimum in (('twist', 5), ('pitch', 3)):
            residuals = errors[angle]
            c(len(residuals) >= minimum and max(residuals) <= 0.011, '%s: Keypad 5 eases %s by the expected game ticks' % (ed, angle),
              'maximum error %.4f degrees over %d frames' % (max(residuals, default=0), len(residuals)))
        c(abs(at(t0 + 3.9)['twist']) < 0.05 and abs(at(t0 + 3.9)['pitch']) < 0.05, '%s: fully recentred' % ed,
          '%.3f %.3f' % (at(t0 + 3.9)['twist'], at(t0 + 3.9)['pitch']))


@sequence
def jet_fuel_edition(c):
    """the full jet tank c[0x30] by edition: 3Dfx MW2.DLL 0x712 = 1810 ticks (0x10041beb at load, the refill cap 0x1001a63c,
    the Jets bar 0x1001c783), DOS MW2.EXE 0x71c = 1820 (0x4ce84, 0x27c7d, the bar 0x314b9): a Summoner starts with the
    edition's full tank, J burns it, the refill stops at it"""
    for ed, full in (('enhanced', 1810), ('dos', 1820)):
        r = c.run('_' + ed, secs=UP + 9, mech='summoner/smn00std', edition=ed, hold=[(UP, UP + 1, 'j')], dump='/0.5')
        s0 = r.at(UP - 3)
        c(abs(s0['fuel'] - full) < 0.5, '%s: starts with %d ticks' % (ed, full), '%.1f' % s0['fuel'])
        c(r.at(UP + 1.5)['fuel'] < full - 100, '%s: J burns it' % ed, '%.1f' % r.at(UP + 1.5)['fuel'])
        c(r.last['fuel'] <= full + 1e-3, '%s: the refill capped at %d' % (ed, full), '%.1f' % r.last['fuel'])


@sequence
def target_q_twice(c):
    """DAT_1024c8b0 (DOS 0x96290): 0 at the load, cleared by every cycling key (0x1001cca0: t / r / e / f / n), set by
    TARGET_AT_RETICLE (0x1001d870) only as it ends, left by RESET_TARGETTING (0x1001ce80); while it is 0 0x1001d2d0 lets the
    player take only things flagged 0x400 / 0x1000. So a plain structure needs a second q, or a first one after q / Ctrl+t.
    DOSBox SILVSCN1, the reticle on the Airbase Hanger (878 m): q nothing, q "Airbase Hanger", t "Wolf Marauder", q still
    the Marauder, q the hangar, Ctrl+t nothing, q the hangar. Here ORANSCN1's pump station (structure 12) from 93 m"""
    env = {'MW2_START': '89807,2080', 'MW2_START_HEADING': 0}
    keys = [(10, 'q'), (10.5, 'q'), (11, 't'), (11.5, 'q'), (12, 'q'), (12.5, 'ctrl+t'), (13, 'q')]
    r = c.run(secs=13.6, mission='ORANSCN1', env=env, keys=keys, dump='/0.1')
    seq = [(r.at(t + 0.2)['tgt'], r.at(t + 0.2)['thing']) for t, _ in keys]
    c(seq[0] == (-1, -1), 'the first q of the mission: nothing (a plain structure)', str(seq[0]))
    c(seq[1] == (-1, 12), 'the second q: the pump station', str(seq[1]))
    c(seq[2][0] >= 0 and seq[2][1] == -1, 't: a mech', str(seq[2]))
    c(seq[3] == seq[2], 'q after t: still the mech', str(seq[3]))
    c(seq[4] == (-1, 12), 'q again: the pump station', str(seq[4]))
    c(seq[5] == (-1, -1), 'Ctrl+t: none', str(seq[5]))
    c(seq[6] == (-1, 12), 'q after Ctrl+t: the pump station at once', str(seq[6]))


@sequence
def target_things_cycle(c):
    """t cycles the units, then the things 0x1001d2d0 lets the player take with DAT_1024c8b0 cleared - flagged 0x400 /
    0x1000, not 0x800, not destroyed, within 1750 m unless 0x1000 - then round again (0x1001cca0). DOSBox AMY_SCN1: t x 10
    -> Star1-Mech1, Star1-Mech2, Star2-Mech1, Star2-Mech2, four EngagementSpheres (GT flag 0x400; 1.28k / 593 m / 1.72k /
    1.30k), Star1-Mech1, Star1-Mech2; the port: actors 0-3, structures 11-14, actor 0. YELLSCN1's Chem.Plant (flags 0)
    never comes up"""
    keys = [(20 + 0.5 * i, 't') for i in range(10)]
    r = c.run(secs=25.5, mission='AMY_SCN1', keys=keys, dump='/0.1', nostart=True)
    seq = [(r.at(t + 0.2)['tgt'], r.at(t + 0.2)['thing']) for t, _ in keys]
    units = [x[0] for x in seq[:4]]
    things = [x[1] for x in seq[4:8]]
    c(all(u >= 0 for u in units) and len(set(units)) == 4 and all(x[1] == -1 for x in seq[:4]), 'the four mechs first', str(seq[:4]))
    c(things == [11, 12, 13, 14] and all(x[0] == -1 for x in seq[4:8]), 'then the four engagement spheres (flag 0x400)', str(seq[4:8]))
    c(seq[8] == seq[0] and seq[9] == seq[1], 'then round again', str(seq[8:]))


@sequence
def target_lost_no_marker(c):
    """the HUD's marks follow the player's one selector (+0xdc, 0x10022830 / 0x10022960 / 0x100222e0): a unit, a thing or
    a nav point - and nothing when it is empty (0x1000: at the load 0x100237fe, Ctrl+t, a target lost - the upkeep
    0x1001d510 when it is destroyed). DOSBox: nothing marked after a kill (YELLSCN1 tank, Falcon kills), none at the
    start. Taking a unit replaces a selected nav point. YELLSCN1: nothing at the start; n -> the nav's mark; t -> a mech
    (the nav forgotten); the mech destroyed -> no mark (the port had fallen back to the nav)"""
    r = c.run(secs=14, keys=[(10, 'n'), (11, 't')], env={'MW2_KILL_ACTOR': '0,12.5'}, dump='/0.1')
    c(r.at(9.8)['bracket'] == 0 and r.at(9.8)['nav'] == -1, 'nothing marked at the start', 'bracket %d nav %d' % (r.at(9.8)['bracket'], r.at(9.8)['nav']))
    c(r.at(10.5)['bracket'] in (3, 4) and r.at(10.5)['nav'] >= 0, 'n: the nav point marked', 'bracket %d nav %d' % (r.at(10.5)['bracket'], r.at(10.5)['nav']))
    c(r.at(11.5)['tgt'] == 0 and r.at(11.5)['bracket'] in (1, 4), 't: the mech (actor 0)', 'tgt %d bracket %d' % (r.at(11.5)['tgt'], r.at(11.5)['bracket']))
    c(r.at(13.5)['tgt'] == -1 and r.at(13.5)['bracket'] == 0, 'destroyed: no mark, not the nav point\'s', 'tgt %d bracket %d nav %d' % (r.at(13.5)['tgt'], r.at(13.5)['bracket'], r.at(13.5)['nav']))

@sequence
def dos_positional_sound_starts_on_due_update(c):
    """The DOS mixer starts a delayed one-shot at the first eligible update."""
    cadence = list(range(168, 470, 14))
    for label, extra, expected in (('rounded', (), [(252, 246), (280, 269)]),
                                   ('exact', (246, 269), [(246, 246), (269, 269)])):
        ticks = ' '.join(map(str, sorted((*cadence, *extra))))
        r = c.run('_' + label, secs=2, dos_look=True, nostart=True, throttle=0, twist=0,
                  env={'MW2_START': '315212,244208', 'MW2_START_HEADING': '0', 'MW2_TEST_PASSIVE': '1',
                       'MW2_SFX_LOG': '1', 'MW2_TEST_FRAME_TICKS': ticks}, files=full_effects_cfg())
        starts = [(int(tick), int(due)) for tick, due in
                  re.findall(r'^SFXSTART tick (\d+) snd 260 due (\d+)$', r.out, re.M)]
        c(starts == expected, label + ' starts both startup sounds on their first eligible update', str(starts))


@sequence
def camera_listener_sounds(c):
    """positional sounds are heard from the CAMERA (PTR_DAT_1024e1cc position, yaw +0xc with the glance), not from the
    player's mech (0x10032ad0 / 0x10032c10; 3D distance; the vector as the caller makes it - effects 0x10045fca, weapons
    0x10043b59, footsteps / gait 0x1000b370, object loops 0x10032cc0 pass camera - position: their pan is mirrored).
    The chem-plant pipe ~41 m ahead (cockpit_sound_rules): its impacts ~centred; with the view glanced right (Keypad 9,
    +70) they pan hard RIGHT (pan 15 of 127 = +0.77; DOSBox YELLSCN1: LRMs fired straight ahead, glanced right - the
    explosion L 0.095 R 0.435). The in-game menu's sounds are positional at the zero vector (0x10065f6d / 0x100662a9: yaw
    45, not halved): YELLSCN1 heading 158 - pan 111 = -0.75 at 0.80 (DOSBox MECGCLX1 L 0.790 R 0.197); glanced right
    (yaw 228) about centred. The chase view: a restart's MECTURX2 (0x1001ac01) from the camera behind - halved, started
    the camera's distance / 331 m/s late; footsteps late too"""
    settings = full_effects_cfg()
    snd = lambda r: [(float(t), int(i), float(v), float(d) if d else 0.0, float(p) if p else 0.0) for t, i, v, d, p in
                     re.findall(r'SFXLOG (-?[\d.]+) snd (\d+) vol ([\d.]+)(?: delay ([\d.]+))?(?: pan (-?[\d.]+))?', r.out)]
    env = {'MW2_START': '315212,244208', 'MW2_START_HEADING': 0, 'MW2_SFX_LOG': '1'}
    r = c.run(secs=UP + 6, env=env, keys=[(UP - 0.3, 'q'), (UP, 'q'), (UP + 0.3, 'backslash')],
              hold=pulses(UP + 1, UP + 2, 'space', 1.0, 0.1) + [(UP + 2.5, UP + 6, 'kp9')] + pulses(UP + 3.5, UP + 5, 'space', 1.0, 0.1),
              files=settings)
    s = snd(r)
    imp = lambda t0, t1: [x for x in s if x[3] > 0 and t0 < x[0] < t1 and x[1] == 239]   # the lasers' impact effect sound
    a, b = imp(UP + 0.9, UP + 1.5), imp(UP + 3.4, UP + 4.2)
    c(a and all(abs(x[4]) <= 0.1 for x in a), 'impacts straight ahead: about centred', str(a[:3]))
    c(b and all(x[4] >= 0.7 and x[2] < 0.42 for x in b), 'glanced right: the impacts pan right (mirrored), halved', str(b[:3]))
    c(r.at(UP + 3.0)['cam_yaw'] - r.at(UP + 3.0)['heading'] > 60, 'the glance turned the camera', 'cam_yaw %.1f heading %.1f' % (r.at(UP + 3.0)['cam_yaw'], r.at(UP + 3.0)['heading']))
    r = c.run('_menu', secs=16, keys=[(10, 'esc'), (10.5, 'down'), (11, 'enter'), (11.5, 'esc'), (12, 'esc'),
                                      (13.5, 'esc'), (14, 'down'), (14.5, 'esc')], hold=[(13, 15, 'kp9')], env={'MW2_SFX_LOG': '1'},
              files=settings)
    m = [(x[1], x[2], x[4]) for x in snd(r) if x[1] in (0xdb, 0xe1)]
    c(len(m) == 3 and m[0] == (0xdb, 0.80, -0.75) and m[1] == (0xe1, 0.80, -0.75), 'menu move / page sounds at 0.80, pan 111 (-0.75)', str(m))
    c(len(m) == 3 and m[2][0] == 0xdb and m[2][1] == 0.80 and abs(m[2][2]) <= 0.1, 'glanced right: the menu sound about centred', str(m))
    ext = {'MW2_SFX_LOG': '1', 'MW2_AUTOPILOT': '%g,-9,-999,0,%s,0,0' % (22, os.path.join(OUT, c.name + '_ext', 'final.ppm'))}
    r = c.run('_ext', secs=22, env=ext, keys=[(UP, '3'), (13, 's'), (15, 's')], files=settings)
    s = snd(r)
    tu = [x for x in s if x[1] == 0xf7 and x[0] > 14]
    c(len(tu) == 1 and tu[0][2] == 0.40 and 0.05 < tu[0][3] < 0.15, 'chase view: the restart MECTURX2 halved, ~30 m late (~0.09 s)', str(tu))
    fs = [x for x in s if x[1] == 0xd6 and UP + 1 < x[0] < 13]
    c(fs and all(x[2] == 0.80 and 0.05 < x[3] < 0.15 for x in fs), 'chase view: footsteps 0.80, late by the camera distance', str(fs[:3]))


@sequence
def death_sound_order(c):
    """MECTRDXX 0xf6 (0x1001e6c0's state-4 sound) never plays: the HUD update (0x1001e340 / DOS 0x32c86) returns before it
    in states 4 / 5. The death's sound is the death explosion's (effect 0x0d: 0xf6, the same sample as MECEXPX2), positional,
    halved by camera mode 0 (0x1004643b) - and the camera mode is switched by the player's input handler, which runs before
    the unit updates (0x1000908e / 0x10009093): a weapon death and the 3D editions' self-destruct (case 7, seen first by
    the next frame's handler) explode with the camera already external (0.80); the DOS self-destruct (at once, inside the
    unit update) still in the cockpit (DOSBox YELLSCN1 Ctrl+Alt+x: L 0.394 R 0.356 with the voice)"""
    settings = full_effects_cfg()
    snd = lambda r: [(float(t), int(i), float(v)) for t, i, v in re.findall(r'SFXLOG (-?[\d.]+) snd (\d+) vol ([\d.]+)', r.out)]
    def first_246(r, t0):
        x = [v for t, i, v in snd(r) if i == 0xf6 and t >= t0 - 0.05]
        return x
    r = c.run(secs=14, keys=[(UP, 'ctrl+alt+x')], env={'MW2_SFX_LOG': '1'}, files=settings)
    x = first_246(r, UP)
    c(len(x) == 1 and x[0] == 0.80, 'enhanced self-destruct: one 0xf6 (the explosion), not halved', str(x))
    r = c.run('_dos', secs=14, keys=[(UP, 'ctrl+alt+x')], env={'MW2_SFX_LOG': '1'}, edition='dos', files=settings)
    x = first_246(r, UP)
    c(len(x) == 1 and x[0] == 0.40, 'DOS self-destruct: the explosion halved (still in the cockpit)', str(x))
    c(r.at(UP + 1)['camode'] == 1, 'DOS self-destruct: then the orbit camera', 'camode %d' % r.at(UP + 1)['camode'])
    r = c.run('_hit', secs=13, env={'MW2_TEST_PHIT': '10:3:11:200', 'MW2_SFX_LOG': '1'}, files=settings)
    x = first_246(r, 9.5)
    c(len(x) == 1 and x[0] == 0.80, 'a weapon death: one 0xf6 (the explosion), not halved', str(x))



@sequence
def scrub_3dfx_alpha(c):
    """RENDERER = 3DFX: the scrub billboards' bank-0 bitmaps are ARGB4444 in the 3Dfx archive (TAN_RK's clear texels are
    0x0fff - teal when read as RGB555). The 3Dfx engine stores no format: Texus reads a CEL as ARGB1555 (0xb) for a
    polygon drawn without flag 2, ARGB4444 (0xc) with it (0x10067240, 0x10066a30), and the billboard always draws with
    flag 2 (0x1002a8e0 -> 0x1002c880 param_8 = 1), alpha-blended. TNJ1: no teal squares on the ground"""
    r = c.run(secs=1.5, mission='TNJ1SCN1', nostart=True, shots=[(1, 'scrub')], size='640x400', look3dfx=True)
    s = r.at(1)
    c(s.get('billboards') == 234, 'TNJ1 (3Dfx): 234 scrub billboards', 'billboards %s' % s.get('billboards'))
    teal = count_px(r.shots.get('scrub'), lambda R, G, B: (B > R + 50) & (G > R + 40) & (B > 100) & (G > 100), (0, 0.45, 1, 0.8))
    c(0 <= teal < 30, 'no teal-bordered squares (the clear texels transparent)', 'teal px %d (the RGB555 reading: ~1400)' % teal)


@sequence
def titanium_textures_off_shade(c):
    """TEXTURES TITANIUM with OBJECT TEXTURES off (MW2SND.CFG +0x14 = 0): the textured kinds 5-7 take the branch of
    kind 2 (mercsw 0x1001b466 for types 0x2000 / 0x5000-0x7000): an object whose type is in the switch mask 0x1009e9a8
    becomes kind 1 - ramp (w >> 8) & 0xf, intensity 0xa0 for a mech (type 0x100) / class 0x50, else 0xd0, the flat shade
    of 0x1002f5e3, unlit (0x1001b47a..0x1001b4f3) - not its texture's average colour. CYANSCN1 from behind the mech
    (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    snd = bytearray(open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb').read())
    snd[0x14:0x18] = b'\0\0\0\0'
    shots = [(2.5, 'view')]
    env = titanium_chase_env('titanium_textures_off_shade', tdir, 3)
    env['MW2_DEBUG_TISHADE'] = '1'
    r = c.run(secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, env=env, files={'MW2SND.CFG': bytes(snd)})
    env2 = titanium_chase_env('titanium_textures_off_shade_on', tdir, 3)
    env2['MW2_DEBUG_TISHADE'] = '1'
    o = c.run('_on', secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, env=env2)
    m = re.findall(r'^titanium: (\d+) textured polygons as the kind 1 shade', r.out, re.M)
    mo = re.findall(r'^titanium: (\d+) textured polygons as the kind 1 shade', o.out, re.M)
    c(m and int(m[-1]) > 100, 'OBJECT off: the mech\'s textured polygons drawn as the kind 1 shade', 'lines %s' % m[-1:])
    c(not mo or int(mo[-1]) == 0, 'OBJECT on: none', 'lines %s' % mo[-1:])
    box = (0.35, 0.45, 0.65, 0.85)
    d = mean_diff(r.shots.get('view'), o.shots.get('view'), box=box)
    c(d > 5, 'the mech drawn differently (flat shade, not the textures)', 'mean diff %.1f' % d)
    c.note('shade polygons %s; mech box mean diff %.1f' % (m[-1:] , d))


@sequence
def textures_off_by_class(c):
    """OBJECT TEXTURES off (MW2SND.CFG +0x14 = 0) in the 3D editions: an object of type 0x100 / 0x200 / class 0x50 (the
    mech: the actor layer's type 0) flat in its texture's average (0x1002a768, 0x1002d330). The switch class reaches the
    shader as -class; it was rounded toward zero (int(-1 + 0.5) = 0), so class 1 never switched and class 2 was read as 1.
    CYANSCN1 from behind the mech, against OBJECT on"""
    snd = bytearray(open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb').read())
    snd[0x14:0x18] = b'\0\0\0\0'
    shots = [(2.5, 'view')]
    ap = lambda n: {'MW2_AUTOPILOT': '3,0,-999,0,%s,0,0' % os.path.join(OUT, n, 'final.ppm')}
    r = c.run(secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, env=ap('textures_off_by_class'),
              files={'MW2SND.CFG': bytes(snd)})
    o = c.run('_on', secs=3, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, env=ap('textures_off_by_class_on'))
    d = mean_diff(r.shots.get('view'), o.shots.get('view'), box=(0.35, 0.45, 0.65, 0.85))
    sky = mean_diff(r.shots.get('view'), o.shots.get('view'), box=(0, 0, 1, 0.3))
    c(d > 1.5, 'OBJECT off: the mech flat (its textures\' averages; 0.0 with the old rounding)', 'mech box mean diff %.1f' % d)
    c.note('mech box mean diff %.1f, sky %.1f' % (d, sky))


@sequence
def titanium_ppc_card_pool(c):
    """TEXTURES TITANIUM: the PPC / gauss cards from the Titanium archive's own MW2_SHT1 pool - mercsw's projectile maker
    takes the first free pool entry of the weapon's kind for every kind (0x1006ca96..0x1006cac3), the 16-bit engine has
    only its own archive: PPCSHOT1 0x3520 / GAS0_0 0x35a0 -> Titanium bank-0 slots 0x52 / 0x5a (the 3D pool: 0x0b /
    0x0d), drawn by mercsw's billboard 0x1004ef4c: its mode-0 corners / UVs and the vertex colour 0xc8 (texels x 200 / 255).
    A Warhawk (4 ER PPC) firing, CYANSCN1 (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    env = titanium_chase_env('titanium_ppc_card_pool', tdir, 4)
    env['MW2_AUTOPILOT'] = env['MW2_AUTOPILOT'].replace(',0,-999,0,', ',0,-999,1,')
    r = c.run(secs=4, throttle=0, nostart=True, mission='CYANSCN1', mech='warhawk/whk00std', shots=[(2.6, 'ppc')], env=env)
    m = re.search(r'titanium: cards PPC slot 0x(\w+) half (\d+), gauss slot 0x(\w+) half (\d+)', r.out)
    c(m is not None and (m.group(1), m.group(3)) == ('52', '5a'), 'the Titanium pool\'s cards: PPC 0x52, gauss 0x5a', m.group(0) if m else r.out[-300:])
    c('titanium: card drawn from the Titanium pool, bank 0 slot 0x52, billboard 0x1004ef4c tint 0xc8' in r.out,
      'a PPC shot drawn with the Titanium card, its billboard and 0xc8 tint (0x1004f33a)', r.out[-300:])


@sequence
def tod_start_3d_fresh_load(c):
    """the 3D editions' start for INIT +8 = 1570 (CHED, TEAL: radio slot 1 +13) and 6750 (RED_, TAUP: the Glide GrState
    +8): 0, night (slot 8), as a freshly loaded MW2.DLL holds it - and every mission of a play session is a fresh load:
    SimMain (0x10008850) runs its loop while DAT_1024ac64 < 3 and nothing ever sets DAT_1024ac64 back (0 in the file;
    only = 3 / + 1 / + 2 / + 0x29a), so the host must load the DLL again for the next mission"""
    for scene in ('CHEDSCN1', 'TEALSCN1', 'RED_SCN1', 'TAUPSCN1'):
        r = c.run('_' + scene, secs=0.3, mission=scene, nostart=True, env={'MW2_DEBUG_HUDPAL': '1'})
        m = re.search(r'hud palette: \w+ slot (\d+) \(\w+\) start (-?\d+)', r.out)
        c(m is not None and int(m.group(1)) == 8 and int(m.group(2)) == 0, scene + ': start 0, night (slot 8)',
          m.group(0) if m else 'no line')


@sequence
def jets_while_turning(c):
    """the jets firing with the leg input +0xc not 0 (engine 0x100196cc..0x10019711): no lift (vertical acceleration 0,
    -g while rising) and no directional thrust - the turn is input / 1024 x 90 x 2 (0x1001a180, 0x102473d4) with no speed
    term while fuel is left, 0 with the jets held on an empty tank. DOSBox HEIDSCN1 (its own player record HEIDUSER: a
    Nova with jets), standing: Left 1 s turns 79 deg, J + Left 1 s 158 deg with the kph readout 0 and the altitude
    ladder unmoved; J alone climbs (27 / 46 kph). Here a Summoner, ORANSCN1, standing: left arrow alone ~90 deg/s; J +
    left ~180 deg/s on the ground; J alone climbs; J + left while rising: -g as with the jets off"""
    hold = [(UP, UP + 2, 'left'), (UP + 4, UP + 6, 'j'), (UP + 4, UP + 6, 'left'), (UP + 8, UP + 9, 'j'),
            (UP + 9, UP + 11, 'j'), (UP + 9, UP + 11, 'left')]
    r = c.run(secs=UP + 13, mission='ORANSCN1', mech='summoner/smn00std', hold=hold, dump='/0.1')
    def rate(t0, t1):
        d = r.at(t1)['heading'] - r.at(t0)['heading']
        d = (d + 180) % 360 - 180
        return abs(d) / (t1 - t0)
    g0 = r.at(UP - 0.5)['y']
    w, j = rate(UP + 0.5, UP + 1.5), rate(UP + 4.5, UP + 5.5)
    c(80 < w < 95, 'the legs alone: ~90 deg/s', '%.1f' % w)
    c(170 < j < 185, 'jets + legs: doubled, ~180 deg/s', '%.1f' % j)
    c(max(s['y'] for s in r.span(UP + 4, UP + 6.5)) - g0 < 5, 'jets + legs: no lift', '%+.0f cm' % (max(s['y'] for s in r.span(UP + 4, UP + 6.5)) - g0))
    top = r.at(UP + 9)['y']
    c(top - g0 > 200, 'J alone climbs', '%+.0f cm' % (top - g0))
    v0, v1 = r.at(UP + 9.2)['vy'], r.at(UP + 9.7)['vy']
    f0, f1 = r.at(UP + 11.2)['vy'], r.at(UP + 11.7)['vy']   # released, still rising: the planet's -g (ORANSCN1 0.6 g)
    c(v1 < v0 and abs((v1 - v0) - (f1 - f0)) < 0.05, 'then J + legs while rising: -g as with the jets off (no lift)',
      'vy %.2f -> %.2f, released %.2f -> %.2f' % (v0, v1, f0, f1))


@sequence
def directional_jets_steer_in_flight(c):
    hold = [(0.5, 1.7, 'j'), (1.7, 4.5, 'home'), (2.5, 3.1, 'left')]
    r = c.run(secs=5, nostart=True, dos_look=True, mission='ORANSCN1', mech='summoner/smn00std',
              hold=hold, dump='/0.1')
    if not c(r.states, 'flight state recorded'):
        return
    before, turning, after = (r.at(t) for t in (2.4, 3.1, 3.8))
    c(turning['y'] > turning['gnd'] + 200 and abs(turning['heading'] - before['heading']) > 35,
      'the mech rotates while the directional jets are firing in the air')
    c(abs(turning['x'] - before['x']) <= 10 and abs(turning['z'] - before['z']) > 150,
      'turn input suppresses thrust and preserves world-space momentum')
    c(abs(after['x'] - turning['x']) > 150,
      'directional thrust resumes when turn input ends, while the legs are still rotating')


@sequence
def jet_refill_dos_rule(c):
    """DOS 0x27c63 refills one quarter of the frame's whole ticks, rounded down.
    A 30 Hz game update refills one fuel tick at both 30 and 120 Hz display rates.
    The Enhanced edition refills a continuous quarter of the elapsed ticks."""
    for ed, per_s in (('enhanced', 45.5), ('dos', 30.0)):
        r = c.run('_' + ed, secs=UP + 9, mech='summoner/smn00std', edition=ed, hold=[(UP, UP + 2, 'j')], dump='/0.5')
        a, b = r.at(UP + 4)['fuel'], r.at(UP + 8)['fuel']
        k = (b - a) / 4.0
        c(abs(k - per_s) < 1.0, '%s: refills %.1f a second' % (ed, per_s), '%.1f -> %.1f: %.2f/s' % (a, b, k))
    r = c.run('_dos_120', secs=4, mech='summoner/smn00std', edition='dos', nostart=True,
              env={'MW2_TEST_FPS': 120}, hold=[(0.5, 1.5, 'j')], dump='/0.25')
    a, b = r.at(2).get('fuel', -1), r.at(3.75).get('fuel', -1)
    c(0 <= a < 1820 and abs((b - a) - 1.75 * 30) <= 1,
      'DOS at 120 fps: refills one fuel tick per 30 Hz game update',
      '%d -> %d' % (a, b))


@sequence
def target_cycle_unit_rules(c):
    """the unit side of the player's target checks (0x1001d050): a unit powered down (+0x14 bit 0x10: shut down, or
    resting / held by a node) is refused while DAT_1024c8b0 is 0 - after t / r / e / f; the team test is only e's / f's.
    DOSBox YELLSCN1 t x 6 from 22 s: Falcon Nova 1.11k, Falcon Jenner 1.02k, Falcon Firemoth 1.01k, round again - the
    resting Firemoth (table 2, 1.40 km) never (the dropship gone by then); a q on it with the reticle held there: refused
    by the first q (DAT_1024c8b0 0), taken by the second"""
    keys = [(22 + 0.5 * i, 't') for i in range(6)]
    r = c.run(secs=25.2, keys=keys, dump='/0.1', nostart=True)
    seq = [(r.at(t + 0.2)['tgt'], r.at(t + 0.2)['thing']) for t, _ in keys]
    c([x[0] for x in seq] == [0, 2, 3, 0, 2, 3] and all(x[1] == -1 for x in seq), 't: Nova, Jenner, Firemoth, round again (not the resting actor 1)', str(seq))
    # The 300 m staging can wake this actor. Hold the power state the selector test is meant to exercise.
    r = c.run('_q', secs=4, keys=[(2, 'q'), (2.5, 'q'), (3, 't')], dump='/0.1', nostart=True,
              env={'MW2_TEST_AIM': '1,30000,0', 'MW2_TEST_APOWER': '1.9:1:0'})
    a, b, t = r.at(2.2)['tgt'], r.at(2.7)['tgt'], r.at(3.2)['tgt']
    c(a == -1 and b == 1, 'q on the resting Firemoth: refused, then taken by the second q', '%d %d' % (a, b))
    c(t != 1 and t >= 0, 't from it: on to the next live unit', str(t))


@sequence
def cockpit_input_map_uses_game_target_rules(c):
    """Configurable cockpit controls use the same selector as GAMEKEY.MAP."""
    bindings = (
        ('advance_nav', 'n', 'N'), ('previous_target', 'r', 'R'),
        ('advance_target', 't', 'T'), ('nearest_enemy', 'e', 'E'),
        ('target_friendly', 'f', 'F'), ('advance_nav', 'n', 'N'),
        ('reset_target', 'z', 'Z'),
    )
    game_map = b'RESET_TARGETTING z\nNEXT_NAVPOINT n\nPREV_TARGET r\nNEXT_TARGET t\nTARGET_NEAREST_ENEMY e\nTARGET_FRIENDLY f\n'
    input_map = ''.join(f'{action} {{\n\t+ keyboard\t{key}\n}}\n'
                        for action, _, key in dict.fromkeys(bindings)).encode('ascii')
    keys = [(22 + i * 0.5, key) for i, (_, key, _) in enumerate(bindings)]
    args = dict(secs=25.8, mission='YELLSCN1', dos_look=True, nostart=True, throttle=0,
                dump='/0.1', env={'SDL_AUDIODRIVER': 'none'})
    control = c.run('_gamekey', **args, keys=keys,
                    files={'GAMEKEY.MAP': game_map, 'INPUT.MAP': b'weapon_fire {\n+ keyboard Space\n}\n'})
    mapped = c.run('_input', **args, hold=[(t, t + 0.17, key) for t, key in keys],
                   files={'GAMEKEY.MAP': b'MAIN_MENU Esc\n', 'INPUT.MAP': input_map})
    c(control.at(22.2)['nav'] >= 0 and control.at(22.7)['tgt'] >= 0 and control.at(24.7)['nav'] >= 0,
      'the keyboard replay selects both a unit and a waypoint')
    for (action, _, _), (t, _) in zip(bindings, keys):
        expected = tuple(control.at(t + 0.2)[k] for k in ('tgt', 'thing', 'nav'))
        actual = tuple(mapped.at(t + 0.2)[k] for k in ('tgt', 'thing', 'nav'))
        c(actual == expected, f'{action} leaves the same selector state', f'{actual} vs {expected}')


@sequence
def dos_target_viewer_elevation(c):
    """DOS 0x3017a displays the range from 0x2ab60, which includes target elevation."""
    r = c.run(secs=3, dos_look=True, nostart=True, dump='/0.1', mech='nova/nva00std',
              env={'MW2_TEST_TARGET': '0', 'MW2_TEST_DROP': '2:0:3000:4000:0:0'})
    st = r.at(2.1)
    expected = math.hypot(st['tgt_range'], st['a_y'] - st['y'])
    c(st['tgt'] == 0 and expected > st['tgt_range'] + 1000, 'the selected mech is well above the player',
      'horizontal %d, slant %.0f' % (st['tgt_range'], expected))
    c(abs(st['viewer_range'] - expected) <= 10, 'the viewer displays slant range',
      'displayed %d, expected %.0f' % (st['viewer_range'], expected))

    nav_run = c.run('_nav', secs=1.2, dos_look=True, nostart=True, keys=[(0.4, 'n')], dump='/0.1',
                    env={'MW2_START': '360067,347177,40000', 'MW2_DEBUG_NAVS': '1'})
    st = nav_run.at(0.6)
    nav = re.search(r"^nav %d \S+ '[^']*' (-?\d+) (-?\d+) (-?\d+) shown" % st['nav'], nav_run.out, re.M)
    if c(nav is not None, 'a nav point is selected from above the terrain'):
        x, y, z = (int(v) for v in nav.groups())
        horizontal = math.hypot(x - st['x'], z - st['z'])
        expected = math.hypot(horizontal, y - st['y'] - 550)
        c(expected > horizontal + 1000 and abs(st['viewer_range'] - expected) <= 100,
          'the viewer includes the elevation of a selected nav point', 'displayed %d, expected %.0f' %
          (st['viewer_range'], expected))


@sequence
def target_enemy_friendly_sides(c):
    """e (0x1001db60: the nearest of the 0x40008 walk - alliance 1 only; none or beyond 1750 m: the old selector back) and
    f (0x1001db20(1): one step of the 0x20008 walk - the player's side only - not the nearest; none: no target).
    DOSBox TNJ1SCN1 (the neutral Instructor, the resting Timber Wolf): e nothing, f nothing, t the Instructor, e still
    the Instructor, f nothing"""
    keys = [(20, 'e'), (21, 'f'), (22, 't'), (23, 'e'), (24, 'f')]
    r = c.run(secs=24.6, mission='TNJ1SCN1', keys=keys, dump='/0.1')
    seq = [r.at(t + 0.3)['tgt'] for t, _ in keys]
    c(seq == [-1, -1, 1, 1, -1], 'e -, f -, t Instructor, e keeps it, f clears', str(seq))



@sequence
def glance_own_sounds_eye(c):
    """the cockpit camera (the sounds' listener) sits at the eye node: 0x1002e0f0 -> 0x1002eb50 on the EYEO object's world
    matrix (+0x3c) with (0, controller +0xc4, 0); a glance only adds yaw / pitch (0x1002e750; DOS 0x395d0 / 0x39c50) - no
    other pivot. So the player's own near sounds pan by where that eye sits against the unit position (+0x50): the Mad
    Dog's eye is ~2 m BEHIND it, the Timber Wolf's ~2.4 m ahead. DOSBox YELLSCN1 (its player is a Mad Dog), walking at
    throttle 5: footsteps (camera - unit, 0x1000b370) centred; Keypad 9 (PageUp) held: right (R / (L + R) 0.62-0.67),
    Keypad 7 (Home): left (0.32-0.38); a restart's MECTURX2 (unit - camera, 0x1001ac01) under Keypad 9: left, Keypad 7:
    right. The Timber Wolf the other way round"""
    snd = lambda r: [(float(t), int(i), float(p) if p else 0.0) for t, i, v, d, p in
                     re.findall(r'SFXLOG (-?[\d.]+) snd (\d+) vol ([\d.]+)(?: delay ([\d.]+))?(?: pan (-?[\d.]+))?', r.out)]
    for mech, sign in (('maddog/mdg00std', 1), ('timbrwlf/tbr00std', -1)):
        nm = mech.split('/')[0]
        for g, gs in (('kp9', 1), ('kp7', -1)):
            r = c.run('_%s_%s' % (nm, g), secs=UP + 8, mech=mech, env={'MW2_SFX_LOG': '1'}, keys=[(UP, '5')], hold=[(UP + 3, UP + 7, g)])
            s = snd(r)
            fs0 = [x[2] for x in s if x[1] in (214, 215, 216, 217) and x[0] < UP + 3]
            fs = [x[2] for x in s if x[1] in (214, 215, 216, 217) and UP + 3.3 < x[0] < UP + 7]
            c(fs0 and all(abs(p) <= 0.1 for p in fs0), '%s: footsteps centred without a glance' % nm, str(fs0[:3]))
            c(fs and all(p * sign * gs > 0.5 for p in fs), '%s %s: footsteps pan %s' % (nm, g, 'right' if sign * gs > 0 else 'left'), str(fs[:3]))
        r = c.run('_%s_restart' % nm, secs=UP + 10, mech=mech, env={'MW2_SFX_LOG': '1'}, keys=[(UP, 's'), (UP + 4, 'ctrl+s')], hold=[(UP + 3, UP + 9, 'kp9')])
        tu = [x[2] for x in snd(r) if x[1] == 0xf7 and x[0] > UP + 3.5]
        c(len(tu) == 1 and tu[0] * sign < -0.5, '%s kp9: the restart MECTURX2 pans %s' % (nm, 'left' if sign > 0 else 'right'), str(tu))


@sequence
def blkx_without_blk(c):
    """BLKX (0x10024e90) only stores a pending placement; the next BLK processed (0x10024ba0) takes it and resets it, and
    INCL (0x10042c60 -> 0x1003de10) processes the included record at once. PINKSCN1's last chunks are a BLKX (yaw 90, offset
    354960 0 410427) and a second INCL of pinkscri - a record with no BLK (its 9 OBJ are the SCRG scrub patch): nothing
    takes the BLKX, so the record is neither turned nor moved, and its patch is placed at the camera's grid point
    (0x10011570, absolute). The port had moved it 355 / 410 km away - no scrub in PINKSCN1; DOSBox PINKSCN1: scrub
    rocks all round the start"""
    r = c.run(secs=3, mission='PINKSCN1', nostart=True, mech=None, env={'MW2_STATE_DUMP': '1'})
    m = re.findall(r'^SCRG now=\d+ at (-?\d+),(-?\d+) piece (-?\d+),(-?\d+)', r.out, re.M)
    c(m and all(abs(int(a) - int(x)) < 20000 and abs(int(b) - int(z)) < 20000 for a, b, x, z in m),
      'the scrub patch at the camera grid point (not moved by the BLKX)', str(m[:2]))



@sequence
def cold_crescent_door_radar(c):
    """Both doors are near the observer and have no radar flag."""
    r = c.run(secs=1.2, mission='CYANSCN1', dos_look=True, nostart=True, throttle=0, twist=0,
              env={'MW2_START': '-233500,145000,200', 'MW2_RADAR_LOG': 1})
    blips = re.findall(r'^RADAR t=[\d.]+ units (\d+) things (\d+)', r.out, re.M)
    c(blips and all(pair == ('3', '1') for pair in blips), 'the two doors add no blips', str(blips))


@sequence
def silent_thunder_helicopter_debris(c):
    """The destroyed helicopter's dummy root positions five large fragments at the flying wreck."""
    for dos in (False, True):
        settings = bytearray(60)
        struct.pack_into('<i', settings, 0x24, 1)  # Chunky Explosions
        r = c.run('_dos' if dos else '_enhanced', secs=1.2, mission='PINKSCN1', dos_look=dos, nostart=True,
                  files={'MW2SND.CFG': settings}, throttle=0, twist=0,
                  env={'MW2_TEST_BLD_KILL': '0.9:36', 'MW2_DEBRIS_TRACE': 2})
        debris = re.search(r'^debris 1\.0s: (\d+) pieces \(5 world\)', r.out, re.M)
        c(debris and int(debris[1]) > 5, 'the five wreck meshes appear alongside the small debris')
        positions = [tuple(map(int, p)) for p in re.findall(r'kind 3 at (-?\d+) (-?\d+) (-?\d+)', r.out)]
        c(len(positions) == 5 and all(x > 100000 and y > 500 and z > 40000 for x, y, z in positions),
          'the large fragments start near the moving helicopter', str(positions))


@sequence
def radar_blip_rules(c):
    """the radar's blips (0x10003960): units but the player with +0x14 & 0x1400 and none of 0x4816 - destroyed (2 / 4) or
    powered down (0x10: shut down, resting / held by a node) are not shown - and the things with flags & 0x1400 (the
    dropships, gunships, spheres, MARO's patrol and hover cars) and none of 0x1e, by side (0x10019040 / 0x10019060).
    DOSBox MAROSCN1 (direct launch): no red blips in the first 30 s - the resting Falcon Nova / Mad Dog at 480 / 590 m are
    not shown - and green blips for the moving cars; the port had shown every armed unit and no things"""
    r = c.run(secs=12, mission='MAROSCN1', mech=None, env={'MW2_RADAR_LOG': '1'})
    m = [(float(t), int(u), int(b)) for t, u, b in re.findall(r'^RADAR t=([\d.]+) units (\d+) things (\d+)', r.out, re.M)]
    c(m and all(u == 1 for t, u, b in m), 'units: only the moving hover limo (the resting enemies hidden)', str(m[:3]))
    c(m and all(b == 6 for t, u, b in m if t < 10), 'things: the six cars (flags 0x400)', str(m[:3]))


@sequence
def bank1_texture_frames(c):
    """the bank-1 frame groups (0x1002cf10 / 0x1002d060 / 0x1002ce50): BMPJ cels gather in the current group until a BMID,
    every BMID takes that group - MAROMAP1's run a9fir201..217 serves 0x9b..0x9f (BSEC rates 10..18 ticks) - frame 0
    first, then a frame every rate ticks, round the group. The port had kept only the first BMID of a run (with the
    run's LAST cel) and drew 0x9c..0x9f untextured: MARO's FIR1_3 (0x8f9e) a grey card, SMO2_2 (0x8fb6) too; 34 such
    slots in every mission's map (fires, smoke, flags). DOSBox MAROSCN1: the fire changes shape shot to shot"""
    r = c.run(secs=3.2, mission='MAROSCN1', mech=None, nostart=True, env={'MW2_ANIM_LOG': '0x9e'})
    a = [(float(t), int(f), int(n), int(rt)) for t, f, n, rt in re.findall(r'^ANIM t=([\d.]+) slot 0x9e frame (\d+) of (\d+) rate (\d+)', r.out, re.M)]
    c(a and all(n == 17 and rt == 16 for t, f, n, rt in a), 'slot 0x9e: 17 frames, 16 ticks each', str(a[:2]))
    c(len(set(f for t, f, n, rt in a)) == 17, 'every frame shown in 3 s (17 x 16 ticks = 1.5 s a round)', str(sorted(set(f for t, f, n, rt in a))))
    c(a and all(f == int(t * 182 / 16 + 1e-6) % 17 or f == (int(t * 182 / 16) - 1) % 17 for t, f, n, rt in a),
      'frame = (ticks / 16) mod 17 from the mission start', str(a[:4]))


TNJ1_NAVS = {1: (-14863, 46816, 3000), 2: (3436, 65623, 3000), 3: (16733, 46814, 3000), 4: (-688, 21962, 2000)}   # x, z, radius (cm)


@sequence
def autopilot_nav_to_nav_and_voice_queue(c):
    """user (2026-10-20): "disabling autopilot puts throttle to 0 - stopped ... you want it to hit nav a, then go to b on
    its own. no stopping" and "I don't hear the autopilot engage / disable until after all of the instructor audio plays".
    Engine 0x10015c00: on arrival - the selected nav's horizontal distance (+0xc0) under its radius (NAVP +0x10, TNJ1 30 m,
    no 60 m minimum) - the selector steps to the next nav (0x1001dac0) and the autopilot walks on at the pilot's throttle;
    only past the last nav is it off with the throttle 0. DOSBox TNJ1: Nav Alpha -> Beta and Gamma -> Delta at 150-165 kph
    without a stop. The voice: "Autopilot" (65) "engaged" (80) is an ordinary queued message (0x10031870 -> 0x10031150,
    priority -1: voice 65 has no record in 0x1024e6a8), and mission radio (0x100318c0, priority 0x50) is put ahead of it,
    also radio queued after the key - DOSBox TNJ1: a during trn1_01S, "Autopilot engaged" after trn1_02S and trn1_03S"""
    r = c.run(secs=92, keys=[(UP, '0'), (UP + 0.5, 'a')], mission='TNJ1SCN1', dump='/0.1',
              env={'MW2_CD_DIR': DISC, 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_RADIO_TRACE': '1',
                   'MW2_TEST_PASSIVE': '1'})
    seq, sw = [], []
    for p, q in zip(r.states, r.states[1:]):
        if q['nav'] != p['nav'] and q['nav'] >= 0:
            seq.append(q['nav'])
            if p['nav'] in TNJ1_NAVS:
                x, z, rad = TNJ1_NAVS[p['nav']]
                sw.append((p['nav'], math.hypot(q['x'] - x, q['z'] - z), rad))
    c(seq[:4] == [1, 2, 3, 4], 'Alpha, Beta, Gamma, Delta in turn', str(seq))
    t4 = next((s['t'] for s in r.states if s['nav'] == 4), None)
    run_ = [s for s in r.states if UP + 1 <= s['t'] <= (t4 or 0)]
    c(run_ and all(s['autopilot'] == 1 and s['throttle'] > 0.9 for s in run_), 'never stops or disengages at Alpha, Beta, Gamma',
      str(sorted(set((s['autopilot'], round(s['throttle'], 2)) for s in run_))))
    c(len(sw) >= 3 and all(d < rad + 400 for n, d, rad in sw), 'each nav taken within its own radius (+ one 0.1 s step)',
      ' '.join('%d:%.0fm' % (n, d / 100) for n, d, rad in sw))
    v = [(t, i) for t, i in voice_plays(r) if i in (65, 80)]
    radio = [(float(t), int(n)) for n, t in re.findall(r'radio node (\d+) at (\d+) ms', r.out)]
    pcm = [float(t) * 1000.0 for t in re.findall(r'SFXLOG (-?[\d.]+) pcm \d+ vol [\d.]+ voice', r.out)]
    c(v[:2] and [i for t, i in v[:2]] == [65, 80], '"Autopilot" "engaged" said', str(v))
    if v:
        t65 = v[0][0]
        after_key = [t for t, n in radio if UP * 1000 < t < t65]
        c(after_key, 'radio queued after the key (nav arrivals) ...', str(radio))
        c(pcm and t65 > max(pcm), '... and every radio line queued before the voice plays first', 'voice %.0f, radio starts %s' % (t65, pcm))


@sequence
def autopilot_last_nav_and_visited(c):
    """engine 0x10015c00: the autopilot goes to the nav in the selector; arriving at the LAST nav (the step wraps to a lower
    index, 0x10015d4d) turns it off silently with the throttle 0 and nothing selected - DOSBox TNJ1 n x 4 (Nav Delta), 0, a:
    AUTOPILOT and the nav gone on arrival, 165 -> 0 kph. The step to the next nav does not skip visited ones (only the first
    pick, with nothing selected, steps past flag 0x20): with Beta already visited, Alpha -> Beta. All visited: the
    autopilot engages (HUD "AUTOPILOT") but has no nav - no steering, the throttle kept; a leg turn disengages it and the
    throttle stays (0x1001a4dc: only +0xbc cleared; DOSBox TNJ1 Left: 163-165 kph after)"""
    r = c.run(secs=30, keys=[(UP, 'n'), (UP + 0.3, 'n'), (UP + 0.6, 'n'), (UP + 0.9, 'n'), (UP + 1.2, '0'), (UP + 1.5, 'a')],
              mission='TNJ1SCN1', dump='/0.1')
    on = [s for s in r.states if s['autopilot'] == 1]
    c(on and all(s['nav'] == 4 for s in on), 'straight to the selected Nav Delta', str(sorted(set(s['nav'] for s in on))))
    off = next((s for s in r.states if s['t'] > UP + 2 and s['autopilot'] == 0), None)
    c(off is not None and off['nav'] == -1 and off['throttle'] == 0, 'off at Delta, throttle 0, nothing selected', str(off and (off['nav'], off['throttle'])))
    if off:
        x, z, rad = TNJ1_NAVS[4]
        c(math.hypot(off['x'] - x, off['z'] - z) < rad + 400, 'within Delta\'s 20 m', '%.0f m' % (math.hypot(off['x'] - x, off['z'] - z) / 100))
        c(r.at(off['t'] + 4)['kmh'] < 1, 'stopped')
    c(r.msg_time('Autopilot disengaged') is None, 'silently')
    r = c.run('_visited', secs=30, keys=[(UP, '0'), (UP + 0.5, 'a')], mission='TNJ1SCN1', dump='/0.1', env={'MW2_TEST_NAVSEEN': '2'})
    seq = [q['nav'] for p, q in zip(r.states, r.states[1:]) if q['nav'] != p['nav']]
    c(seq[:2] == [1, 2], 'Alpha, then the visited Beta (not skipped to Gamma)', str(seq))
    r = c.run('_allseen', secs=UP + 7, keys=[(UP, '0'), (UP + 0.5, 'a')], hold=[(UP + 4, UP + 4.3, 'left')], mission='TNJ1SCN1',
              dump='/0.1', env={'MW2_TEST_NAVSEEN': '1,2,3,4', 'MW2_START': '655,31181', 'MW2_START_HEADING': -40})   # open ground on the way to Alpha (not the compound)
    a, b = r.at(UP + 1), r.at(UP + 3.9)
    c(a['autopilot'] == 1 and b['autopilot'] == 1 and b['nav'] == -1, 'engaged with no nav', '%d %d nav %d' % (a['autopilot'], b['autopilot'], b['nav']))
    c(abs(a['heading'] - b['heading']) < 0.5 and b['throttle'] > 0.9, 'no steering, throttle kept', '%.1f -> %.1f thr %.2f' % (a['heading'], b['heading'], b['throttle']))
    e = r.at(UP + 6)
    c(e['autopilot'] == 0 and e['throttle'] > 0.9 and e['kmh'] > 80, 'a turn disengages it; the throttle stays', 'ap %d thr %.2f kmh %.0f' % (e['autopilot'], e['throttle'], e['kmh']))


@sequence
def system_keys_text_input(c):
    """port (macOS keys, 2026-10-20 report): SDL text input is off in the simulation (on macOS it sent z + arrows into the
    press-and-hold accent picker); the system's shortcuts (Mission Control's Ctrl+arrows) are switched off while the
    mission is played in front and back on in the MAIN MENU, while paused and at exit; system_shortcuts=allow keeps them
    (the switch is macOS only, the state is logged on every system)"""
    keys = [(10, 'esc'), (11, 'esc'), (12, 'alt+p'), (13.5, 'p')]
    r = c.run(secs=15, keys=keys, hold=[(UP - 1, UP, 'z'), (UP - 0.5, UP, 'left')])   # (the offscreen window has the focus)
    c(re.search(r'^TEXTINPUT active=0$', r.out, re.M) is not None, 'text input off once the window is up', '')
    sk = re.findall(r'^SYSKEYS now=(-?\d+) (on|off) text=(\d)', r.out, re.M)
    c([s for _, s, _ in sk] == ['off', 'on', 'off', 'on', 'off', 'on'], 'shortcuts off playing, on in the MAIN MENU, off, on paused, off, on at exit', str(sk))
    c(len(sk) == 6 and 0 < int(sk[2][0]) - int(sk[1][0]) <= 100 and 0 < int(sk[4][0]) - int(sk[3][0]) <= 100,
      'back off on the first frame after the MAIN MENU / pause (the simulation stood still there)', str(sk))
    c(all(t == '0' for _, _, t in sk), 'text input still off at every switch (z / arrows held)', str(sk))
    cfg = os.path.join(OUT, c.name + '_allow.cfg')
    with open(cfg, 'w') as f:
        f.write('renderer=enhanced\ntextures=original\nsystem_shortcuts=allow\n')
    r2 = c.run('_allow', secs=11, env={'MW2_CONFIG': cfg})
    c(not re.search(r'^SYSKEYS', r2.out, re.M), 'system_shortcuts=allow: never switched off', '')




@sequence
def target_nearest_enemy_no_cycle(c):
    """e (TARGET_NEAREST_ENEMY, 0x1001db60 / DOS 0x2acf0) does not cycle: every press walks the 0x40008 ring one round
    from the first entry (0x1001cca0 with step 0) and takes the nearest alliance-1 unit within 1750 m - armed or not.
    User report 2026-10-20 (Wolf mission 2 "Flame Tongue", ORANSCN1: the two trainees - "unarmed" to the user, but
    ORANENS1 gives them ktf00std / frm00std; they flee - and the Trainer Maddog run at Nav Alpha). DOSBox ORANSCN1 (autopilot to Nav Alpha, stop, e t t t t e e x 3, 1 s apart): e Trainer Maddog, t
    Kitfox, Firemoth, Maddog, Kitfox, e Maddog, Maddog, Firemoth; t Nova, Maddog 354m, Kitfox 384m, Firemoth 307m, e
    Firemoth 319m / 343m / 368m; t Nova 1.54k, Maddog 378m, Kitfox 445m, Firemoth 523m, e Maddog 420m / 435m - e the
    nearest each time, the unarmed trainees included; t cycles all four"""
    seq = ('e t t t t e e ' * 3).split()
    keys = [(10, 'a'), (11, '0'), (40, '1')] + [(43 + i, k) for i, k in enumerate(seq)]
    r = c.run(secs=43 + len(seq) + 0.5, mission='ORANSCN1', keys=keys, dump='/0.1')
    s0 = r.at(42)
    w = [int(x) for x in str(s0['uwpn']).split(';')]
    c(w[0] > 0 and w[1] > 0 and w[2] > 0, 'ORANENS1: the trainees carry their standard loadouts (ktf00std, frm00std) - they flee, not unarmed', str(w))
    es, ts = [], set()
    for i, k in enumerate(seq):
        st = r.at(43 + i + 0.2)
        if k == 't':
            ts.add(st['tgt'])
            continue
        rg = [float(x) for x in str(st['erng']).split(';')]
        cand = [(d, q) for q, d in enumerate(rg) if d >= 0]
        es.append((st['tgt'], min(cand)[1] if cand else -1, ['%.0f' % d for d in rg[:3]]))
    c(es and all(t == n for t, n, _ in es), 'every e takes the nearest enemy (no cycling)', str(es))
    c({0, 1, 2} <= ts, 't cycles the trainer and both unarmed trainees', str(sorted(ts)))
    # near the Training Firemoth's start (76989, 1767): it wakes and is the nearest - e takes the unarmed trainee
    r = c.run('_fm', secs=16, mission='ORANSCN1', keys=[(12 + 0.5 * i, 'e') for i in range(6)], dump='/0.1',
              env={'MW2_START': '74000,-2000'})
    got = [(r.at(12.2 + 0.5 * i)['tgt'], r.at(12.2 + 0.5 * i)['erng']) for i in range(6)]
    near = []
    for t, e in got:
        rg = [float(x) for x in str(e).split(';')]
        cand = [(d, q) for q, d in enumerate(rg) if d >= 0]
        near.append(min(cand)[1] if cand else -1)
    c([g[0] for g in got] == near and 2 in near, 'e from beside the Firemoth: the unarmed trainee, as the nearest', str([(g[0], n) for g, n in zip(got, near)]))


@sequence
def blade_splint_crossroads_effect_pool(c):
    """TEALSHT1 registers effect slots. Its idle models stay off the road at the second crossroads."""
    r = c.run(secs=1.5, mission='TEALSCN1', nostart=True, dos_look=True,
              env={'MW2_START': '-20000,0,110', 'MW2_START_HEADING': '90',
                   'MW2_DEBUG_PARTPOS': 'XPL0_0 XPL0_1 XPL0_2 XPL0_3 XPL0_4 XPL0_5 XPL0_6 XPL0_7 FIR1_1 FIR1_2 FIR1_3'})
    pool = re.findall(r'^partpos TEALSHT1 XPL0_(\d) 0 0 0 hidden (\d)', r.out, re.M)
    c(sorted(pool) == [(str(i), '1') for i in range(8)], 'all eight dormant explosion slots are hidden', str(pool))
    fires = re.findall(r'^partpos TEALARE1 FIR1_[123] .* hidden (\d)', r.out, re.M)
    c(fires == ['0'] * 4, 'the four placed fire cards stay visible', str(fires))


@sequence
def dos_fire_cards_face_camera(c):
    """the fire / smoke cards (world objects of class 0x10 / 0x60: FIRn_m, SMOn_m - one textured quad, colour 0x7f96..0x7fb8
    DOS / 0x8f96.. 3D, bank-1 slots 0x96..0xb8). Two engine rules the port lacked: (1) every world object's model is built
    with its vertices x the OBJ scale (3Dfx 0x10025450 -> 0x100420b0 / 0x10042140, DOS 0x36480 -> 0x4fea0 / 0x4fef0): MARO's
    cards are 4-6 x their model (FIR1_3 scale 4: 54.88 x 48 m); (2) every frame the camera update turns each card about the
    vertical to face the eye, yaw = heading(eye - card) (0x1002ea80, DOS 0x39fa0). DOSBox MAROSCN1 at the start: a big
    orange flame (FIR1_3 0x7f9e, slot 0x9e a9fir201..217) left of the near tan building, over the dark building behind it -
    the port's DOS look drew nothing there (a 13.7 m card, edge-on and back-facing). Checked in DOSBox with patched data
    copies: FIR1_3's winding reversed -> no flame; its OBJ yaw +-27 deg -> unchanged; SMO2_2 moved into the street -> the
    same smoke column in DOSBox and the port"""
    r = c.run(secs=3.0, mission='MAROSCN1', mech=None, nostart=True, dos_look=True, size='640x480', shots=[(2.8, 'card')],
              env={'MW2_FACING_LOG': '1'})
    f = [(n, int(x), int(z), float(ex), float(ez), float(y), int(w), int(h), int(t, 16)) for n, x, z, ex, ez, y, w, h, t in
         re.findall(r'^FACING (\S+) pos=(-?\d+),(-?\d+) eye=(-?\d+),(-?\d+) yaw=(-?[\d.]+) w=(\d+) h=(\d+) type=(0x[0-9a-f]+)', r.out, re.M)]
    c(len(f) == 10 and sum(1 for q in f if q[8] == 0x10) == 6 and sum(1 for q in f if q[8] == 0x60) == 4,
      'MAROWLD1: 6 fire (0x10) and 4 smoke (0x60) cards face the camera', str([(q[0], hex(q[8])) for q in f]))
    fir = [q for q in f if q[0] == 'FIR1_3']
    c(fir and fir[0][6] == 5488 and fir[0][7] == 4800, 'FIR1_3 built at its OBJ scale 4: 5488 x 4800 cm (model 1372 x 1200)', str(fir))
    bad = [(q[0], q[5], round(math.degrees(math.atan2(q[3] - q[1], q[4] - q[2])), 2)) for q in f
           if abs((q[5] - math.degrees(math.atan2(q[3] - q[1], q[4] - q[2])) + 180) % 360 - 180) > 0.1]
    c(f and not bad, 'each card: yaw = the heading of (eye - card), from +z towards +x (0x10030120 table)', str(bad or f[:2]))
    flame = count_px(r.shots['card'], lambda R, G, B: (R > 180) & (G > 60) & (B < 120) & (R - B > 100), (0.60, 0.30, 0.73, 0.62))
    c(flame > 300, 'DOS look: the flame left of the near building (DOSBox MAROSCN1 x 643-736, y 261-440 of 1024 x 768)', str(flame))
    r = c.run('_3d', secs=1.0, mission='MAROSCN1', mech=None, nostart=True, env={'MW2_FACING_LOG': '1'})
    f3 = re.findall(r'^FACING (FIR1_3) .* w=(\d+) h=(\d+)', r.out, re.M)
    c(len(re.findall(r'^FACING ', r.out, re.M)) == 10 and f3 and f3[0][1:] == ('5488', '4800'), '3D editions: the same cards, scale and facing', str(f3))


@sequence
def dos_fire_cards_red_in_enhancement(c):
    for mission, start, samples in (
        ('TEALSCN1', None, ((67, 213), (177, 216), (247, 218), (135, 394))),
        ('YELLSCN1', '271403,370767', ((302, 159), (372, 192), (293, 228), (293, 249))),
        ('PLUMSCN1', '17200,23900', ((265, 251), (338, 251), (384, 282), (384, 318))),
        ('MAROSCN1', None, ((448, 122), (416, 127), (398, 276), (457, 279))),
    ):
        env = {'MW2_VISION': '2'}
        if start:
            env.update(MW2_START=start, MW2_START_HEADING='0')
        run = c.run('_' + mission, secs=0.6, throttle=0, mission=mission, mech=None,
                    nostart=True, dos_look=True, size='640x480', env=env)
        width, _, pixels = ppm(run.shots['final'])
        colours = [tuple(pixels[3 * (y * width + x):3 * (y * width + x) + 3]) for x, y in samples]
        c(colours == [(60, 0, 0)] * len(samples), mission + ' flame cards have red enhancement outlines', str(colours))




@sequence
def trainees_start_heading_and_probe(c):
    """ORANSCN1 ("Flame Tongue"): the resting trainees (ORANENS1, formation "pumping") wake when the player comes within
    650 m of oranGOU1 and go to orangoe1 (table 1 node 2, kind 0x100). Two port differences made them run differently
    from DOS: (1) a follower's start heading is its slot's yaw as it stands (0x10009990 -> 0x10018dd0 -> 0x10018ec0: only
    the slot's x / z go through the leader's matrix) - 0 here, the leader -100: the Kitfox and the Firemoth turn RIGHT
    for their goal at ~108 (DOSBox, unit headings through the kph readout: Kitfox 0 at ~6.5 s, then 54 / 66 / 78 / 87;
    Firemoth 36..49), the Maddog left (-201 .. -247); (2) the AI avoidance probe's length is the unit's VELOCITY x 0.12987
    (0x100201c0 -> 0x10030330; DOS 0x2db80), at least 0.3 x 5000 cm - the port had used top speed x throttle, a 40 m probe
    from a standstill that turned the Maddog away from an object 37 m ahead into a 55 m loop west (DOSBox: it heads off
    south-east, x 934 -> 955 m, z 117 -> 69 m). Player stood at (110000, 30000) (within the radius from the start)"""
    env = {'MW2_START': '110000,30000'}
    runs = {}
    for a in (0, 1, 2):
        runs[a] = c.run('_%d' % a, secs=16, mission='ORANSCN1', dump='/0.25', env=dict(env, MW2_WATCH_ACTOR=a))
    hd = {a: runs[a].at(3.0).get('w_hd') for a in runs}
    c(hd[0] == -100.0 and hd[1] == 0.0 and hd[2] == 0.0, 'start headings: the leader -100 (nav), the followers 0 (their slot yaw)', str(hd))
    k9, f9 = runs[1].at(9.0).get('w_hd', 999), runs[2].at(9.0).get('w_hd', 999)
    c(20 < k9 < 110 and 20 < f9 < 110, 'Kitfox and Firemoth turn right (through north) for their goal', 'Kitfox %s Firemoth %s' % (k9, f9))
    m = runs[0].span(5.0, 16.0)
    minx = min(x['w_x'] for x in m) if m else 0
    c(m and minx > 93500 - 1000, 'the Maddog does not loop west (no early avoidance turn from a standstill)', 'min x %s' % minx)
    c(m and m[-1]['w_x'] > 100000 and m[-1]['w_z'] < 6000, 'and heads off east-south-east', 'end %s,%s' % (m[-1]['w_x'], m[-1]['w_z']) if m else '')
    # the trainees seen from Nav Alpha (agent TG's DOSBox: Firemoth 307 m nearest, Maddog 354 m; later Maddog 378, Kitfox
    # 445, Firemoth 523 - the Firemoth passes nearest, then outruns the others)
    keys = [(10, 'a'), (11, '0'), (40, '1')]
    r = c.run('_alpha', secs=60, mission='ORANSCN1', keys=keys, dump='/1')
    rows = []
    for t in range(42, 61):
        rg = [float(x) for x in str(r.at(t + 0.05).get('erng', '-1;-1;-1')).split(';')[:3]]
        rows.append((t, rg))
    fnear = [t for t, g in rows if min(g) >= 0 and g[2] < g[0] and g[2] < g[1]]
    late = rows[-1][1]
    c(fnear, 'the Firemoth is the nearest trainee for a while', str([(t, [round(x / 100) for x in g]) for t, g in rows[::3]]))
    c(late[0] < late[1] < late[2], 'then Maddog < Kitfox < Firemoth', str([round(x / 100) for x in late]))


@sequence
def ai_probe_dos_broad_phase(c):
    """the DOS AI's avoidance probe has the DOS broad-phase carry quirk too (one avoidance function 0x2db80 for the AI and
    the player: 0x2df30 -> 0x1c3f0 -> 0x3a745): a thing is seen from range only when its centre lies ahead in x AND z of
    the probe. DOS look only; the 3D editions keep the float broad phase (0x100201c0 -> 0x10029db0). SILVSCN1's Falcon
    Direwolf walks west (heading -96.9) past an object centred at (-114, 2402): the 3D editions' probe sees it ~39 m off
    and turns left round it; DOSBox (unit 5's x / z / heading through the kph readout): heading -96 / -97 throughout,
    x 69 -> -18 -> -88 m with z 21 -> 9 -> 0 m - straight past, as the port's DOS look"""
    env = {'MW2_WATCH_ACTOR': '4'}
    d = c.run('_dos', secs=27, mission='SILVSCN1', dump='/0.25', env=env, dos_look=True)
    e = c.run('_3d', secs=27, mission='SILVSCN1', dump='/0.25', env=env)
    dh = [x.get('w_hd') for x in d.span(16.0, 27.0)]
    eh = [x.get('w_hd') for x in e.span(16.0, 27.0)]
    c(dh and all(-99.0 < h < -94.0 for h in dh), 'DOS look: straight on at ~-97 (no early turn)', '%s..%s' % (min(dh), max(dh)) if dh else '')
    c(eh and min(eh) < -110.0, '3D look: turns left round the object', 'min %s' % (min(eh) if eh else None))
    end = d.at(27.0)
    c(end.get('w_x', 0) < -1800 and 300 < end.get('w_z', 0) < 1500, 'DOS look: crosses the recorded point past the obstacle by 27 s',
      '%s,%s' % (end.get('w_x'), end.get('w_z')))
    with open(os.path.join(HERE, 'silv_dos_frame_ticks.txt')) as f:
        frame_ticks = f.read()
    replay = c.run('_dos_schedule', secs=25, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                   mech='maddog/mdg00std', dump='/0.001',
                   env={'MW2_TEST_FRAME_TICKS': frame_ticks, 'MW2_WATCH_ACTOR': '3'})
    state = next((s for s in replay.states if s['now'] * 182 // 1000 == 4421), {})
    x, z = state.get('w_x', 0), state.get('w_z', 0)
    c(abs(x + 17992) <= 2 and abs(z + 620) <= 2, 'the Gargoyle follows the recorded route past the out-of-view plant',
      str((x, z)))


@sequence
def dos_trial_autopilot_without_nav(c):
    """The second Wolf Trial steers toward zero bearing without selecting a nav."""
    end = 2352
    ticks = list(range(168, end + 1, 14))
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='AMY_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {2002: (80063, -82220, -28.3, -1, 1), 2044: (79876, -81942, -21.7, -1, 1),
                2352: (79105, -79650, -2.3, -1, 1)}
    positions = {tick: (state['x'], state['z'], state['heading'], state['nav'], state['autopilot'])
                 for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'autopilot follows the recorded trial route', str(positions))


@sequence
def falcon_trial_native_autopilot_flank_bearing(c):
    """An enemy flank probe leaves a bearing for the autopilot in the fourth Falcon Trial."""
    end = 4286
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='MARYSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {4134: (-7058, -33054, -41.7, -1, 1), 4248: (-8254, -31752, -33.8, -1, 1)}
    positions = {tick: (state['x'], state['z'], state['heading'], state['nav'], state['autopilot'])
                 for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'the autopilot steers along the recorded path with the selector empty', str(positions))


@sequence
def dos_trial_running_laser_mount(c):
    """The moving Mad Dog fires from the mount in the current DOS gait pose."""
    end = 7269
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='AMY_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (3972.5 / 182, 't'), (6119.5 / 182, '5')],
                hold=[(4181.5 / 182, 5340.5 / 182, 'space'), (5606.5 / 182, 5929.5 / 182, 'left'),
                      (6442.5 / 182, 7202.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_MUZZLE_TRACE': '1', 'MW2_FX_TRACE': '1'})
    mounts = {int(tick): int(height) for height, tick in
              re.findall(r'^muzzle w 25 loc 4 slot 4: right \S+ up (\d+) .* tick (\d+)$', run.out, re.M)}
    c({tick: mounts.get(tick) for tick in (7098, 7155)} == {7098: 710, 7155: 690},
      'both lasers launch at the original gait pose heights', str(mounts))
    impacts = [float(t) for t in re.findall(r'^fx (39\.[67])s type 9 at ', run.out, re.M)]
    c(impacts == [39.7], 'the laser hits the hillside on the recorded update', str(impacts))


@sequence
def silver_staff_native_projectile_detail(c):
    """Shots use the original scenery and target display detail levels."""
    end = 11563
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6689.5 / 182, '7')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6214.5 / 182, 6480.5 / 182, 'left'),
                      (6993.5 / 182, 7677.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    shots = [state['shots'] for state in run.states if state['now'] * 182 // 1000 == 5426]
    c(shots == [2], 'both original shots survive the scenery pass at tick 5426', str(shots))
    impacts = re.findall(r'^\s*(57\.5|63\.5)s Falcon Maddog hits Wolf Marauder \(SILVUSR1\) (.+) for (\d+)', run.out, re.M)
    c(impacts == [('57.5', 'centre torso', '4'), ('63.5', 'centre torso', '2')],
      'the Marauder retains its full collision model after the cockpit display closes', str(impacts))


@sequence
def temper_edge_native_laser_convergence(c):
    """The moving Mad Dog ranges and launches from the original eye positions."""
    end = 5730
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='TAUPSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_MUZZLE_TRACE': '1'})
    launch = re.findall(r'^muzzle w 25 .* eye ([\d -]+) to ([\d -]+) tick 5673$', run.out, re.M)
    c(launch == [('11747 1147 27751', '4452 1147 18002')],
      'the fifth laser uses the recorded eye and convergence point', str(launch))
    hits = [state['hits'] for state in run.states if state['now'] * 182 // 1000 == 5711]
    c(hits == [3], 'the fifth laser misses the Tarantula on tick 5711', str(hits))


@sequence
def bouk_obelisk_empty_target_cycle(c):
    """An empty combat target cycle leaves the DOS autopilot on its route."""
    end = 5141
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='RUSTSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {4932: (42055, 4226, 1, 0, -1), 5141: (44459, 3855, 1, 0, -1)}
    route = {tick: (state['x'], state['z'], state['autopilot'], state['nav'], state['tgt'])
             for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(route == expected, 'the empty target search keeps the original nav route', str(route))


@sequence
def velvet_hammer_native_autopilot_first_nav(c):
    """Engaging inside a waypoint radius steers toward the next waypoint immediately."""
    end = 2044
    ticks = range(168, end + 1, 14)
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='MAROSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {1904: (41767, -32100, -90.1, 8), 1918: (41671, -32101, -90.2, 8)}
    route = {tick: (state['x'], state['z'], state['heading'], state['nav'])
             for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(route == expected, 'the first autopilot turn and waypoint match DOS', str(route))


@sequence
def velvet_hammer_native_omicron_is_required(c):
    """The original DOS mission requires the player's own visit to Nav Omicron."""
    for label, places, expected in (
            ('unvisited', '1.5:-38000:27000', (0, 0)),
            ('visited_late', '1.5:-38000:27000,3:-48500:27000', (0, 2)),
            ('visited_early', '1.5:-48500:27000,2:-38000:27000', (2, 2))):
        run = c.run('_' + label, secs=4, throttle=0, twist=0, mission='MAROSCN1', dos_look=True,
                    dump='/0.05', env={'MW2_TEST_NODE_OK': '2.3:1,2.3:6,2.3:10',
                        'MW2_TEST_PLACE_PLAYER': places, 'MW2_TEST_PASSIVE': '1', 'SDL_AUDIODRIVER': 'none'})
        actual = tuple(run.at(t).get('outcome') for t in (2.8, 3.6))
        c(actual == expected, label + ': the other objectives are complete and the result depends on the waypoint visit',
          str(actual))


@sequence
def velvet_hammer_native_single_model_collision(c):
    """A laser passes unposed scenery and reaches the original hillside impact."""
    end = 5559
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='MAROSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_FX_TRACE': '1'})
    impacts = re.findall(r'^fx (?:30\.[01234])s type 9 at (.+)$', run.out, re.M)
    c(impacts == ['-51902,1098,-38688'], 'the first laser reaches the original terrain contact', str(impacts))


@sequence
def silent_thunder_native_terrain_line_of_fire(c):
    """The hill preserves the original firing line and the second attacker's approach."""
    end = 10917
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='PINKSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6651.5 / 182, '5')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6233.5 / 182, 6499.5 / 182, 'right'),
                      (7088.5 / 182, 7791.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_AI_AIM_TRACE': '1', 'MW2_WATCH_ACTOR': '4'})
    shots = re.findall(r'^aiaim (\S+) actor 0 w 13 .*\naishot \d+ actor 0 w 13 carry 38$', run.out, re.M)
    c(shots == ['53.20'], 'the Kit Fox launches its first Gauss round on the recorded update', str(shots))
    expected = {9055: (45667, 11484), 9701: (47566, 8745), 10898: (45717, 5789)}
    route = {tick: (state['w_x'], state['w_z'])
             for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(route == expected, 'the second attacker keeps the DOS route over the hill', str(route))


@sequence
def iron_piston_native_autopilot_wall_throttle(c):
    """The wall-following controller preserves the pilot's throttle input."""
    end = 3127
    ticks = [*range(168, 3109, 14), end]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='BLONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {2380: (44661, -29524, 0), 2688: (44301, -29474, 0),
                2814: (44173, -29597, 0.25), 3108: (44268, -30200, 0.25)}
    route = {tick: (state['x'], state['z'], state['throttle'])
             for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(route == expected, 'throttle and positions through the wall follow match DOS', str(route))


@sequence
def heidscn1_native_box_rebound(c):
    """The second contact with the wall uses the DOS integer collision ray."""
    end = 7896
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='HEIDSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6651.5 / 182, '5')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6233.5 / 182, 6499.5 / 182, 'right'),
                      (7088.5 / 182, 7791.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {7839: (-1913, -9875), 7858: (-2033, -9878), 7877: (-2012, -9868)}
    positions = {tick: (state['x'], state['z'])
                 for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'the wall rebound and next move match DOS', str(positions))


@sequence
def pyre_light_native_autopilot_throttle_restore(c):
    """Dropping autopilot on the Pyre Light slope restores the pilot's throttle."""
    end = 5996
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='YELLSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (5226.5 / 182, 't')],
                hold=[(5473.5 / 182, 6233.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {5236: (350177, 318593, 0.25, 1), 5255: (350114, 318444, 0.99, 0),
                5996: (347412, 312532, 0.99, 0)}
    positions = {tick: (state['x'], state['z'], state['throttle'], state['autopilot'])
                 for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'target selection restores full throttle and the original route', str(positions))


@sequence
def blon_native_terrain_normal_order(c):
    """The allied Kit Fox's ground query follows the player's reticle ray in DOS."""
    end = 5103
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='BLONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {4951: (43767, -30985), 5065: (44105, -31002),
                5084: (44195, -31004), 5103: (44292, -31006)}
    positions = {tick: (state['x'], state['z'])
                 for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'the empty terrain leaf retains the normal from the last DOS ground query',
      str(positions))


@sequence
def sable_flame_native_airborne_autopilot(c):
    """The DOS Timber Wolf holds its turn over the ridge and disengages when it targets a mech."""
    tick = 12893
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                mech='timbrwlf/tbr00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1855 / 182, 'a'), (10907.5 / 182, 't')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    expected = {2744: (80981, 881, -63339, -25.5), 4818: (72000, 0, -36735, -13.9)}
    actual = {tick: (state['x'], state['y'], state['z'], state['heading']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the drop and continued course reach the DOS positions and headings', str(actual))
    landing_sounds = [(float(t), int(sound)) for t, sound in re.findall(r'SFXLOG ([\d.]+) snd (214|230) ', run.out)
                      if 15 <= float(t) <= 16.5]
    c(landing_sounds == [(15.770, 230), (16.000, 214)],
      'the landing and the next footstep use separate DOS updates', str(landing_sounds))
    by_tick = {state['now'] * 182 // 1000: state for state in run.states}
    end = by_tick[12304]
    c(end['autopilot'] == 0 and end['tgt'] == 1 and end['heading'] == -68.7 and
      abs(end['x'] + 7407) <= 1 and abs(end['z'] - 16385) <= 1,
      'targeting the Mad Dog disengages autopilot and holds the DOS course',
      str({field: end[field] for field in ('x', 'z', 'heading', 'autopilot', 'tgt')}))
    slope = [tuple(by_tick[t][axis] for axis in ('x', 'y', 'z')) for t in (12855, 12874, 12893)]
    c(slope == [(-14199, 43, 19045), (-14220, 0, 19038), (-14211, 16, 19038)],
      'the Timber Wolf rebounds off the slope at the DOS coordinates', str(slope))


@sequence
def sable_flame_native_autopilot_steering(c):
    """The Timber Wolf keeps the DOS walk coordinates across consecutive turns."""
    last = 19068
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 21482, 19)]))
    run = c.run(secs=last / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                mech='timbrwlf/tbr00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1855 / 182, 'a')], env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '3'})
    expected = {7554: (52647, -7640), 7573: (52414, -7528), 12076: (-4515, 15257),
                16389: (-44280, 47758), 16427: (-44747, 47970), 19068: (-46103, 48560)}
    actual = {tick: (state['x'], state['z']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the autopilot route and its final coast match the DOS checkpoints', str(actual))

    enemy_path = {12190: (-39211, 10698), 12209: (-39201, 10641), 13520: (-42501, 9033)}
    actual_enemy = {tick: (state['w_x'], state['w_z']) for state in run.states
                    if (tick := state['now'] * 182 // 1000) in enemy_path}
    c(actual_enemy == enemy_path, 'the Mad Dog rebounds off the hill and retreats at the original coordinates',
      str(actual_enemy))

    by_tick = {state['now'] * 182 // 1000: state for state in run.states}
    c(by_tick[16370]['autopilot'] == 1 and by_tick[16389]['autopilot'] == 0,
      'the autopilot releases on the same update as the final arrival')

    reprise = c.run('_return', secs=21481 / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                    mech='timbrwlf/tbr00std', size='640x480', dump='/0.001',
                    keys=[(1757 / 182, '0'), (1855 / 182, 'a')],
                    env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '2'})
    expected = {16731: (-31964, 4225, 8), 16750: (-31788, 4224, 8), 16769: (-31603, 4223, 8),
                16845: (-30783, 4207, 8), 17054: (-28380, 4310, 8), 17073: (-28161, 4326, 8),
                20379: (-14619, 26352, 8), 20683: (-15041, 27273, 8),
                20987: (-16566, 29786, 3), 21006: (-16672, 29857, 8), 21025: (-16774, 29920, 3),
                21234: (-16635, 30079, 8), 21253: (-16646, 30073, 3), 21481: (-16584, 30141, 3)}
    states = {tick: (state['w_x'], state['w_z'], state['w_st']) for state in reprise.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(states == expected, 'the Mad Dog switches between its attack and navigation orders on the DOS updates', str(states))


@sequence
def sable_flame_native_slope_slide(c):
    """The lead Mad Dog can slide along the DOS hill face before working free."""
    last = 32007
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
    run = c.run(secs=last / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                mech='timbrwlf/tbr00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1855 / 182, 'a')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '1', 'MW2_AI_AIM_TRACE': '1'})
    states = {state['now'] * 182 // 1000: (state['w_x'], state['w_z']) for state in run.states
              if 'w_x' in state and 'w_z' in state}
    slide = {23875: (-25616, 36182), 24768: (-25616, 36195), 26478: (-25616, 36221)}
    exit_path = {26725: (-25781, 36191), 27466: (-26750, 36590)}
    rebound = {29290: (-34251, 35685), 29309: (-34262, 35805), 29461: (-34262, 35789),
               29746: (-35762, 35590)}
    for expected, message in ((slide, 'the Mad Dog inches along the hill at the DOS coordinates'),
                              (exit_path, 'the Mad Dog follows the DOS path off the hill'),
                              (rebound, 'a later diagonal slide and rebound follow the DOS path')):
        actual = {tick: states[tick] for tick in expected}
        c(actual == expected, message, str(actual))
    c(re.search(r'^aiaim 175\.86 actor 1 w 26 ', run.out, re.M) is not None,
      'the Mad Dog resumes aim and fires its pulse laser on the DOS update')


@sequence
def sable_flame_compacted_return_waypoint(c):
    """The Mad Dog follows the last measured bearing when its return slot changes owners."""
    last = 25034
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
    run = c.run(secs=last / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                size='640x480', dump='/0.001', mech='maddog/mdg00std',
                keys=[(1757 / 182, '0'), (1855 / 182, 'a'), (10907.5 / 182, 't'), (17975.5 / 182, 't')],
                hold=[(20426.5 / 182, 20616.5 / 182, 'tab'), (23276.5 / 182, 23466.5 / 182, 'tab')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '3', 'SDL_AUDIODRIVER': 'none',
                     'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    expected = {15857: (-27912, 4885, 89.6, 8), 15990: (-26293, 4919, 82.3, 8),
                16085: (-25184, 5068, 75.0, 8), 16275: (-23674, 5643, 50.9, 8),
                16598: (-21334, 7936, 42.7, 8), 16731: (-20145, 9223, 42.8, 8)}
    states = {tick: (state['w_x'], state['w_z'], state['w_hd'], state['w_st']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(states == expected, 'the Mad Dog follows the original return path after the flank cleanup', str(states))
    armour = {tick: state['parmor'].split(',')[3] for state in run.states
              if (tick := state['now'] * 182 // 1000) in (24996, 25015)}
    c(armour == {24996: '14.3', 25015: '13.9'}, 'the slope impact breaches the player’s left torso on the DOS update',
      str(armour))


@sequence
def sable_flame_native_player_pulse_fire(c):
    """Replay both recorded trigger presses with the stock Mad Dog pulse lasers."""
    last = 24483
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
    run = c.run(secs=last / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                size='640x480', mech='maddog/mdg00std',
                keys=[(1757 / 182, '0'), (1855 / 182, 'a'), (10907.5 / 182, 't'), (17975.5 / 182, 't')],
                hold=[(20407.5 / 182, 20597.5 / 182, 'space'), (23257.5 / 182, 23447.5 / 182, 'space')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_MUZZLE_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    launches = [(int(tick), int(weapon)) for weapon, tick in
                re.findall(r'^muzzle w (\d+) .* tick (\d+)$', run.out, re.M)]
    expected = [(tick, 25) for tick in (20493, 20550, 20683, 20740, 23343, 23400, 23533, 23590)]
    c(launches == expected, 'all eight pulses launch on the original DOS updates', str(launches))


@sequence
def sable_flame_bump_retaliation(c):
    last = 37745
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
    run = c.run(secs=last / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                size='640x480', dump='/0.001', mech='timbrwlf/tbr00std', keys=[(1757 / 182, '0'), (1855 / 182, 'a')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '2', 'SDL_AUDIODRIVER': 'none',
                     'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    expected = {33470: (-45212, 47947, 8), 35237: (-51652, 26436, 5),
                35256: (-51713, 26228, 3), 35294: (-51833, 25817, 3),
                37346: (-47910, 39021, 3), 37669: (-46219, 36510, 3), 37745: (-45791, 35653, 3)}
    states = {tick: (state['w_x'], state['w_z'], state['w_st']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(states == expected, 'the bumped Mad Dog finishes its return, retaliates, and follows the original flank path',
      str(states))


@sequence
def sable_flame_saved_patrol_point(c):
    """The lead Mad Dog returns to the waypoint it saved on its first attack."""
    last = 36035
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
    run = c.run(secs=last / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                size='640x480', dump='/0.001', mech='timbrwlf/tbr00std', keys=[(1757 / 182, '0'), (1855 / 182, 'a')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '1', 'SDL_AUDIODRIVER': 'none',
                     'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    expected = {35864: (-50432, 37290, 3), 35883: (-50344, 37532, 8), 35902: (-50256, 37775, 8),
                35940: (-50079, 38261, 3), 35959: (-49990, 38501, 8), 36035: (-49649, 39350, 8)}
    states = {tick: (state['w_x'], state['w_z'], state['w_st']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(states == expected, 'the Mad Dog alternates between its saved waypoint and the player on the DOS updates', str(states))


@sequence
def attack_reverses_clear_of_slope_3d(c):
    """A Mad Dog backing against a ridge resumes fighting after repeated terrain contact."""
    replay = c.run(secs=158, throttle=-9, twist=0, mission='SABLSCN1', size='160x120', dump='/0.5',
                   keys=[(9.6, '0'), (10.15, 'a')],
                   env={'MW2_WATCH_ACTOR': 2, 'MW2_BLOCK_TRACE': 2, 'MW2_TEST_FPS': 30, 'SDL_AUDIODRIVER': 'dummy'})
    contacts = [float(t) for t in re.findall(r'^block ([\d.]+)s actor 2 .* by terrain ', replay.out, re.M)
                if 60 <= float(t) <= 148]
    if not c(contacts, 'the retreat makes contact with the ridge'):
        return
    attack_progress = []
    for tick in contacts:
        before, after = replay.at(tick), replay.at(tick + 10)
        if before.get('w_st') == after.get('w_st') == 3:
            attack_progress.append(math.hypot(after['w_x'] - before['w_x'], after['w_z'] - before['w_z']))
    c(attack_progress, 'the Mad Dog keeps its attack order through recovery')
    progress = max(attack_progress, default=0)
    c(progress > 3000, 'the Mad Dog moves more than 30 m in the ten seconds after a ridge contact',
      f'{progress / 100:.1f} m')


@sequence
def sable_flame_mad_dogs_keep_moving(c):
    """Two Mad Dogs on Sable Flame make progress when approached from the sensor dome."""
    for actor in (2, 3):
        r = c.run('_%d' % actor, secs=50, throttle=0, mission='SABLSCN1', nostart=True, dos_look=True, dump='/0.5',
                  env={'MW2_START': '-20000,40000', 'MW2_WATCH_ACTOR': actor, 'MW2_TEST_PASSIVE': '1'})
        for t in (30, 40):
            start, end = r.at(t), r.at(t + 10)
            progress = math.hypot(end.get('w_x', 0) - start.get('w_x', 0), end.get('w_z', 0) - start.get('w_z', 0))
            c(progress > 1000, 'Mad Dog %d keeps moving from %d to %d s' % (actor, t, t + 10),
              '%.1f m' % (progress / 100))


@sequence
def sable_flame_third_wave_reaches_dome(c):
    """After the first two stars fall, the third star escapes the steep face on its route to the dome."""
    defeats = '4:1:1:11:80,4:2:1:11:80,4:3:1:11:80,12:4:1:11:80,12:5:1:11:80'
    for actor, name in ((6, 'Hellbringer'), (7, 'Stormcrow')):
        r = c.run(f'_{actor}', secs=100, throttle=0, mission='SABLSCN1', nostart=True, dos_look=True,
                  size='160x100', dump='/1', env={'MW2_START': '-29699,25215', 'MW2_TEST_PASSIVE': 1,
                  'MW2_TEST_AHIT': defeats, 'MW2_WATCH_ACTOR': actor, 'MW2_BLOCK_TRACE': actor, 'MW2_DEBUG_NODE_TASKS': 1})
        c(re.search(rf'^node task .* table 3 kind 0x2 actor {actor} .* SablAre1 ', r.out, re.M) is not None,
          f'{name} receives the scenario order to attack the dome')
        c(re.search(rf'^block [\d.]+s actor {actor} .* n \S+ 0\.[1-6]\d ', r.out, re.M) is not None,
          f'{name} hits the steep face')
        positions = [(s['w_x'], s['w_z']) for s in r.span(45, 100) if 'w_x' in s and 'w_z' in s]
        nearest = min((math.hypot(x + 29017, z - 21686) for x, z in positions), default=math.inf)
        c(nearest < 30000, f'{name} gets past the hill and within 300 m of the dome', f'closest {nearest / 100:.1f} m')


@sequence
def ultrawide_cockpit(c):
    """The 16:9 cockpit stays centred and the external and satellite cameras use the full display."""
    from PIL import Image

    shots = [(0.7, 'cockpit'), (1.4, 'external'), (2.1, 'returned'), (2.8, 'satellite')]
    r = c.run('', secs=3, throttle=0, size='960x360', dos_look=True, nostart=True,
              keys=[(1, 'c'), (1.7, 'c'), (2.4, 'f3')], shots=shots,
              files=voice_off_cfg())
    for _, name in shots:
        with Image.open(r.shots[name]) as image:
            left = image.crop((0, 0, 160, 360))
            right = image.crop((800, 0, 960, 360))
            centre = image.crop((160, 0, 800, 360))
            if name in ('cockpit', 'returned'):
                c(left.getbbox() is None and right.getbbox() is None and centre.getbbox() is not None,
                  f'{name} has equal black margins around the 640-pixel view')
            else:
                c(left.getbbox() is not None and right.getbbox() is not None,
                  f'{name} fills both sides of the display')


@sequence
def velvet_hammer_native_viewport(c):
    """Native DOS presentation fills a 16:9 window after the cockpit loads."""
    from PIL import Image

    frames = ' '.join(map(str, range(168, 1483, 19)))
    for mode in ('full-native', '640x480'):
        config = os.path.join(OUT, c.name, mode + '.cfg')
        os.makedirs(os.path.dirname(config), exist_ok=True)
        with open(config, 'w') as f:
            f.write('render=' + mode + '\n')
        run = c.run('_' + mode, secs=7.9, mission='MAROSCN1', dos_look=True, mech=None, throttle=0,
                    size='1600x900', shots=[(7.8, 'cockpit')],
                    env={'MW2_CONFIG': config, 'MW2_TEST_FRAME_TICKS': frames, 'SDL_AUDIODRIVER': 'none'})
        with Image.open(run.shots['cockpit']) as image:
            c(image.size == (1600, 900), 'the cockpit is presented at the window size')
            bounds = image.getbbox()
            expected = (0, 1600) if mode == 'full-native' else (200, 1400)
            c(bounds and (bounds[0], bounds[2]) == expected,
              f'{mode} uses the expected presentation width', str(bounds))


@sequence
def hud_layout_wide(c):
    """port (user request 2026-10-21): hud_layout=wide (the default) on a window wider than 4:3 moves the left-hand
    instruments (radar, altitude tape, target display, AUTOPILOT) to the window's left edge and the right-hand ones
    (weapon list, damage display / viewport, throttle bar, kph) to its right edge by the side margin - size and distance
    from the edge as from the 4:3 area's edge -; the compass, reticle and bottom bars stay centred. original: the 4:3
    layout centred. A 4:3 window: no change. The GRAPHICS page's HUD layout item switches it at once and keeps it in
    mw2port.cfg (MW2_HUD_RECTS: the elements' rectangles in window pixels)"""
    def rects(r, layout=None):
        blocks, cur = [], None
        for ln in r.out.splitlines():
            m = re.match(r'^HUDRECTS t=([\d.]+) window (\d+)x(\d+) layout (\w+)', ln)
            if m:
                cur = {'_t': float(m.group(1)), '_layout': m.group(4)}
                blocks.append(cur)
                continue
            m = re.match(r'^HUDRECT (\w+) (-?\d) (-?\d+) (-?\d+) (-?\d+) (-?\d+)', ln)
            if m and cur is not None:
                cur[m.group(1)] = (int(m.group(2)),) + tuple(int(m.group(k)) for k in range(3, 7))
        return [b for b in blocks if layout is None or b['_layout'] == layout]
    got = {}
    for size in ('1920x1080', '2560x1080', '1440x1080'):
        for lay in ('wide', 'original'):
            r = c.run('_%s_%s' % (size, lay), secs=2, size=size, nostart=True,
                      env={'MW2_HUD_RECTS': '1', 'MW2_HUD_LAYOUT': lay, 'MW2_TEST_TARGET': '0'})
            b = rects(r)
            c(b and b[0]['_layout'] == lay, '%s %s: HUD rectangles dumped' % (size, lay), str(b[:1]))
            got[(size, lay)] = b[0] if b else {}
    for size, margin in (('1920x1080', 240), ('2560x1080', 240), ('1440x1080', 0)):
        w, o = got[(size, 'wide')], got[(size, 'original')]
        names = [n for n in o if not n.startswith('_')]
        c(len(names) >= 12 and set(names) == set(k for k in w if not k.startswith('_')), '%s: the same elements in both layouts' % size, str(names))
        bad = []
        for n in names:
            side, ox0, oy0, ox1, oy1 = o[n]
            _, wx0, wy0, wx1, wy1 = w[n]
            want = side * margin
            if abs((wx0 - ox0) - want) > 1 or abs((wx1 - ox1) - want) > 1 or wy0 != oy0 or wy1 != oy1:
                bad.append((n, o[n], w[n]))
        c(not bad, '%s: left-hand elements %d px left, right-hand %d px right, size and height kept, centre ones unmoved' % (size, margin, margin), str(bad))
    o = got[('1920x1080', 'original')]
    c(o and abs((o['compass'][1] + o['compass'][3]) / 2.0 - 960) <= 2 and abs(o['reticle'][1] - 960) <= 1, '16:9: compass and reticle centred', str(o.get('compass')))
    w = got[('1920x1080', 'wide')]
    c(w and abs(w['radar'][1] - got[('1440x1080', 'wide')]['radar'][1]) <= 1 and
      abs((1920 - w['throttle'][3]) - (1440 - got[('1440x1080', 'wide')]['throttle'][3])) <= 1,
      '16:9 wide: radar as far from the left edge and throttle bar from the right edge as at 4:3', '%s %s' % (w.get('radar'), w.get('throttle')))
    # the GRAPHICS page: Esc, 2 (Graphics), 5 (HUD layout: Wide -> Original), 0 (Accept), Esc (close)
    r = c.run('_menu', secs=6, size='1920x1080', nostart=True, keys=[(1, 'esc'), (1.5, '2'), (2, '5'), (2.5, '0'), (3, 'esc')],
              env={'MW2_HUD_RECTS': '1', 'MW2_HUD_LAYOUT': 'wide'})
    b = rects(r)
    lays = [(x['_t'], x['_layout']) for x in b]
    c(b and b[0]['_layout'] == 'wide' and b[-1]['_layout'] == 'original', 'HUD layout on the GRAPHICS page: wide, then original once accepted', str(lays))
    if b and b[-1]['_layout'] == 'original':
        c(b[-1]['radar'][1:] == got[('1920x1080', 'original')]['radar'][1:], 'switched: the radar back in the 4:3 area', str(b[-1]['radar']))
    with open(os.path.join(OUT, c.name + '_menu', 'mw2port.cfg')) as f:
        cfg = f.read()
    c(re.search(r'^hud_layout=original$', cfg, re.M) is not None, 'kept in mw2port.cfg (hud_layout=original)', cfg.replace('\n', ' | '))




@sequence
def htal_bar_scale(c):
    """H T A L (F6; engine 0x1001b230 / 0x1001b890, DOS 0x2f190 / 0x2f790): every bar is armour x half the lower window's
    height (0x8000 of its 80 rows: 40 at 640x480) / the mech's largest STARTING FRONT armour (0x1024c620 / DOS 0x96664),
    truncated, drawn as an inclusive line run (+1 row); the bars' x left to right head, 3, 2, 1, 5, 4, 7, 6 (0x1007c340..).
    DOSBox AQUASCN1, the Mad Dog (largest front 23 x 4, CT / legs), 1024x768: H 26, side torsos / arms 45, CT / legs 65,
    rears 20 px; an ER PPC (17) on the CT -12 px. The port had drawn 1.125 units per MEK point (H 16 px) with every pair
    mirrored. Here two ER PPC hits on location 2 (1-based, the CT's DOS spread partner) at 9.3 s: the RIGHT torso pair
    keeps 45 px, its green part 64 - 34 = 30 x 40 / 92 -> 13 + 1 rows = 21 px"""
    r = c.run(secs=10.5, throttle=0, twist=0, mission='AQUASCN1', edition='dos', mech='maddog/mdg00std', size='1024x768',
              keys=[(9.0, 'f6')], shots=[(10.2, 'h')], env={'MW2_TEST_PHIT': '9.3:2:21:2'})
    w, h, px = ppm(r.shots['h'])
    def bar(x):   # green rows, then yellow / red rows, from the hanging line (y 600 = 375.6 x 1.6) down
        g = y = 0
        for yy in range(598, 680):
            o = (yy * w + x) * 3
            R, G, B = px[o], px[o + 1], px[o + 2]
            if G > 100 and R < 100: g += 1
            elif R > 150 and G > 100 and B < 80 or R > 150 and G < 80: y += 1
        return g, y
    cols = {'H': 856, 'LTf': 871, 'LTr': 877, 'CTf': 887, 'CTr': 893, 'RTf': 903, 'RTr': 909, 'LA': 926, 'RA': 942, 'LL': 962, 'RL': 978}
    b = {k: bar(x) for k, x in cols.items()}
    tot = {k: g + y for k, (g, y) in b.items()}
    c(abs(tot['H'] - 26) <= 1 and abs(tot['CTf'] - 65) <= 1 and abs(tot['LL'] - 65) <= 1 and abs(tot['LTf'] - 45) <= 1
      and abs(tot['LA'] - 45) <= 1 and abs(tot['CTr'] - 20) <= 1, 'full lengths as DOSBox (H 26, CT / legs 65, sides / arms 45, rears 20)', str(tot))
    c(b['LTf'][1] == 0 and b['CTf'][1] == 0, 'the left pair and the CT untouched', str(b))
    c(abs(b['RTf'][0] - 21) <= 2 and abs(tot['RTf'] - 45) <= 1, 'location 2 hit: the RIGHT pair green 64 - 34 = 30 x 40 / 92 -> 21 px, the rest yellow', str(b['RTf']))



@sequence
def walk_keys_hold_airborne(c):
    """user (2026-10-20): "when jump jetting in the air ... the walking animations continue to happen". The engine holds
    the walk keys while the jets fire with fuel left (0x1001a180 0x1001a688 clears object +0x80 bit 0) and while the feet
    end the frame more than the centre height c[0x33] over the ground (0x10019310 0x10019df2; DOS 0x26990 / 0x27785 the
    same); the key player 0x1000dec0 then only sets the bit again: key and pose held, the frame's time dropped, no key
    starts (no footstep), and it plays on after touch-down. DOSBox HEIDSCN1 (HEIDUSER Nova), walking at 6, J held 1 s,
    side camera: the legs keep one pose from the first jet frame to touch-down (21 m up), then walk on. Here the Nova in
    ORANSCN1 walking at 6, J held 1 s; and YELL's disarmed Jenner (actor 2) jumping on its own (ai_jump_glide)"""
    r = c.run(secs=UP + 12, keys=[(UP, '6')], hold=[(UP + 4, UP + 5, 'j')], dump='/0.05', mission='ORANSCN1',
              mech='nova/nva00std', env={'MW2_SFX_LOG': '1'})
    walk = [s['pkey'] for s in r.span(UP + 2, UP + 4)]
    c(len(set(walk)) > 10, 'walking: the keys play', '%d poses' % len(set(walk)))
    held = [s for s in r.span(UP + 4.1, UP + 12) if s.get('aheld')]
    air = [s for s in r.span(UP + 4.1, UP + 12) if s['y'] - s['gnd'] > 600]
    c(air and all(s.get('aheld') for s in air), 'airborne above the centre height: held every frame', '%d / %d' % (len(held), len(air)))
    jet = [s for s in r.span(UP + 4.1, UP + 4.9)]
    c(jet and all(s.get('aheld') for s in jet), 'jets firing (low down too): held', str([round(s['y'] - s['gnd']) for s in jet[:4]]))
    if held:
        keys = set(round(s['pkey'], 3) for s in held)
        c(len(keys) <= 2, 'one pose all through the hold (the frame it begins at most)', str(sorted(keys)))
        t0, t1 = held[0]['t'], held[-1]['t']
        steps = [float(m.group(1)) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd 214\b', r.out)]
        c(steps and not [t for t in steps if t0 + 0.06 < t < t1], 'no footstep in the air', '%s in %.2f..%.2f' % (steps, t0, t1))
        after = [s['pkey'] for s in r.span(t1 + 0.3, t1 + 2.5)]
        c(len(set(after)) > 10, 'landed: the keys play on', '%d poses' % len(set(after)))
        c(steps and [t for t in steps if t > t1], 'landed: footsteps again', str(steps[-3:]))
        low = [s for s in r.span(t1 - 1, t1 + 0.3) if not s.get('aheld') and 1 < s['y'] - s['gnd'] <= 500]
        c(all(not s.get('aheld') for s in low), 'falling within the centre height, jets off: playing', '%d frames' % len(low))
    env = {'MW2_TEST_DISARM': '12:2', 'MW2_START': '330000,262000', 'MW2_START_HEADING': 180, 'MW2_TEST_RNG': '11.9:1',
           'MW2_TEST_WATCH': '1:2', 'MW2_ANIM_TRACE': '2'}
    a = c.run('_ai', secs=30, env=env)
    rows = [(float(m.group(1)), int(m.group(2)), int(m.group(3)), float(m.group(4)), float(m.group(5)), float(m.group(6)))
            for m in re.finditer(r'^anim ([\d.]+)s actor 2 held (\d) vy \S+ fuel \S+ jet (-?\d) y (-?[\d.]+) ground (-?[\d.]+) throttle \S+ key (-?[\d.]+)', a.out, re.M)]
    up = [x for x in rows if x[3] - x[4] > 600]
    c(up and all(x[1] for x in up), 'AI: held above its centre height', '%d rows' % len(up))
    runs, cur = [], []
    for x in rows:
        if x[1]: cur.append(x[5])
        elif cur: runs.append(cur); cur = []
    c(runs and all(len(set(rn[1:])) <= 1 for rn in runs), 'AI: one pose through each hold', str([sorted(set(rn))[:3] for rn in runs][:4]))


@sequence
def dos_sky_banded_smooth(c):
    """port option (user request 2026-10-21) dos_sky=banded | smooth, the DOS renderer only. banded (default) = MW2.EXE:
    the haze band (0x3c000 -> 0x59e77 with dither 0x8000) in the palette's 0xE0-0xEE, each step a flat band and a
    1-pixel checkerboard of it and the next - DOSBox RUSTSCN1 / YELLSCN1 at 1024 x 768 (start pose) matches the port row
    for row (docs: /tmp/SK captures); smooth: the same colours blended - no checkerboard, a monotonic gradient of many
    colours, each flat band's middle row the banded colour; both follow the palette (light amplification's INFRARED slot).
    The GRAPHICS page's first row in a DOS mission is DOS sky (Banded / Smooth), kept in mw2port.cfg (dos_sky=).
    Since session 16 (GD) the option is dos_shading=dithered | smooth (DOS shading: Dithered / Smooth) and covers the
    Gouraud polygons too (dos_shading_dither); dos_sky= is still read"""
    import numpy as np
    def sky(path):   # the sky between the cockpit struts: x 440-600, rows 170-360 of 1024 x 768 (RUST: all band)
        if not path or not os.path.exists(path):
            return None
        w, h, px = ppm(path)
        return np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[170:360, 440:600].astype(np.int32)
    def checker_rows(a):   # rows of exactly two colours alternating pixel by pixel
        n = 0
        for row in a:
            k = np.unique(row.reshape(-1, 3), axis=0)
            if len(k) == 2 and (row[0::2] == row[0]).all() and (row[1::2] == row[1]).all() and (row[0] != row[1]).any():
                n += 1
        return n
    def flat_mids(a):   # the middle row of each run of 4+ uniform rows
        uni = [(row == row[0]).all() for row in a]
        mids, k = [], 0
        while k < len(uni):
            if uni[k]:
                j = k
                while j < len(uni) and uni[j] and (a[j][0] == a[k][0]).all():
                    j += 1
                if j - k >= 4:
                    mids.append((k + j) // 2)
                k = j
            else:
                k += 1
        return mids
    base = dict(secs=3, throttle=0, nostart=True, mission='RUSTSCN1', size='1024x768', dos_look=True)
    res = {}
    for mode, extra in (('banded', {}), ('smooth', {'MW2_DOS_SKY': 'smooth'}), ('banded_amp', {'MW2_VISION': '1'}),
                        ('smooth_amp', {'MW2_DOS_SKY': 'smooth', 'MW2_VISION': '1'})):
        r = c.run('_' + mode, shots=[(2.6, 'sky')], env=extra, **base)
        res[mode] = sky(r.shots.get('sky'))
        c(res[mode] is not None, mode + ': picture')
    if any(v is None for v in res.values()):
        return
    for tag in ('', '_amp'):
        b, s = res['banded' + tag], res['smooth' + tag]
        nb = len(np.unique(b.reshape(-1, 3), axis=0))
        ns = len(np.unique(s.reshape(-1, 3), axis=0))
        cb, cs = checker_rows(b), checker_rows(s)
        c(3 <= nb <= 15, 'banded%s: the palette steps only (at most 15 colours)' % tag, '%d colours' % nb)
        c(cb >= 40, 'banded%s: the checkerboard rows between the flat bands (as DOS)' % tag, '%d rows' % cb)
        c(cs == 0 and all((row == row[0]).all() for row in s), 'smooth%s: no checkerboard, every row one colour' % tag, '%d checker rows' % cs)
        c(ns >= 3 * nb, 'smooth%s: many more colours than the steps' % tag, '%d vs %d' % (ns, nb))
        col = s[:, 80, :]
        lum = col[:, 0] * 3 + col[:, 1] * 6 + col[:, 2]
        d = np.diff(lum)
        mono = (d >= 0).all() or (d <= 0).all()
        if not mono:   # a hue change with level luminance: per channel, each channel one way
            mono = all((np.diff(col[:, k]) >= 0).all() or (np.diff(col[:, k]) <= 0).all() for k in range(3))
        c(mono, 'smooth%s: a monotonic gradient down the band' % tag, str(col[::20].tolist()))
        mids = flat_mids(b)
        bad = [(m, b[m, 0].tolist(), s[m, 0].tolist()) for m in mids if np.abs(b[m, 0] - s[m, 0]).max() > 3]
        c(len(mids) >= 4 and not bad, 'banded%s / smooth: the same colour in the middle of each flat band' % tag, '%d bands, off: %s' % (len(mids), bad[:3]))
    g, r_ = res['smooth_amp'][..., 1].mean(), res['smooth_amp'][..., 0].mean()
    c(g > r_ and res['smooth'][..., 0].mean() > res['smooth'][..., 1].mean(), 'smooth follows the palette: light amplification turns the sky green',
      'amp R %.0f G %.0f' % (r_, g))
    # the GRAPHICS page in a DOS mission: Esc, 2 (Graphics), 1 (DOS shading: Dithered -> Smooth), 0 (Accept), Esc (close)
    r = c.run('_menu', shots=[(0.8, 'before'), (4.5, 'after')], keys=[(1, 'esc'), (1.5, '2'), (2, '1'), (2.5, '0'), (3, 'esc')],
              **dict(base, secs=5))
    a0, a1 = sky(r.shots.get('before')), sky(r.shots.get('after'))
    c(a0 is not None and checker_rows(a0) >= 40, 'menu: banded before', str(checker_rows(a0) if a0 is not None else None))
    c(a1 is not None and checker_rows(a1) == 0 and len(np.unique(a1.reshape(-1, 3), axis=0)) > 30, 'menu: smooth once accepted',
      str(len(np.unique(a1.reshape(-1, 3), axis=0)) if a1 is not None else None))
    with open(os.path.join(OUT, c.name + '_menu', 'mw2port.cfg')) as f:
        cfg = f.read()
    c(re.search(r'^dos_shading=smooth$', cfg, re.M) is not None, 'kept in mw2port.cfg (dos_shading=smooth)', cfg.replace('\n', ' | '))



@sequence
def ai_fire_line_units(c):
    """the AI's fire decision (0x100231a0 -> 0x10015090, pilots below level 5) tests the line from the unit to its target
    against the whole collision list (0x100103e0, the unit itself skipped): units and world objects together, and only
    the target struck first lets it fire (object +2 bit 0x100 / controller +0xdc bit 0x200: the piece's owner +0x14 is
    the target) - the port had tested the world only, so an AI fired through a friend in its way. AQUASCN1 before the
    attackers move off (~7 s): the Stormcrow (106500, -20000) stands 35 m west of the Gargoyle (110000, -20000); with
    the player 400 m east on that line the Gargoyle stands in the Stormcrow's line, not off it"""
    r = c.run('_line', secs=4, throttle=0, twist=0, mission='AQUASCN1', edition='dos', dump='/1',
              env={'MW2_START': '150000,-20000', 'MW2_TEST_FIRELINE': '3:0,3.1:1'})
    fl = dict((int(m.group(1)), int(m.group(2))) for m in re.finditer(r'^fireline (\d+) (-?\d+)', r.out, re.M))
    c(fl.get(0) == 1, 'the Gargoyle (in front): its line to the player clear', str(fl))
    c(fl.get(1) == 0, 'the Stormcrow behind it: the Gargoyle struck first - no fire', str(fl))
    r = c.run('_off', secs=4, throttle=0, twist=0, mission='AQUASCN1', edition='dos', dump='/1',
              env={'MW2_START': '150000,-8000', 'MW2_TEST_FIRELINE': '3:0,3.1:1'})
    fl = dict((int(m.group(1)), int(m.group(2))) for m in re.finditer(r'^fireline (\d+) (-?\d+)', r.out, re.M))
    c(fl.get(0) == 1 and fl.get(1) == 1, 'the player 120 m off that line: both clear', str(fl))

@sequence
def dos_shading_dither(c):
    """the DOS renderer's Gouraud polygons dithered as MW2.EXE 0x59e77 fills them (session 16, agent GD): vertices
    rounded to whole pixels (0x3dfb7), each edge from its upper vertex's x / c + 0x8000, the span stepped per pixel pair,
    the even pixel (from the span's left end) at + 0x7fff, the odd at + 0, swapped every row from the polygon's top
    (0x3bd6b / 0x5a1d0..0x5a320): a 1-pixel checkerboard of n / n + 1 where the shade's fraction is under 0.5, flat
    n + 1 above, its phase per polygon. DOSBox RUSTSCN1 1024 x 768 at rest (docs/reference/dos_shading_rust_dosbox.png:
    the cockpit's top bar and strut tops, x 395-630, rows 100-170): the port before drew them undithered and darker -
    22 % of the bar's pixels as DOS, now 98 % (the rest: the struts' edges a pixel off). dos_shading=smooth (the port's
    option, not the original): the same mean, blended - no checkerboard"""
    from PIL import Image
    import numpy as np
    ref = np.array(Image.open(os.path.join(REPO, 'docs', 'reference', 'dos_shading_rust_dosbox.png')).convert('RGB')).astype(np.int32)
    def crop(r, name, box=(100, 170, 395, 630)):
        path = r.shots.get(name)
        if not path or not os.path.exists(path):
            return None
        w, h, px = ppm(path)
        return np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[box[0]:box[1], box[2]:box[3]].astype(np.int32)
    def checker_runs(a):   # pixels in a run of 6+ that alternate between two colours pixel by pixel, n / n+1 rows apart too
        n = 0
        for row in a:
            same2 = (row[2:] == row[:-2]).all(1) & (row[1:-1] != row[:-2]).any(1)
            run = 0
            for v in same2:
                run = run + 1 if v else 0
                n += run >= 4
        return n
    base = dict(secs=3, throttle=0, nostart=True, mission='RUSTSCN1', mech='maddog/mdg00std', size='1024x768', dos_look=True)
    rd = c.run('_dithered', shots=[(2.6, 'cp')], **base)
    rs = c.run('_smooth', shots=[(2.6, 'cp')], env={'MW2_DOS_SHADING': 'smooth'}, **base)
    a, b = crop(rd, 'cp'), crop(rs, 'cp')
    c(a is not None and b is not None, 'pictures')
    if a is None or b is None:
        return
    bar = (slice(12, 66), slice(25, 205))   # the top bar: rows 112-166, x 420-600
    agree_bar = (a[bar] == ref[bar]).all(2).mean()
    agree_all = (a == ref).all(2).mean()
    c(agree_bar >= 0.95, 'the top bar pixel for pixel as DOSBox (dither, phase, rounding)', '%.4f (before: 0.22)' % agree_bar)
    c(agree_all >= 0.90, 'bar and strut tops as DOSBox', '%.4f (before: 0.39)' % agree_all)
    ma, mr = a[bar].reshape(-1, 3).mean(0), ref[bar].reshape(-1, 3).mean(0)
    c(np.abs(ma - mr).max() <= 0.5, 'the bar\'s mean colour as DOS (was a palette step darker)', '%s vs %s' % (ma.round(1).tolist(), mr.round(1).tolist()))
    nck = checker_runs(a)
    c(nck >= 3000, 'checkerboards in the cockpit (1-pixel, two colours)', '%d (DOSBox 4969; before 1100: the sky band only)' % nck)
    nsm = checker_runs(b)
    ms = b[bar].reshape(-1, 3).mean(0)
    c(nsm == 0, 'smooth: no checkerboard', str(nsm))
    c(np.abs(ms - ma).max() <= 2.0, 'smooth: the dither\'s mean', '%s vs %s' % (ms.round(1).tolist(), ma.round(1).tolist()))
    # any size: the checker per output pixel (640 x 480: the bar at half the size, still 1-pixel cells)
    r6 = c.run('_640', shots=[(2.6, 'cp')], **dict(base, size='640x480'))
    a6 = crop(r6, 'cp', (72, 102, 265, 372))   # (the bar: 1224 run pixels; before 0)
    c(a6 is not None and checker_runs(a6) >= 500, '640 x 480: 1-pixel checkerboards in the bar', str(checker_runs(a6) if a6 is not None else None))



@sequence
def tab_in_mission_no_reload(c):
    """user report 2026-10-21: Cmd+Tab restarted the mission - the viewer's Tab (next mech, reload) was live in missions.
    Tab in a mission now does nothing: the player keeps walking, the mission clock runs on (no reload back to 0)"""
    r = c.run(secs=UP + 9, keys=[(UP, '0'), (UP + 3, 'tab'), (UP + 4, 'tab')], dump='/0.5')
    a, b = r.at(UP + 2.5), r.at(UP + 8)
    c(a and b and b['t'] > a['t'] + 4.5, 'the mission runs on after Tab (no reload)', '%s -> %s' % (a and a.get('t'), b and b.get('t')))
    c(a and b and abs(b.get('x', 0) - a.get('x', 0)) + abs(b.get('z', 0) - a.get('z', 0)) > 500, 'the player keeps walking (not reset to the start)',
      '%s,%s -> %s,%s' % (a and a.get('x'), a and a.get('z'), b and b.get('x'), b and b.get('z')))

@sequence
def sable_flame_dome_defenders_engage(c):
    """The Falcon star can acquire the player while its DEFEND order is active."""
    r = c.run(secs=25, throttle=0, mission='SABLSCN1', nostart=True,
              env={'MW2_TEST_PLACE_PLAYER': '1:-51500:30065', 'MW2_TEST_PASSIVE': '1', 'MW2_AI_AIM_TRACE': '1'})
    hits = re.findall(r'^plhit [\d.]+ from ([123]) w ', r.out, re.M)
    c(len(set(hits)) >= 2, 'multiple defenders reach and hit the player', str(hits))


@sequence
def sable_flame_dropship_damage(c):
    """Normal weapons can destroy Sable Flame's dropship, including shots into offset hull sections."""
    r = c.run(secs=27, throttle=0, fire=1, mission='SABLSCN1', nostart=True, dos_look=True, dump='/0.25',
              env={'MW2_TEST_AIM': '8,13000,0', 'MW2_TEST_WATCH': '0:8',
                   'MW2_TEST_TARGET': '8', 'MW2_TEST_PASSIVE': '1'})
    initial = r.at(1).get('tgt_health', 0)
    damaged = r.at(16).get('tgt_health', 0)
    c(initial > 7000 and 0 < damaged < 0.9 * initial,
      'player fire removes at least ten percent of the stock Falcon dropship hull', f'{initial} -> {damaged}')
    c(any(state.get('a_gone') == 0x12 and state.get('a_dead') == 0 for state in r.states),
      'the outer sections can break before the centre fails, as in DOS')
    c(r.last.get('a_dead') == 1, 'the dropship is destroyed by sustained player fire', str(r.last.get('a_armor')))


@sequence
def sable_flame_dropship_broadside(c):
    """At 100 m a stationary Timber Wolf takes return fire and sees its hits change the hull colour."""
    for actor, heading, fps in ((8, 90, 30), (9, 229, 120)):
        captures = [(4.8, 'pristine'), (21, 'damage')]
        if actor == 8:
            # A near-field PPC blast can cover the world view during return fire.
            captures.extend(((13, 'hull_midfight'), (19, 'hull_early'), (20, 'hull_late')))
        r = c.run('_%d' % actor, secs=22, throttle=0, mission='SABLSCN1', nostart=True, dos_look=True,
                  keys=[(0.15, 'w'), (4, 'backslash')], hold=pulses(5, 22, 'space', 2, 0.12),
                  size='320x200', shots=captures, dump='/1',
                  env={'MW2_TEST_AIM': f'{actor},10000,0,{heading}', 'MW2_TEST_TARGET': actor,
                       'MW2_TEST_WATCH': f'0:{actor}', 'MW2_AI_AIM_TRACE': 1, 'MW2_TEST_FPS': fps})
        shots = re.findall(r'^aishot \d+ actor %d w ' % actor, r.out, re.M)
        hits = re.findall(r'^plhit [\d.]+ from %d w ' % actor, r.out, re.M)
        c(len(shots) >= 10 and len(hits) >= len(shots) / 2,
          f'DropShip {actor} hits the stationary player from the flank at {fps} fps', f'{len(hits)} hits in {len(shots)} shots')
        c(r.at(5).get('a_health', 0) - r.at(21).get('a_health', 9999) > 250,
          f'DropShip {actor} takes damage from the stock Timber Wolf')
        def yellow(shot, box):
            return count_px(r.shots.get(shot), lambda red, green, blue: (red > 160) & (green > 120) & (blue < 65), box)
        target_display = (0.107, 0.73, 0.255, 0.918)
        before, after = (yellow(shot, target_display) for shot in ('pristine', 'damage'))
        c(before >= 0 and after - before > 100, f'DropShip {actor} target display changes to yellow', f'{before} -> {after} pixels')
        if actor == 8:
            hull = (0.26, 0.44, 0.71, 0.66)
            before = yellow('pristine', hull)
            after = max(yellow(shot, hull) for shot in ('hull_midfight', 'hull_early', 'hull_late', 'damage'))
            c(before >= 0 and after - before > 400, 'Image Enhancement shows the hull damage', f'{before} -> {after} pixels')


@sequence
def sable_flame_lrm_final_step(c):
    """A locked LRM can reach the DropShip on the flight update that expires it."""
    select = [(0.4 + 0.3 * i, 0.51 + 0.3 * i, 'enter') for i in range(7)]
    for look, distance, hits in ((None, 93000, 20), ('pvr', 94000, 8), ('pvr', 97000, 0)):
        r = c.run(f'_{distance}', secs=14, throttle=0, mission='SABLSCN1', nostart=True, look=look,
                  hold=select + [(6, 6.12, 'space')], keys=[(6.4, 'f10')], dump='/0.4',
                  env={'MW2_TEST_AIM': f'8,{distance},0,90', 'MW2_TEST_TARGET': '8',
                       'MW2_TEST_WATCH': '0:8', 'MW2_TEST_PASSIVE': '1', 'MW2_MISSILE_TRACE': '1',
                       'MW2_TEST_FPS': '30'})
        c(r.at(5.6).get('lock', 0) & 0x80, 'the LRM has a full lock before launch')
        missiles = re.findall(r'^missile [\d.]+ id (\d+) w 0 at .* homing 8$', r.out, re.M)
        c(len(set(missiles)) == 20, 'all twenty LRMs guide toward the DropShip')
        impacts = re.findall(r'^mhit [\d.]+ unit 8 ', r.out, re.M)
        c(len(impacts) == hits, f'{distance / 100:g} m produces {hits} hull hits', str(len(impacts)))
        c((r.last.get('a_health', 0) < r.at(5.6).get('a_health', 0)) == (hits > 0),
          'the hull loses health only when missiles reach it')


@sequence
def burning_chrome_lrm_hull(c):
    """Follow a locked volley from the west approach to Burning Chrome's dropship."""
    select = [(0.4 + 0.3 * i, 0.51 + 0.3 * i, 'enter') for i in range(7)]
    for look, fps in ((None, 30), ('pvr', 120)):
        replay = c.run(f'_{fps}', secs=13, throttle=0, mission='GREYSCN1', nostart=True, look=look,
                       hold=select + [(5.5, 5.62, 'space')], keys=[(5.8, 'f10')], dump='/0.15',
                       env={'MW2_TEST_AIM': '8,90000,0,90', 'MW2_TEST_TARGET': 8,
                            'MW2_TEST_WATCH': '0:8', 'MW2_TEST_PASSIVE': 1, 'MW2_MISSILE_TRACE': 1,
                            'MW2_TEST_FPS': fps, 'SDL_AUDIODRIVER': 'none'})
        c(replay.at(5.3).get('lock', 0) & 0x80, f'{fps} FPS: the stock Timber Wolf has a lock')
        c(any(s.get('follow', 0) for s in replay.states), f'{fps} FPS: F10 tracks a launched missile')
        impacts = [int(y) for y in re.findall(r'^mhit [\d.]+ unit 8 group \d+ prox \d+ up (-?\d+)', replay.out, re.M)]
        c(len(impacts) == 20 and all(1200 < y < 2150 for y in impacts),
          f'{fps} FPS: all missiles reach the ship along its hull', str(impacts))
        c(replay.at(5.3).get('a_health', 0) - replay.last.get('a_health', 0) == 40,
          f'{fps} FPS: the full LRM volley damages the dropship')


@sequence
def sable_flame_dropship_volley(c):
    """Replay the original DOS turret's PPC launch and first two laser hits."""
    frames = ' '.join(map(str, range(168, 3949, 14)))
    place = (1498 - 21) / 182
    run = c.run(secs=21.6, throttle=0, mission='SABLSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_TEST_PLACE_PLAYER': f'{place:.5f}:22621:150099',
                     'SDL_AUDIODRIVER': 'none', 'MW2_AI_AIM_TRACE': '1'})
    rays = re.findall(r'^aiaim ([\d.]+) actor 9 w (\d+) hit (\d+) dist \d+ range \d+ conv (\d+) '
                      r'eye (-?\d+ -?\d+ -?\d+) yaw ([-\d.]+) body [-\d.]+ pitch ([-\d.]+)$', run.out, re.M)
    c(rays[:3] == [
        ('17.77', '21', '0', '50000', '25844 2300 174510', '-169.47', '-4.15'),
        ('18.46', '25', '1', '23778', '25844 2300 174510', '-171.25', '-4.19'),
        ('18.77', '25', '1', '23783', '25844 2300 174510', '-171.65', '-4.20'),
    ], 'PPC and laser launches use the original eye, servo angles and range', str(rays[:3]))
    hits = re.findall(r'^plhit ([\d.]+) from 9 w 25 group (\d+) right -?\d+ up (\d+)', run.out, re.M)
    c(hits[:2] == [('18.92', '6', '451'), ('19.23', '6', '446')],
      'the first lasers hit the original left-arm hitbox at ticks 3444 and 3500', str(hits[:2]))
    c([time for time, *_ in rays[3:5]] == ['20.77', '21.08'],
      'the next volley keeps the DOS timing after the PPC strikes the ground', str(rays[3:5]))
    cameras = {round(s['now'] * 182 / 1000): (s['cam_x'], s['cam_y'], s['cam_z'], s['jolt']) for s in run.states}
    expected = {
        3444: (22765, 931, 149978, 0.0),
        3458: (22766, 931, 149987, 1.70),
        3472: (22766, 931, 149992, 2.74),
        3486: (22766, 931, 149992, 2.74),
        3500: (22766, 931, 149988, 1.98),
        3570: (22766, 931, 149977, -0.40),
        3626: (22766, 931, 149977, -0.09),
        3640: (22765, 931, 149978, 0.0),
    }
    actual = {tick: cameras.get(tick) for tick in expected}
    c(actual == expected, 'the cockpit reproduces the first laser hit’s DOS camera motion', str(actual))


@sequence
def dropship_flies_at_centre(c):
    """aircraft (GP class 5) and dropships (class 8) hang from their centre - the feet + MGEO int[0] (DROPA 7500, AIRCRFTX
    7500): DOSBox TAUPSCN1 shows the Wolf Dropship about 75 m up from the start, crossing over the player and flying away
    high (the port drew it on the ground, into the hill); the repair vehicle (class 2) stays on its feet"""
    r = c.run(secs=30, throttle=0, mission='TAUPSCN1', dump='/1', env={'MW2_TEST_WATCH': '0.1:2'})
    st = [s for s in r.states if 'a_draw' in s]
    c(len(st) > 20, 'dropship watched', str(len(st)))
    lift = [s['a_draw'] - s['a_y'] for s in st]
    c(lift and all(abs(d - 7500) <= 1 for d in lift), 'drawn 75 m over its feet', str(lift[:5]))
    moved = [s for s in st if s['a_z'] < 40000]
    c(moved, 'it flies off (towards -2000 m, -2000 m)', str([(s['t'], s['a_x'], s['a_z']) for s in st[-2:]]))
    r2 = c.run(suffix='veh', secs=3, throttle=0, mission='TAUPSCN1', dump='/1', env={'MW2_TEST_WATCH': '0.1:1'})
    st2 = [s for s in r2.states if 'a_draw' in s]
    c(st2 and all(abs(s['a_draw'] - s['a_y']) <= 1 for s in st2), 'the repair vehicle stands on its feet',
      str([(s['a_draw'], s['a_y']) for s in st2[:3]]))



def _shell_env(d, **kw):
    e = dict(os.environ, **HEADLESS, MW2_CONFIG=os.path.join(d, 'x.cfg'),
             MW2_BITMAP_TEXT='1')
    e.update({k: str(v) for k, v in kw.items()})
    return e


@sequence
def shell_global_menu(c):
    """agent SH: the global menu (MW2SHELL FUN_000258e0): shell image 7 at (198,116), six items centred on x 320 at y 157 +
    33 k, grey font 0x1f / the selected white 0x1e; on opening (and after a sub-screen) item 0 unless the pointer is on
    an item (boxes x 198..441, y item -16..+16 inclusive); keypad 8 / 4 previous, 6 / 2 next (wrapping); Enter picks;
    a left press off the items, a right press or Esc closes; COMBAT VARIABLES / COCKPIT CONTROLS / HALL OF HONOR /
    THE KESHIK return to the menu, FLEE TO DOS's No too; NEW ALLEGIANCE -> 8. DOSBox: docs/reference/dos_global_menu.png
    (opened with the pointer at the centre: COCKPIT CONTROLS), dos_global_menu_after_cv.png (back from Combat Variables
    with the pointer on its item)"""
    from PIL import Image
    import numpy as np
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, 'shell_global_menu')
    os.makedirs(d, exist_ok=True)
    ref = os.path.join(REPO, 'docs', 'reference')

    def menu(name, events, mouse='600,30'):
        out = os.path.join(d, name + '.ppm')
        e = _shell_env(d, MW2_SHELL_SCREEN=8, MW2_SHELL_FRAMES=2, MW2_SHELL_MOUSE=mouse, MW2_SHELL_MENU_EVENTS=events, MW2_SHELL_SHOT=out)
        r = subprocess.run([shell, mech2], env=e, capture_output=True, text=True, timeout=120)
        return [l[6:] for l in r.stdout.splitlines() if l.startswith('menu: ')], out

    def same(out, refn, mask=None):
        if not os.path.exists(out):
            return -1
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        diff = np.abs(a - b).max(2) > 6
        diff[314:329, 198:442] = False   # the port names the host OS in the exit label
        if mask:
            x0, y0, x1, y1 = mask
            diff[y0:y1, x0:x1] = False   # the DOS mouse pointer
        return int(diff[116:364, 198:442].sum())

    log, out = menu('open', '', mouse='320,239')
    c(log[:1] == ['open sel=2'], 'opened with the pointer on COCKPIT CONTROLS: selected', str(log))
    n = same(out, 'dos_global_menu.png')
    c(n == 0, 'panel and items match DOSBox', '%d px differ' % n)
    log, out = menu('after_cv', 'm320,190;l320,190')
    c(log == ['open sel=0', 'choose 1', 'open sel=1', 'sel=1 result=-1'], 'COMBAT VARIABLES returns to the menu, the item under the pointer selected', str(log))
    n = same(out, 'dos_global_menu_after_cv.png', (318, 188, 352, 218))
    c(n == 0, 'after Combat Variables: matches DOSBox', '%d px differ' % n)
    for ev, want, what in (('kkp2;kkp6;kkp8', 'sel=1 result=-1', 'keypad 2 / 6 next, 8 previous'),
                           ('kkp4', 'sel=5 result=-1', 'keypad 4 wraps to FLEE TO DOS'),
                           ('kdown;kright;kup;kleft;kleft', 'sel=5 result=-1', 'the grey arrows too (port)'),
                           ('m320,173', 'sel=0 result=-1', 'y 173 is still item 0 (inclusive box)'),
                           ('m320,174', 'sel=1 result=-1', 'y 174 is item 1'),
                           ('m320,250;m600,30', 'sel=3 result=-1', 'the pointer off the items keeps the selection'),
                           ('l320,125', 'sel=0 result=-1 closed', 'a left press off the items closes'),
                           ('r', 'sel=0 result=-1 closed', 'a right press closes'),
                           ('kesc', 'sel=0 result=-1 closed', 'Esc closes'),
                           ('kx', 'sel=0 result=-1', 'another key does nothing'),
                           ('kenter', 'sel=0 result=8', 'Enter on NEW ALLEGIANCE: the title (8)')):
        log, _ = menu('ev', ev)
        c(log[-1:] == [want], what, '%s -> %s' % (ev, log))
    log, _ = menu('hall', 'kkp2;kkp2;kkp2;kenter')
    c(log == ['open sel=0', 'choose 3', 'open sel=0', 'sel=0 result=-1'], 'HALL OF HONOR returns to the menu with item 0', str(log))
    log, _ = menu('flee', 'l320,322')
    c(log == ['open sel=0', 'choose 5', 'open sel=5', 'sel=5 result=-1'], "FLEE TO DOS: the dialog's No (default) returns to the menu", str(log))


@sequence
def shell_hall_of_honor(c):
    """agent SH: the Hall of Honor (MW2SHELL FUN_00028250): headings at x 0, 125, 200, 325, 400, 460, 520 (y 150, font
    0x1c), rows from y 182 every 16 in font 0x20, "----" with no mission done - pixel-identical to DOSBox
    (docs/reference/dos_hall_of_honor.png); all 20 records sorted by rank title, honor, missions done (FUN_000281e0) and
    the used ones among the first eight shown (a deleted record keeps its place)"""
    from PIL import Image
    import numpy as np
    import struct
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, 'shell_hall_of_honor')
    os.makedirs(d, exist_ok=True)
    out = os.path.join(d, 'hoh.ppm')
    # a registry of our own: a game folder of links to MECH2 with its own MW2REG.CFG
    g = os.path.join(d, 'game')
    if os.path.isdir(g):
        shutil.rmtree(g)
    os.makedirs(g)
    for f in os.listdir(mech2):
        if f.upper() != 'MW2REG.CFG':
            os.symlink(os.path.join(mech2, f), os.path.join(g, f))

    def rec(used, clan, done, title, honor, name):
        return struct.pack('<10i16si', used, 0, clan, done, title, honor, 0, 0, 0, 0, name.encode(), 0)

    def rows(recs):
        with open(os.path.join(g, 'MW2REG.CFG'), 'wb') as f:
            for r in recs + [rec(0, 0, 0, 0, 0, '')] * (20 - len(recs)):
                f.write(r)
        r = subprocess.run([shell, g], env=_shell_env(d, MW2_SHELL_HOH=1, MW2_SHELL_SHOT=out),
                           capture_output=True, text=True, timeout=120)
        return [l[5:] for l in r.stdout.splitlines() if l.startswith('hoh: ')]
    rows([rec(1, 0, 0, 0, 1850, 'MIKE')])
    if os.path.exists(out):
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(REPO, 'docs', 'reference', 'dos_hall_of_honor.png')).convert('RGB')).astype(int)
        n = int((np.abs(a - b).max(2) > 6)[100:340].sum())   # above: the logo clip's frame; below: the DOS pointer
        c(n == 0, 'headings and the reference pilot\'s row match DOSBox', '%d px differ' % n)
    else:
        c(False, 'rendered')
    got = rows([rec(1, 0, 2, 0, 1500, 'ALPHA'), rec(1, 1, 5, 1, 1000, 'BRAVO'), rec(0, 0, 9, 5, 9000, 'GONE'), rec(1, 0, 3, 0, 1500, 'CHARLIE')])
    c(got == ['BRAVO', 'CHARLIE', 'ALPHA'], 'rank title first, then honor, then missions done', str(got))
    got = rows([rec(0, 0, 9, 3, 5000, 'X%d' % k) for k in range(8)] + [rec(1, 0, 1, 0, 1200, 'LAST')])
    c(got == [], 'eight deleted records ahead of the only pilot: no rows (as the original)', str(got))



@sequence
def shell_button_clips_and_labels(c):
    """agent SH: the Star Configuration's button clips (MW2SHELL 0x3b8f6..): MECH LAB's clip shown while the pointer is on
    it (context 2), a formation / starmate button's clip while the left button is held on it; hover labels without '~'
    in the original's tables drawn from their x (FUN_0003c2c0) - the Star Configuration's NEXT FORMATION / DELETE
    STARMATE, the clan hall's CADET TRAINING. DOSBox references docs/reference/dos_ia_star_config_*.png,
    dos_wolf_hall_cadet_label.png (compared outside the DOS mouse pointer)"""
    from PIL import Image
    import numpy as np
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(DISC, 'MECH2')
    d = os.path.join(OUT, 'shell_button_clips_and_labels')
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, 'x.cfg'), 'w') as config:
        config.write('install=%s\ncd=%s\n' % (mech2, DISC))
    ref = os.path.join(REPO, 'docs', 'reference')
    for name, screen, clan, mouse, held, refn, region, ptr in (
            ('lab_hover', 13, 2, '440,440', 0, 'dos_ia_star_config_lab_hover.png', (190, 412, 480, 480), (438, 438, 472, 468)),
            ('next_held', 13, 2, '280,445', 1, 'dos_ia_star_config_next_held.png', (190, 412, 480, 480), (278, 443, 312, 473)),
            ('delete_held', 13, 2, '215,445', 1, 'dos_ia_star_config_delete_held.png', (190, 412, 480, 480), (213, 443, 247, 473)),
            ('hall_cadet', 1, 0, '210,340', 0, 'dos_wolf_hall_cadet_label.png', (190, 320, 330, 345), (208, 338, 240, 365))):
        out = os.path.join(d, name + '.ppm')
        e = _shell_env(d, MW2_SHELL_SCREEN=screen, MW2_SHELL_CLAN=clan, MW2_SHELL_FRAMES=2, MW2_SHELL_MOUSE=mouse, MW2_SHELL_NOREG=1,
                       MW2_SHELL_SHOT=out)
        if held:
            e['MW2_SC_HELD'] = '1'
        subprocess.run([shell], env=e, capture_output=True, timeout=120)
        if not os.path.exists(out):
            c(False, '%s rendered' % name)
            continue
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        x0, y0, x1, y1 = region
        if screen == 1:   # the hall's clips move: compare the label's bright pixels only
            diff = (a.min(2) > 150) != (b.min(2) > 150)
        else:
            diff = np.abs(a - b).max(2) > 6
        px0, py0, px1, py1 = ptr
        diff[py0:py1, px0:px1] = False
        n = int(diff[y0:y1, x0:x1].sum())
        c(n == 0, '%s matches DOSBox' % name, '%d px differ' % n)


@sequence
def shell_mech_lab_traced(c):
    """agent SH: Mech Lab details traced in MW2SHELL: the variant list (FUN_00032870) offers only <code>00std, the
    archive's <code>NNstd and the player's <code>NNusr designs (not the TRN / AFU / DMG records); the header and 'Mech
    name (widgets 0x82e38 / 0x82e64) in shell font 0x1b with colour 1 -> 6 (remap 0xa5530): grey 170 in every context -
    DOSBox dos_mechlab_main.png (Wolf), dos_ia_mech_lab.png, dos_customize_0_engine.png; the armour diagram is the
    wwomp4ar panel's art with only the selected location's WWOMP4MP frame over it (0x2bd20) - dos_customize_4.png /
    _8.png; the main page counts MASC as equipment (0xa4850, Firemoth 1 t); critical texts "%s #%d", "%s", "Ammo (%s #%d)
    #%d" and the unassigned "%s #%d (%d)" (0x2cb30 / 0x2ccf0); the callsign is the slot's record name ("ENEMY 1" on the
    Instant Action enemy side, dos_ia_enemy_lab.png). DOSBox 2026-10-21: the Instant Action Kit Fox cycles Primary, Alt.
    Config A-D and back (five variants), the Nova the same"""
    from PIL import Image
    import numpy as np
    import struct
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    mech2 = os.path.join(DISC, 'MECH2')
    d = os.path.join(OUT, 'shell_mech_lab_traced')
    os.makedirs(d, exist_ok=True)
    ref = os.path.join(REPO, 'docs', 'reference')
    game = os.path.join(d, 'game')
    if os.path.isdir(game):
        shutil.rmtree(game)
    os.makedirs(game)
    for f in os.listdir(mech2):
        if f.upper() not in ('MW2REG.CFG', 'MW2PRM.CFG'):
            os.symlink(os.path.join(mech2, f), os.path.join(game, f))
    with open(os.path.join(game, 'MW2REG.CFG'), 'wb') as f:
        f.write(struct.pack('<10i16si', 1, 1, 0, 0, 0, 1850, 0, 0, 0, 0, b'MIKE', 0) + bytes(19 * 60))
    prm = bytearray(0x218)
    prm[0x38:0x3d] = b'MIKE\0'
    struct.pack_into('<I', prm, 0x114, 0xffffffff)
    with open(os.path.join(game, 'MW2PRM.CFG'), 'wb') as f:
        f.write(prm)
    with open(os.path.join(d, 'x.cfg'), 'w') as config:
        config.write('install=%s\ncd=%s\n' % (game, DISC))

    def run(name, **kw):
        out = os.path.join(d, name + '.ppm')
        r = subprocess.run([shell], env=_shell_env(d, MW2_SHELL_SHOT=out, **kw), capture_output=True, text=True, timeout=120)
        return r.stdout, out

    def differ(out, refn, y0, y1, x0, x1):
        if not os.path.exists(out):
            return -1
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        return int((np.abs(a - b).max(2) > 6)[y0:y1, x0:x1].sum())

    for k, code, n in ((0, 'frm', 5), (1, 'ktf', 5), (9, 'tbr', 5)):
        log, _ = run('variants%d' % k, MW2_SHELL_SCREEN=9, MW2_SHELL_CLAN=0, MW2_SHELL_FRAMES=2, MW2_SHELL_LAB_CHASSIS=k)
        v = [l.split()[2:] for l in log.splitlines() if l.startswith('lab variants:')]
        want = ['%s%02dstd' % (code, i) for i in range(n)]
        c(v[:1] == [want], '%s: the standard variants only' % code, str(v))
        if k == 0:
            m = [l for l in log.splitlines() if l.startswith('lab mass:')]
            c(m[:1] == ['lab mass: weapons 4.50 equipment 1.00 used 19.75'], 'Firemoth: MASC 1 t as equipment', str(m))
    for name, clan, refn in (('wolf', 0, 'dos_mechlab_main.png'), ('ia', 2, 'dos_ia_mech_lab.png'),
                             ('ia_enemy', 3, 'dos_ia_enemy_lab.png')):
        _, out = run(name, MW2_SHELL_SCREEN=9, MW2_SHELL_CLAN=clan, MW2_SHELL_FRAMES=2)
        n = differ(out, refn, 0, 45, 0, 600)   # header and name; the DOS pointer sits at the right edge
        c(n == 0, '%s lab header matches DOSBox' % name, '%d px differ' % n)
        if clan == 3:   # "CALLSIGN: ENEMY 1", the left panel's "Endo-S" note (0x2c210)
            n = differ(out, refn, 52, 300, 0, 210)
            c(n == 0, 'enemy lab left panel matches DOSBox', '%d px differ' % n)
    for page, refn, region, what in ((0, 'dos_customize_0_engine.png', (0, 45, 0, 600), 'CUSTOMIZING header'),
                                     (6, 'dos_customize_4.png', (52, 480, 216, 424), 'armour diagram'),
                                     (10, 'dos_customize_8.png', (52, 480, 216, 424), 'criticals diagram and slots')):
        _, out = run('page%d' % page, MW2_SHELL_LAB_EDIT='mdg00std', MW2_LAB_PAGE=page, MW2_SHELL_FRAMES=3)
        n = differ(out, refn, *region)
        c(n == 0, '%s matches DOSBox' % what, '%d px differ' % n)
    log, _ = run('crit', MW2_SHELL_LAB_EDIT='mdg00std', MW2_LAB_PAGE=10, MW2_LAB_LOC=4, MW2_LAB_UNASSIGN='4,5;1,8', MW2_SHELL_FRAMES=2)
    sl = [l[11:] for l in log.splitlines() if l.startswith('crit slot: ')]
    pl = [l[11:] for l in log.splitlines() if l.startswith('crit pool: ')]
    c(sl[:7] == ['Shoulder', 'Upper Arm Actuator', 'Lower Arm Actuator', 'Ferro-Fibrous', '-', '-', 'Pulse Laser (Medium) #1'],
      'location slots as the shell names them', str(sl))
    c(pl == ['Pulse Laser (Large) #1 (2)', 'Ammo (LRM 20 #1) #1 (1)'], 'unassigned items with their slot counts', str(pl))

@sequence
def overheat_alarm_latch(c):
    """agent SO: MECOVHW1 0xe9 and message 3 come only when the shutdown sequence (flag 4) starts with the latch 0x1000
    clear (0x10016153..0x1001617c; DOS 0x251c5..0x251f9); the latch clears only on a frame at or below 65 with no sequence
    pending (0x10016268; DOS 0x2530a). An override cooled to 60 and re-heated to 90 the very next frame starts a new
    sequence silently; cooled for longer, the next sequence sounds again"""
    def sounds(r, i):
        return [float(m.group(1)) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd %d ' % i, r.out)]
    for dos in (False, True):
        r = c.run('_dos' if dos else '_3d', secs=18, dos_look=dos, keys=[(10.5, 'o'), (12.0, 'o')], dump='/0.1',
                  env={'MW2_SFX_LOG': '1', 'MW2_TEST_HEAT': '10:85,11:60/90,13:60,14:90'})
        tag = 'DOS' if dos else '3D'
        al = sounds(r, 0xe9)
        seq = [now / 1000.0 for now, m in r.msgs if 'shutdown sequence initiated' in m.lower()]
        a, b = r.at(11.4), r.at(14.4)
        c(a.get('pend') == 1 and a.get('ovr') == 0, tag + ': the re-heat after the override started a new sequence', str(a))
        c(b.get('pend') == 1, tag + ': the later re-heat started one too', str(b))
        c(len(al) == 2 and al[0] < 10.6 and al[1] > 13.9, tag + ': MECOVHW1 at 10 s and 14 s only (not at the 11 s re-heat)', str(al))
        c(len(seq) == 2 and seq[0] < 10.6 and seq[1] > 13.9, tag + ': "Shutdown sequence initiated" at 10 s and 14 s only', str(seq))


@sequence
def object_sound_loop_runs(c):
    """agent SO: an object sound task (TSK type 4, 0x1000ec90 -> 0x10032cc0) does nothing on its first run (+0x18), then
    each run sets the loop's level and pan and a playback rate from the table 0x1024f738 [rand(10)] (0x10032c50; DOS
    0x41016 / 0x970d0): 9922..11907 Hz, re-drawn every run (DOSBox YELLSCN1 SB16, 6.0-7.5 s, 0.1 s windows: every clear
    JETTAXI fit (correlation >= 0.3, 9 of 31) within 20 Hz of a table rate - 10143 / 11246 / 10804 - and changing from
    window to window); YELLDRP1's JETTAXI (period 0) runs every frame"""
    table = {9922, 10143, 10364, 10584, 10804, 11025, 11246, 11466, 11686, 11907}
    for dos in (False, True):
        tag = 'DOS' if dos else '3D'
        r = c.run('_dos' if dos else '_3d', secs=4, throttle=0, dos_look=dos, env={'MW2_SFX_LOG': '1'})
        lp = [(float(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)))
              for m in re.finditer(r'LOOPLOG (-?[\d.]+) task \d+ jettaxi run (\d+) vol (\d+) rate (\d+)', r.out)]
        c(len(lp) > 60, tag + ': JETTAXI updated every frame (period 0)', str(len(lp)))
        first_run = 1 if dos else 2
        c(lp and lp[0][1] == first_run, tag + ': the first audible update matches setup timing', str(lp[:2]))
        rates = [x[3] for x in lp]
        c(rates and set(rates) <= table, tag + ': every rate from the table', str(sorted(set(rates) - table)))
        c(len(set(rates)) >= 8, tag + ': the rate re-drawn run by run', str(sorted(set(rates))))


@sequence
def overheat_alarm_dos_rules(c):
    """agent SO: the DOS edition's heat states (MW2.EXE 0x24f90) against the 3Dfx DLL's (0x10015f50). A jump straight
    past 100: DOS starts the sequence at once (heat >= 81 with flag 4 clear, whatever the heat above: message 3 and
    MECOVHW1 0xe9); the 3Dfx DLL's branch above 100 has no sequence start, so it begins only once the heat has fallen to
    100. A jump to 90 then a volley: DOS also gives the 66 warning (message 0 + MECOVHW1) on the volley's frame of net gain,
    as flag 4 is set and the heat is >= 66; the 3D editions' warning is reached only between 65 and 80 - one alarm"""
    def sounds(r, i):
        return [float(m.group(1)) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd %d ' % i, r.out)]
    for dos in (False, True):
        tag = 'DOS' if dos else '3D'
        r = c.run('_jump' + ('_dos' if dos else '_3d'), secs=16, dos_look=dos, dump='/0.1',
                  env={'MW2_SFX_LOG': '1', 'MW2_TEST_HEAT': '10:105'})
        al = sounds(r, 0xe9)
        pend = next((s2['t'] for s2 in r.states if s2.get('pend')), None)
        if dos:
            c(pend is not None and pend < 10.25, 'DOS: the jump past 100 starts the sequence at once', str(pend))
            c(len(al) == 1 and 9.95 <= al[0] < 10.2, 'DOS: MECOVHW1 with it', str(al))
        else:
            c(pend is not None and pend > 10.3, '3D: no sequence above 100 - it starts as the heat falls to 100', str(pend))
            c(len(al) == 1 and pend is not None and abs(al[0] - pend) < 0.15, '3D: MECOVHW1 as it starts', '%s vs %s' % (al, pend))
        r = c.run('_volley' + ('_dos' if dos else '_3d'), secs=14, dos_look=dos, dump='/0.1', keys=[(8.5, 'backslash')],
                  hold=[(10.4, 10.5, 'space')], env={'MW2_SFX_LOG': '1', 'MW2_TEST_HEAT': '10:90'})
        al = sounds(r, 0xe9)
        warn = [now / 1000.0 for now, m in r.msgs if 'heat level critical' in m.lower()]
        seq = [now / 1000.0 for now, m in r.msgs if 'shutdown sequence initiated' in m.lower()]
        c(len(seq) == 1 and seq[0] < 10.2, tag + ': the sequence at the jump to 90', str(seq))
        if dos:
            c(len(warn) == 1 and 10.35 <= warn[0] < 10.9, 'DOS: "Heat level critical" on the volley (flag 4 set, heat >= 66)', str(warn))
            c(len(al) == 2 and al[0] < 10.2 and 10.35 <= al[1] < 10.9, 'DOS: MECOVHW1 with the sequence and the warning', str(al))
        else:
            c(not warn, '3D: no warning above 80', str(warn))
            c(len(al) == 1 and al[0] < 10.2, '3D: MECOVHW1 with the sequence only', str(al))


@sequence
def dos_heat_shutdown_label(c):
    """The DOS cockpit shows the warning below the heat bar throughout the shutdown sequence."""
    r = c.run(secs=5, throttle=0, nostart=True, dos_look=True, size='640x480', dump='/0.1',
              keys=[(3, 'o')], env={'MW2_TEST_HEAT': '2:90,4:30'},
              shots=[(1, 'cold'), (2.5, 'pending'), (3.3, 'override'), (4.5, 'cooled')])
    label = (215 / 640, 442 / 480, 335 / 640, 454 / 480)
    red = lambda R, G, B: (R > 100) & (R > 2 * G) & (R > 2 * B)
    pixels = {name: count_px(r.shots[name], red, label) for name in ('cold', 'pending', 'override', 'cooled')}
    c(r.at(2.5).get('pend') and r.at(3.3).get('ovr') and not r.at(4.5).get('pend'),
      'heat starts the shutdown sequence, the pilot overrides it, and cooling clears it')
    c(pixels['cold'] == pixels['cooled'] == 0 and pixels['pending'] > 50 and pixels['override'] > 50,
      'the heat label is red during shutdown and override only', str(pixels))


@sequence
def dos_heat_shutdown_finishes_queued_move(c):
    """The movement pass keeps the drive already queued when the reactor shuts down."""
    ticks = range(168, 5489, 14)
    cases = (
        ('AMY_SCN1', '0', 'timbrwlf/tbr00std', {
            5376: (0, 73779, -74336), 5390: (1, 73731, -74320), 5404: (1, 73683, -74304),
            5418: (1, 73636, -74288), 5432: (1, 73592, -74273), 5488: (1, 73456, -74227),
        }),
        ('BLONSCN1', '1', 'maddog/mdg00std', {
            5376: (0, 44894, -29021), 5390: (1, 44895, -29059), 5404: (1, 44892, -29050),
            5418: (1, 44884, -29033), 5432: (1, 44874, -29012), 5488: (1, 44832, -28929),
        }),
    )
    for mission, clan, loadout, expected in cases:
        r = c.run('_' + mission, secs=30.18, twist=0, dos_look=True, mission=mission, mech=loadout,
                  keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
                  hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                        (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space')],
                  dump='/0.001', env={'MW2_CLAN': clan, 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                                       'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none'})
        states = {round(s['now'] * 182 / 1000): (s['shut'], s['x'], s['z']) for s in r.states}
        actual = {tick: states.get(tick) for tick in expected}
        c(actual == expected, f'{mission} coasts through the original shutdown positions', str(actual))


@sequence
def dos_volley_heat_cools_on_firing_update(c):
    """The Nova cools on the update it starts firing and restarts on the original tick."""
    frames = ' '.join(map(str, range(168, 6850, 14)))
    r = c.run(secs=37.62, twist=0, dos_look=True, mission='HEIDSCN1', mech='nova/nva00std',
              keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
              hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                    (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                    (5817 / 182, 6041 / 182, 'right'), (6293 / 182, 37.62, 'space')],
              dump='/0.001', env={'MW2_CLAN': '1', 'MW2_TEST_FRAME_TICKS': frames,
                                   'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none'})
    samples = {round(s['now'] * 182 / 1000): (s['pow'], s['heat']) for s in r.states}
    expected = {3976: (2, 0.0), 3990: (2, 2.2), 4004: (2, 4.5),
                6818: (3, 66.8), 6832: (1, 65.3), 6846: (1, 64.5)}
    actual = {tick: samples.get(tick) for tick in expected}
    c(actual == expected, 'heat and restart match the original controller updates', str(actual))


@sequence
def dos_heat_sink_uses_spawn_temperature(c):
    """DOS assigns cooling when it creates a unit, in scenario record order."""
    for mission, clan, rate in (('BRONSCN1', '1', 1200), ('SABLSCN1', '0', 2400)):
        r = c.run('_' + mission, secs=3.2, throttle=0, dos_look=True, nostart=True,
                  mission=mission, mech='maddog/mdg00std', dump='/0.05',
                  env={'MW2_CLAN': clan, 'MW2_TEST_HEAT': '1:61', 'SDL_AUDIODRIVER': 'none'})
        cooled = r.at(1.1)['heat'] - r.at(3.1)['heat']
        expected = rate * 364 / 65536
        c(abs(cooled - expected) < 0.25, f'{mission} uses its original Mad Dog cooling rate',
          f'{cooled:.1f} heat lost, expected {expected:.2f}')


@sequence
def dos_stationary_dropship_sphere_uses_integer_bounds(c):
    """The stationary dropship's type-6 sphere has the DOS model midpoint."""
    end = 3458
    run = c.run(secs=end / 182 + 0.01, twist=0, mission='TAN_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200', dump='/0.001',
                keys=[(1463 / 182, '5')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, end / 182, 'left')],
                env={'MW2_CLAN': '1', 'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none',
                     'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, end + 1, 14)))})
    expected = {3402: (-62072, -133060), 3416: (-62073, -133059),
                3430: (-62074, -133059), 3444: (-62074, -133059)}
    states = {round(s['now'] * 182 / 1000): (s['x'], s['z']) for s in run.states}
    actual = {tick: states.get(tick) for tick in expected}
    c(actual == expected, 'all four dropship contacts match the original positions', str(actual))


@sequence
def dos_recycling_missile_misses_startup_volley(c):
    """The DOS weapon pass checks the trigger before updating recycle states."""
    frames = ' '.join(map(str, range(168, 8037, 14)))
    r = c.run(secs=44.2, twist=0, dos_look=True, mission='TNW6SCN1', mech='timbrwlf/tbr01trn',
              keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
              hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                    (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                    (5817 / 182, 6041 / 182, 'right'), (6293 / 182, 8029 / 182, 'space')],
              dump='/0.001', env={'MW2_CLAN': '0', 'MW2_TEST_FRAME_TICKS': frames,
                                   'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none'})
    samples = {round(s['now'] * 182 / 1000): s for s in r.states}
    at = samples.get(7994, {})
    missile_states = [(state, ammo) for weapon, state, ammo, _ in at.get('w', []) if weapon == 2]
    c(missile_states == [(1, 110), (1, 110)], 'the LRMs have rearmed without joining the current salvo', str(missile_states))
    c(at.get('fired', 0) - samples.get(7980, {}).get('fired', 0) == 4, 'only the four ready weapons fire')


@sequence
def radar_zoom_per_mode(c):
    """x / Shift+x (0x10004040, DOS 0x12410) act on the shown radar's own descriptor (0x1024a760[mode] +0x18; small and
    large both 200000 = "R: 1.0km", min 50000, max 400000, reset once at the load 0x10003380), nothing with the radar off;
    F2 (0x10003fb0) does nothing in the satellite map. DOSBox YELLSCN1: x 500 m; F2 large "R: 1.0km"; F2 off; x; F2 small
    still "R: 500.0m"; F3, F2, F3: the small radar again"""
    t = UP + 1
    keys = [(t, 'x'), (t + 0.5, 'f2'), (t + 1, 'f2'), (t + 1.5, 'x'), (t + 2, 'f2'), (t + 2.5, 'f3'), (t + 3, 'f2'), (t + 3.5, 'f3'),
            (t + 4, 'f2'), (t + 4.5, 'shift+x'), (t + 5, 'f2'), (t + 5.5, 'f2')]
    r = c.run(secs=t + 6.2, keys=keys, dump='/0.1')
    got = [(r.at(tt + 0.25)['radar_mode'], r.at(tt + 0.25)['radar_i'], r.at(tt + 0.25)['satmap']) for tt, _ in keys]
    want = [(1, 1, 0), (2, 2, 0), (0, 2, 0), (0, 2, 0), (1, 1, 0), (1, 1, 1), (1, 1, 1), (1, 1, 0), (2, 2, 0), (2, 3, 0), (0, 2, 0), (1, 1, 0)]
    c(got == want, 'mode / range / satellite after each key', ' '.join('%s%s' % (k, g) for (_, k), g in zip(keys, got)))


@sequence
def external_world_structure(c):
    """A disk BWD supplies both the mesh and the GT hit points."""
    archive = os.path.join(GAME, '3d', 'models.prj')
    os.makedirs(OUT, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT) as tmp:
        record = os.path.join(tmp, 'ORANARE4.BWD')
        subprocess.run([os.path.join(REPO, 'prjtool'), 'extract', archive, 'BWD', 'ORANARE4', record],
                       check=True, capture_output=True)
        with open(record, 'rb') as source:
            payload = source.read()
    r = c.run(secs=0.5, mission='SWISSCN1', files={'INSTMAP1.BWD': payload},
              env={'MW2_TEST_BLD_LIST': '1'})
    c(re.search(r'^BLD \d+ hp=100 type=6 .*Tent/', r.out, re.M) is not None,
      'the archive model and objective metadata load from the external include')


@sequence
def inspect_structure_dos_radius(c):
    """INSPECT_TARGET on a structure: thing +0x10 + 200 m against the distance (3Dfx 0x1001d6xx, DOS 0x2a8d2). The 3Dfx DLL
    never sets +0x10 (200 m from the thing's point); DOS MW2.EXE sets it at the load to the model's bounding radius
    (0x4fdad: object model +0x40 from 0x37f60 - the vertex box's centre, the farthest vertex, rounded). ORANSCN1's pump
    station (structure 12, 205 m away), then i: 3Dfx edition r = 200 m - out of range; DOS look 200 m + its
    radius 10.89 m - inspected"""
    seen = {}
    for ed in ('enhanced', 'dos'):
        r = c.run('_' + ed, secs=11.4, mission='ORANSCN1',
                  env={'MW2_START': '89807,-9120', 'MW2_START_HEADING': 0, 'MW2_TEST_THING': '10.5:12'},
                  keys=[(11, 'i')], dump='/0.1', dos_look=(ed == 'dos'))
        m = re.findall(r'INSPECT_THING d=(\d+) r=(\d+)', r.out)
        res = re.findall(r'INSPECT r=(\d)', r.out)
        c(r.at(10.7)['thing'] == 12 and len(m) == 1 and len(res) == 1, '%s: the pump station targeted, i pressed' % ed, '%s %s' % (r.at(10.7)['thing'], m))
        if m and res:
            seen[ed] = (int(m[0][0]), int(m[0][1]), res[0])
    # 205 m from the station's centre
    if 'enhanced' in seen:
        c(seen['enhanced'][1:] == (20000, '2'), '3Dfx: 200 m - 205 m is out of range', str(seen['enhanced']))
    if 'dos' in seen:
        c(seen['dos'][1:] == (21089, '1'), 'DOS: 200 m + the model radius 10.89 m - inspected', str(seen['dos']))
    # The original places the station's model centre at (89808, 1273, 11379).
    for z, distance, expected in ((-9709, 21088, '1'), (-9710, 21089, '2')):
        run = c.run(f'_boundary_{z}', secs=2.5, mission='ORANSCN1', dos_look=True, throttle=0,
                    twist=0, nostart=True, keys=[(1.5, 'i')],
                    env={'MW2_START': f'89808,{z}', 'MW2_START_HEADING': '0',
                         'MW2_TEST_THING': '1:12', 'MW2_TEST_PASSIVE': '1'})
        actual = re.findall(r'^INSPECT r=(\d)', run.out, re.M)
        c(f'INSPECT_THING d={distance} r=21089' in run.out and actual == [expected],
          f'DOS inspection at {distance} cm matches the original cutoff', str(actual))


@sequence
def nav_reached_autopilot_off(c):
    """the selector's upkeep (0x1001d510 / DOS 0x2a6fe) with a nav selected and the autopilot off: within the nav's own
    radius (+0xc0 < NAVP +0x10) it is marked visited (MECNAVPT 0xe7 if new) and the selector steps on (0x1001dac0(0) ->
    0x1001cca0(1)) - the mech walks on, not steered. DOSBox TNJ1: n, 0, a; a again ~60 m before Nav Alpha: AUTOPILOT off,
    the viewer "Nav Alpha 44m" -> "Nav Beta", the mech going straight on"""
    keys = [(UP, 'n'), (UP + 0.3, '0'), (UP + 0.6, 'a'), (26.0, 'a')]
    r = c.run(secs=30, keys=keys, mission='TNJ1SCN1', dump='/0.1')
    x, z, rad = TNJ1_NAVS[1]
    d = lambda s: math.hypot(s['x'] - x, s['z'] - z)
    off = [s for s in r.states if s['t'] > 26.2]
    c(off and all(s['autopilot'] == 0 for s in off), 'autopilot off from 26 s')
    before = [s for s in off if d(s) > rad + 300 and s['t'] < 27.5]
    sw = next((s for s in off if s['nav'] == 2), None)
    c(before and all(s['nav'] == 1 for s in before), 'Nav Alpha kept while outside its 30 m', str(sorted(set(s['nav'] for s in before))))
    c(sw is not None and d(sw) < rad, 'Nav Beta selected on entering Alpha\'s radius', '%s' % (sw and '%.1f m at %.2f s' % (d(sw) / 100, sw['t'])))
    if sw:
        c(abs(r.at(29.5)['heading'] - sw['heading']) < 1.0, 'not steered: the heading kept', '%.1f -> %.1f' % (sw['heading'], r.at(29.5)['heading']))
        c(r.at(29.5)['nav'] == 2, 'Beta stays selected (the mech walks away from Alpha)', str(r.at(29.5)['nav']))


@sequence
def reset_inputs_as_keypad5(c):
    """RESET_INPUTS (/, action 1: 0x10037880 / DOS 0x46060) sets the reset sinks torso_tilt_reset, torso_pan_reset,
    pilot_tilt_reset, pilot_pan_reset, eyepoint_tilt_reset, eyepoint_pan_reset (control table 0x10256540) - Keypad 5's
    pass: the demands 0 and the mouse recentred, so a later mouse move counts from the centre (the port had zeroed the
    demands only: the next mouse count snapped the torso back to the old twist); Up's tilt is reset too"""
    t0 = UP
    mouse = '%g:0:0,%g:128:0,%g:64:0' % (t0, t0 + 0.5, t0 + 2.5)
    hold = [(t0 + 1.0, t0 + 1.3, 'up')]
    r = c.run(secs=t0 + 3.5, throttle=-9, hold=hold, keys=[(t0 + 2.0, 'slash')], env={'MW2_SINK_TRACE': '1', 'MW2_MOUSE': mouse}, dump='/0.25')
    sk = [dict((k, float(v.split(',')[0])) for k, v in (kv.split('=') for kv in l.split()[1:])) for l in r.out.splitlines() if l.startswith('SINK ')]
    def at(t):
        return next((d for d in sk if d['t'] >= t), sk[-1] if sk else {})
    if not sk:
        c(False, 'SINK trace')
        return
    c(abs(at(t0 + 1.9)['dtw'] - 22.5) < 0.05 and at(t0 + 1.9)['dpi'] < -5, 'mouse 128 right: 22.5 degrees; Up: tilted down',
      '%.2f %.2f' % (at(t0 + 1.9)['dtw'], at(t0 + 1.9)['dpi']))
    c(abs(at(t0 + 2.3)['dtw']) < 0.01 and abs(at(t0 + 2.3)['dpi']) < 0.01, '/ : both demands 0', '%.2f %.2f' % (at(t0 + 2.3)['dtw'], at(t0 + 2.3)['dpi']))
    c(abs(at(t0 + 3.2)['dtw'] - 11.25) < 0.05, 'mouse 64 more right: 11.25 from the centre (the mouse recentred)', '%.2f' % at(t0 + 3.2)['dtw'])

@sequence
def external_orbit_controls(c):
    """COCKPIT_VIEW (c, action 9 0x10037a96) -> camera mode 1, the external orbit (0x1002dc90 -> 0x1002e280), alive as at the
    death camera but steered by the pilot: track_distance (Shift+Z out / Z in), track_height (Ctrl + grey up / down),
    eyepoint_pan (Ctrl + grey left / right, keypad 7 / 9) - "_delta" sinks x range (3600 / 3600 / 72) x ticks / 181;
    distance 3 x the contact radius at the first entry, kept between 0.5 x and 4 x, height 0.25 x it, kept between
    200 - the centre height and 4 x; no turning by itself while alive; "External camera engaged."; the HUD kept; c again:
    the cockpit (pilot view and zoom reset). DOSBox YELLSCN1 (ext.ds): c glides out behind the mech, the HUD stays;
    Ctrl+Left 1 s round to the side; Z 1 s closer; Shift+Z 2 s far out; Ctrl+Up 1 s higher; keypad 7 1 s further round;
    3 s still: no change; c: the cockpit"""
    t = UP + 1
    hold = [(t + 2, t + 3, 'ctrl+left'), (t + 3.5, t + 4.5, 'z'), (t + 5, t + 7, 'shift+z'), (t + 7.5, t + 8.5, 'ctrl+up'),
            (t + 9, t + 10, 'kp7')]
    r = c.run(secs=t + 15, keys=[(t, 'c'), (t + 14, 'c')], hold=hold, dump='/0.25', shots=[(t - 0.5, 'pit'), (t + 1.9, 'out')])
    orb = lambda s: tuple(float(x) for x in s['orb'].split(','))
    s0, s1 = r.at(t + 1.9), r.at(t + 3.4)
    c(r.before(t - 0.1)['camode'] == 0 and s0['camode'] == 1, 'c: camera mode 1', '%d -> %d' % (r.before(t - 0.1)['camode'], s0['camode']))
    c(r.msg_time('External camera engaged') is not None, '"External camera engaged." (message 0x11)')
    d0, h0, a0 = orb(s0)
    c(abs(a0) < 0.01 and h0 == round(d0 * 0.25), 'start: angle 0, height 0.25 x distance', str(orb(s0)))
    a1 = orb(s1)[2]
    c(-70 < a1 < -50, 'Ctrl+Left 1 s: about 60 deg round (72 deg/s after the ramp; minus turns the angle down)', '%.1f' % a1)
    c(abs(orb(r.at(t + 4.7))[0] - 0.5 * d0) < 1, 'Z 1 s: in, stopped at 0.5 x', '%s d0 %.0f' % (orb(r.at(t + 4.7)), d0))
    c(abs(orb(r.at(t + 7.4))[0] - 4 * d0) < 1, 'Shift+Z 2 s: out to 4 x', '%s d0 %.0f' % (orb(r.at(t + 7.4)), d0))
    c(orb(r.at(t + 8.9))[1] > h0 + 2500, 'Ctrl+Up 1 s: higher', str(orb(r.at(t + 8.9))))
    a2 = orb(r.at(t + 10.4))[2]
    c(a1 - 70 < a2 < a1 - 50, 'keypad 7 (eyepoint_pan_minus too) 1 s: as far again', '%.1f -> %.1f' % (a1, a2))
    c(orb(r.at(t + 13.9)) == orb(r.at(t + 10.6)), 'no keys: the orbit stays put (no spin while alive)', '%s %s' % (orb(r.at(t + 10.6)), orb(r.at(t + 13.9))))
    c(r.at(t + 14.3)['camode'] == 0, 'c again: the cockpit', str(r.at(t + 14.3)['camode']))
    shot = r.shots.get('out')
    if shot and os.path.exists(shot):
        g = count_px(shot, lambda R, G, B: (G > 200) & (R < 140) & (B < 140))
        c(g > 200, 'the HUD stays (green)', 'green px %d' % g)
    if shot and os.path.exists(shot) and os.path.exists(r.shots.get('pit', '')):
        grn = lambda R, G, B: (G > 200) & (R < 140) & (B < 140)
        box = (0.45, 0.42, 0.55, 0.58)
        g0, g1 = count_px(r.shots['pit'], grn, box), count_px(shot, grn, box)
        c(g0 > 10 and g1 == 0, 'the reticle only in the cockpit (DAT_1024e674: mode 0)', 'centre green px cockpit %d external %d' % (g0, g1))


@sequence
def autopilot_dos_whole_degree_steering(c):
    """the nav steering in the DOS edition (DOS 0x229e0, the player's autopilot and the AI): the 16.16 bearing error taken
    in WHOLE degrees, floored (sar 16), then x 819.2 / 45 - an error in [0, 1) degree steers nothing, one in [-1, 0) a full
    degree's worth; the 3Dfx code (0x10013600) is float (err x 18.2044). So the DOS autopilot settles 0-1 degree right of
    the bearing and walks a line beside the 3D look's. DOSBox TNJ4 Alpha -> Beta (x through the kph readout, the distance
    from the nav viewer): ~7 m west of the straight line from 470 m in, straight into S_1BQDAS with no deflection from range
    (a 120 m probe 0 until 232 m); the port's float steering ran ~1 m off the line, where the DOS broad phase passes the
    box for 2-3 checks at ~317 m (a quarter-throttle blip). From the same start 0.6 degree left of Beta: DOS look keeps
    its heading to the box, the 3D look turns onto the bearing (and blips); 0.6 degree right: the DOS look turns until the
    error is >= 0 and holds"""
    face = 166195
    nav2 = (-153774, 185721)
    brg = math.degrees(math.atan2(nav2[0] - (-133566), nav2[1] - 141377))   # -24.50
    env = {'MW2_START': '-133566,141377', 'MW2_START_HEADING': -25.1, 'MW2_TEST_NAVSEEN': '1,3'}
    d = c.run('_dos', secs=20, keys=[(UP, '0'), (UP + 0.5, 'a')], env=env, mission='TNJ4SCN1', dump='/0.1', dos_look=True)
    e = c.run('_3d', secs=20, keys=[(UP, '0'), (UP + 0.5, 'a')], env=env, mission='TNJ4SCN1', dump='/0.1')
    dB = lambda s: math.hypot(nav2[0] - s['x'], nav2[1] - s['z']) / 100
    q = next((s for s in d.span(UP + 1, 19.9) if abs(s['throttle'] - 0.25) < 0.01), None)
    c(q is not None and dB(q) < 245 and q['z'] > face - 3500, 'DOS look: the first deflection only at the box (inside its sphere)',
      '%s' % (q and '%.0f m from Beta' % dB(q)))
    pre = d.span(UP + 1, (q['t'] if q else 19.9) - 0.05)
    err = [math.degrees(math.atan2(nav2[0] - s['x'], nav2[1] - s['z'])) - s['heading'] for s in pre]
    c(pre and all(-0.05 < x < 1.15 for x in err) and abs(d.at(UP + 5)['heading'] + 25.1) < 0.06,
      'DOS look: the error held in [0, 1) degree (0.6 off at the start, not steered; a step only past 1 degree)',
      '%.2f..%.2f' % (min(err), max(err)) if pre else '')
    h3 = e.at(UP + 5)['heading']
    c(abs(h3 - brg) < 0.25, '3D look: float steering onto the bearing', '%.2f (bearing %.2f)' % (h3, brg))
    env['MW2_START_HEADING'] = -23.9
    env['MW2_AP_TRACE'] = '1'
    r = c.run('_dos_right', secs=UP + 6, keys=[(UP, '0'), (UP + 0.5, 'a')], env=env, mission='TNJ4SCN1', dump='/0.1', dos_look=True)
    commands = [(float(t), float(turn)) for t, turn in re.findall(r'^APTRACE t=([\d.]+).* turn=([-\d.]+) ', r.out, re.M)]
    settled = [turn for t, turn in commands if t >= UP + 3]
    before, after = r.at(UP + 4.5), r.at(UP + 6)
    err = math.degrees(math.atan2(nav2[0] - after['x'], nav2[1] - after['z'])) - after['heading']
    c(commands and commands[0][1] < 0 and settled and all(turn == 0 for turn in settled) and
      -0.05 <= err < 1.05 and abs(after['heading'] - before['heading']) < 0.06,
      'DOS look, 0.6 degree right: stops steering in the deadband and the leg servo settles',
      'final error %.2f, heading %.2f -> %.2f' % (err, before['heading'], after['heading']))


@sequence
def nav_visited_only_engine_paths(c):
    """the nav's visited flag 0x20 (RRNP on the radar, skipped by the autopilot's first pick, an objective's "visited")
    has three setters in the engine (0x10009b80 / DOS 0x16190, 0x10015c00 arrival, 0x1001d510 selector upkeep), each
    with MECNAVPT 0xe7: an objective node's "within" test of a nav while the node is evaluated (the player inside the
    nav's own radius - <= 0: 200 m - as a 3D distance, NAVP +16 set), the autopilot's arrival and the selected nav's own
    radius. No minimum radius; the port had flagged every shown nav within max(radius, 60 m) every frame. TNJ1, nothing
    selected, autopilot off: walking past Nav Alpha (30 m) 45 m off marks nothing; through it, Alpha (in the start node's
    objectives) is flagged once inside 30 m, with one 0xe7"""
    A = (-14863, 46816)
    dA = lambda s: math.hypot(A[0] - s['x'], A[1] - s['z']) / 100
    r = c.run('_past', secs=18, keys=[(UP, '0')], mission='TNJ1SCN1', dump='/0.25',
              env={'MW2_START': '-19363,30000', 'MW2_START_HEADING': 0, 'MW2_SFX_LOG': '1'})
    near = min(dA(s) for s in r.states)
    c(40 < near < 50 and all(s['navseen'] == 0 and s['nav'] == -1 for s in r.states), 'past Alpha 45 m off: nothing visited (no 60 m minimum)',
      'nearest %.1f m, seen %s' % (near, sorted(set(s['navseen'] for s in r.states))))
    c(not re.search(r'SFXLOG [\d.]+ snd 231 ', r.out), 'no MECNAVPT')
    r = c.run('_through', secs=18, keys=[(UP, '0')], mission='TNJ1SCN1', dump='/0.25',
              env={'MW2_START': '-14863,30000', 'MW2_START_HEADING': 0, 'MW2_SFX_LOG': '1'})
    f = next((s for s in r.states if s['navseen']), None)
    before = [s for s in r.states if f and s['t'] < f['t']]
    c(f is not None and f['navseen'] == 2 and dA(f) < 30 and before and dA(before[-1]) > 28,
      'through Alpha: flagged (bit 1) once inside its 30 m', '%s' % (f and '%.1f m (before %.1f m)' % (dA(f), dA(before[-1]) if before else -1)))
    c(len(re.findall(r'SFXLOG [\d.]+ snd 231 ', r.out)) == 1, 'one MECNAVPT (0xe7)', str(len(re.findall(r'SFXLOG [\d.]+ snd 231 ', r.out))))

@sequence
def dos_manual_nav_arrival_uses_original_range(c):
    """The original selector measures a 30 m boundary with its integer range."""
    for z, expected in ((43819, (1, 0)), (43824, (2, 2))):
        run = c.run(f'_{z}', secs=2.5, mission='TNJ1SCN1', dos_look=True, throttle=0, twist=0,
                    nostart=True, keys=[(1, 'n')], env={'MW2_START': f'-14997,{z}', 'MW2_START_HEADING': '0'})
        actual = (run.last.get('nav'), run.last.get('navseen'))
        c(actual == expected, f'Nav Alpha selection at Z={z} matches DOS', str(actual))


@sequence
def contact_retest_by_edition(c):
    """The DOS reciprocal contact gives a stationary instructor a rebound during the same update."""
    results = {}
    for dos in (True, False):
        run, contacts = training_slide(c, 'TNJ1SCN1', 1, 30, dos=dos, hold=True)
        if not contacts:
            continue
        first, finish = contacts[0], run.at(22)
        results[dos] = finish['a_z'] - first['a_z']
        c(finish['x'] < first['x'] - 350 and finish['kmh'] > 100,
          '%s: the player slides around the instructor' % ('DOS' if dos else 'Enhanced'),
          str((first['x'], finish['x'], finish['kmh'])))
    c(results.get(True, 0) > 400 and abs(results.get(False, 100)) <= 5,
      'DOS transfers contact motion to the instructor while Enhanced keeps the stationary instructor in place', str(results))


@sequence
def target_unit_flags(c):
    """agent GC: the unit object's flag word +0x14 comes from the GPS chunk's word +0x1a (0x1003f3de -> 0x1003f3e5, kept by
    every spawn 0x10023839): 0x400 nearly every unit, 0x1400 the GREE / RUST / WHIT enemies, 0xc00 the dropship bomb
    turrets (TUR00DRP), 0 the CYAN doors. 0x1001d050 for the player: beyond 1750 m refused unless 0x1000; neither 0x400 nor
    0x1000 refused while DAT_1024c8b0 is 0; 0x800 always refused. GREESCN1 at the start: t cycles all five Clan mechs, the
    three Kit Foxes 2-3 km off included (the port had stopped at 1750 m: Stormcrow, Kit Fox only). TAN_SCN1's bomb turret
    (actor 7, 30 m ahead with the reticle on it): q, q refused both times; a Hellbringer (actor 0, 0x400) the same way:
    taken by the first q"""
    keys = [(10 + 0.5 * i, 't') for i in range(10)]
    r = c.run('_gree', secs=15.5, mission='GREESCN1', keys=keys, dump='/0.1', nostart=True, env={'MW2_LIST_ACTORS': '1'})
    fl = {int(m.group(1)): int(m.group(2), 16) for m in re.finditer(r'^actor (\d+) \S+ \S+ flags (0x[0-9a-f]+|0)', r.out, re.M)}
    seq = [r.at(t + 0.2)['tgt'] for t, _ in keys]
    c(all(fl.get(k) == 0x1400 for k in range(5)), 'GREE: the five Clan mechs carry 0x1400 (GPS +0x1a)', str(fl))
    c(sorted(set(seq)) == [0, 1, 2, 3, 4], 'GREE: t takes all five, beyond 1750 m too (0x1000)', str(seq))
    for k, want in ((7, -1), (0, 0)):
        r = c.run('_tan%d' % k, secs=4, mission='TAN_SCN1', keys=[(2, 'q'), (2.5, 'q')], dump='/0.1', nostart=True,
                  env={'MW2_TEST_AIM': '%d,3000,0' % k, 'MW2_LIST_ACTORS': '1'})
        a, b = r.at(2.2)['tgt'], r.at(2.7)['tgt']
        if k == 7:
            c(a == -1 and b == -1 and '0xc00' in r.out, 'TAN: the bomb turret (0xc00) never taken by q', '%d %d' % (a, b))
        else:
            c(a == 0 and b == 0, 'TAN: the Hellbringer (0x400) taken by q', '%d %d' % (a, b))


@sequence
def overheat_jump_dosbox_pulse(c):
    """agent GC: the DOS one-frame heat jump past 81, as in DOSBox. DOSBox YELLSCN1 (SB16 wave capture, 2026-10-21) with a
    patched MW2.EXE copy - the large pulse laser's heat 3.5 -> 85 (16.16 at file 0xb1f24) - and the Mad Dog's first LPLAS
    fired once: the first pulse takes the heat from ~0 to 85 in one frame (past 66 and 81 together), the second pulse
    (interval 60 ticks) adds 85 more. Heard (cross-correlated with the SNDS records): MECOVHW1 (0xe9) twice 0.37 s apart
    (two runs: 57.22 / 57.59 s and 31.94 / 32.31 s; 0.33 s of game time, DOSBox's clock ~0.9) and Betty's "shutdown
    sequence initiated" (voice 15) at the first, "heat level critical" (voice 64) queued behind it (+2.09 s = voice 15's
    1.96 s); a second press 1.5 s later added nothing (the latches). So MW2.EXE 0x24f90: the jump's frame takes the >= 81
    branch only (message 3 + 0xe9), the next frame with a net gain the >= 66 one (flag 4 set: message 0 + 0xe9). The 3D
    editions (0x10016175): the sequence's alarm only"""
    def sounds(r, i):
        return [float(m.group(1)) for m in re.finditer(r'SFXLOG (-?[\d.]+) snd %d ' % i, r.out)]
    for dos in (True, False):
        r = c.run('_dos' if dos else '_3d', secs=13, dos_look=dos, dump='/0.05', mission='YELLSCN1', mech='maddog/mdg00std',
                  hold=[(10.0, 10.1, 'space')], env={'MW2_SFX_LOG': '1', 'MW2_TEST_WHEAT': '25:85'})
        al, lp = sounds(r, 0xe9), sounds(r, 277)
        warn = [now / 1000.0 for now, m in r.msgs if 'heat level critical' in m.lower()]
        seq = [now / 1000.0 for now, m in r.msgs if 'shutdown sequence initiated' in m.lower()]
        hot = next((s['t'] for s in r.states if s['heat'] >= 81), None)
        tag = 'DOS' if dos else '3D'
        c(len(lp) == 1 and hot is not None and hot < 10.6, tag + ': one LPLAS volley, past 81 at its first pulse', '%s %s' % (lp, hot))
        c(len(seq) == 1 and abs(seq[0] - hot) < 0.1, tag + ': the sequence at the jump', '%s %s' % (seq, hot))
        if dos:
            c(len(warn) == 1 and 0.25 <= warn[0] - seq[0] <= 0.45, 'DOS: "Heat level critical" at the second pulse (+0.33 s)', '%s %s' % (warn, seq))
            c(len(al) == 2 and 0.25 <= al[1] - al[0] <= 0.45, 'DOS: MECOVHW1 twice, 0.33 s apart (DOSBox 0.37 s wall)', str(al))
        else:
            c(not warn and len(al) == 1, '3D: the sequence alarm only', '%s %s' % (warn, al))

def _input_map_plus(extra):
    """the installed INPUT.MAP with extra bindings appended (for controls the installed map leaves unbound)"""
    with open(os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2', 'INPUT.MAP'), 'rb') as f:
        return f.read() + extra.encode('latin-1')


EYEPOINT_TILT_MAP = ('eyepoint_tilt_plus {\r\n\t+ keyboard\tSemicolon\r\n}\r\n'
                     'eyepoint_tilt_minus {\r\n\t+ keyboard\tQuote\r\n}\r\n'
                     'eyepoint_tilt_reset {\r\n\t+ keyboard\tBackSlash\r\n}\r\n')


@sequence
def external_orbit_eyepoint_tilt(c):
    """eyepoint_tilt (control table 0x10256540 entry 60: sink 0x10159e18, -16..16, key-ramp shift 4, keeps its value)
    bound in INPUT.MAP (the installed map binds none): in the external orbit (c, mode 1) 0x1002e280 aims the camera
    pitch at -(eyepoint_tilt x 0.5 + the pitch to the target) through the 0.2 s servo - the plus side looks up to 8 deg
    over the mech, the minus side 8 deg under; eyepoint_tilt_reset and RESET_INPUTS (/, 0x10037880 case 1) put it back"""
    t = UP + 1
    hold = [(t + 4, t + 5.5, 'semicolon'), (t + 8, t + 11, 'quote'), (t + 13, t + 13.2, 'backslash'),
            (t + 15, t + 16.5, 'semicolon')]
    r = c.run(secs=t + 20, keys=[(t, 'c'), (t + 18, 'slash')], hold=hold, files={'INPUT.MAP': _input_map_plus(EYEPOINT_TILT_MAP)})
    tl = lambda s: float(s['orbtilt'])
    pit = lambda s: float(s['campitch'])
    b = r.at(t + 3.5)
    c(b['camode'] == 1 and abs(tl(b)) < 1e-6, 'external orbit, tilt 0 to start', 'camode %d tilt %s' % (b['camode'], b['orbtilt']))
    u = r.at(t + 7.5)
    c(abs(tl(u) - 16) < 1e-3, 'eyepoint_tilt_plus held 1.5 s: +16 (full), kept after release', '%s -> %s' % (b['orbtilt'], u['orbtilt']))
    c(abs(pit(u) - pit(b) - 8) < 0.3, 'the view 8 deg up (x 0.5)', '%.2f -> %.2f' % (pit(b), pit(u)))
    d = r.at(t + 12.5)
    c(abs(tl(d) + 16) < 1e-3 and abs(pit(d) - pit(b) + 8) < 0.3, 'eyepoint_tilt_minus: -16, the view 8 deg down',
      'tilt %s pitch %.2f' % (d['orbtilt'], pit(d)))
    z = r.at(t + 14.5)
    c(abs(tl(z)) < 1e-6 and abs(pit(z) - pit(b)) < 0.3, 'eyepoint_tilt_reset: 0', 'tilt %s pitch %.2f' % (z['orbtilt'], pit(z)))
    c(abs(tl(r.at(t + 17.5)) - 16) < 1e-3 and abs(tl(r.at(t + 18.7))) < 1e-6, 'RESET_INPUTS (/) resets it too',
      '%s -> %s' % (r.at(t + 17.5)['orbtilt'], r.at(t + 18.7)['orbtilt']))


@sequence
def death_orbit_controls(c):
    """the player destroyed (end flag): camera mode 1 still takes the orbit inputs (the sinks update every frame,
    0x10039ee0; 0x1002dc90 passes distance / height / tilt whatever the state) - Shift+Z moves the camera out, Ctrl+Up
    raises it, eyepoint_tilt still tilts - but the pan gives way to the self-turn of 0.25 deg a tick (DAT_1024c568 set,
    DAT_1024e680 - the network watch mode - clear): Ctrl+Left adds nothing to it"""
    r0 = c.run('_ref', secs=19, env={'MW2_TEST_PHIT': '10:3:11:200'})
    d0 = next((s for s in r0.states if s['dead']), None)
    c(d0 is not None, 'destroyed (reference run)')
    if not d0:
        return
    td = d0['t']
    hold = [(td + 1, td + 3, 'shift+z'), (td + 3.5, td + 4.5, 'ctrl+up'), (td + 5, td + 6, 'ctrl+left'), (td + 6.2, td + 7.2, 'semicolon')]
    r = c.run(secs=19, env={'MW2_TEST_PHIT': '10:3:11:200'}, hold=hold, files={'INPUT.MAP': _input_map_plus(EYEPOINT_TILT_MAP)})
    d = next((s for s in r.states if s['dead']), None)
    c(d is not None and abs(d['t'] - td) < 0.01, 'destroyed at the same time', str(d and d['t']))
    if not d:
        return
    orb = lambda s: tuple(float(x) for x in s['orb'].split(','))
    a, b = orb(r.at(td + 0.75)), orb(r.at(td + 3.25))
    c(r.at(td + 0.75)['camode'] == 1 and b[0] > a[0] * 1.5, 'Shift+Z after death: further out', '%s -> %s' % (a, b))
    h0, h1 = orb(r.at(td + 3.25))[1], orb(r.at(td + 4.75))[1]
    c(h1 > h0 + 2000, 'Ctrl+Up after death: higher', '%.0f -> %.0f' % (h0, h1))
    turn = lambda s0, s1: (orb(s1)[2] - orb(s0)[2]) % 360
    w = turn(r.at(td + 5.0), r.at(td + 6.0))
    ref = turn(r0.at(td + 5.0), r0.at(td + 6.0))
    c(abs(w - ref) < 1.0 and 40 < w < 50, 'Ctrl+Left after death: only the self-turn (0.25 deg a tick, 45.5 deg/s)',
      'held %.1f, reference %.1f' % (w, ref))
    c(abs(float(r.at(td + 7.6)['orbtilt']) - 16) < 1e-3, 'eyepoint_tilt after death: +16', str(r.at(td + 7.6)['orbtilt']))


def _shell_game(c):
    """a writable copy of the test game folder for the shell (MW2PRM.CFG, the lance files) and its config"""
    gd = install_dir(c.name, None)
    cfg = os.path.join(OUT, c.name, 'shell.cfg')
    with open(cfg, 'w') as f:
        f.write('game=%s\nedition=enhanced\n' % gd)
    return gd, cfg


def _prm_names(gd):
    d = open(os.path.join(gd, 'MW2PRM.CFG'), 'rb').read()
    return [[d[base + 0x14 + 0x24 * k + 0x14:base + 0x14 + 0x24 * k + 0x24].split(b'\0')[0].decode('latin-1') for k in range(3)]
            for base in (0x10, 0x90)]


@sequence
def shell_campaign_star_limit(c):
    """Pyre Light allows a single mech, including when a prior port saved a larger star."""
    gd, cfg = _shell_game(c)
    archive = os.path.join(gd, 'MW2.PRJ')
    if not os.path.exists(archive):
        os.symlink(os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2', 'MW2.PRJ'), archive)
    registry = bytearray(20 * 60)
    struct.pack_into('<6I', registry, 0, 1, 1, 0, 0, 0, 1500)
    registry[40:45] = b'Test\0'
    with open(os.path.join(gd, 'MW2REG.CFG'), 'wb') as f:
        f.write(registry)
    path = os.path.join(gd, 'MW2PRM.CFG')
    with open(path, 'rb') as f:
        prm = bytearray(f.read())
    struct.pack_into('<I', prm, 0x1c, 3)
    with open(path, 'wb') as f:
        f.write(prm)
    e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SHELL_SCREEN': '13', 'MW2_SHELL_CLAN': '0',
              'MW2_SHELL_FRAMES': '3', 'MW2_SC_EVENTS': 'l 312,445;l 312,445',
              'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'star.ppm')})
    for _ in range(2):
        run = subprocess.run([os.path.join(REPO, 'mw2shell')], env=e, capture_output=True, timeout=60 * TSCALE)
        with open(path, 'rb') as f:
            size = struct.unpack_from('<I', f.read(), 0x1c)[0]
        c(run.returncode == 0 and size == 1, 'the saved star stays at the mission limit on each visit',
          'size %d' % size)


def _dos_instant_fixture(c):
    gd, cfg = _shell_game(c)
    archive = os.path.join(gd, 'MW2.PRJ')
    if not os.path.exists(archive):
        os.symlink(os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2', 'MW2.PRJ'), archive)
    with open(cfg, 'a') as f:
        f.write('renderer=dos\n')
    e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SHELL_SCREEN': '7', 'MW2_SHELL_CLAN': '2',
              'MW2_SHELL_FRAMES': '2', 'MW2_SHELL_CLICKS': '2,2,2,0', 'MW2_SIM': 'echo %s',
              'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'shell.ppm')})
    run = subprocess.run([os.path.join(REPO, 'mw2shell')], env=e, capture_output=True,
                         text=True, timeout=60 * TSCALE)
    c('launch: PROVSCN1' in run.stdout, 'the shell launches Garstedt', run.stdout[-300:])
    names = ['USERSTAR.BWD', 'INSTMAP1.BWD'] + ['EN%02dSTAR.BWD' % k for k in range(1, 6)]
    files = {}
    for name in names:
        with open(os.path.join(gd, name), 'rb') as f:
            files[name] = f.read()
    return files


@sequence
def dos_garstedt_enemy_camouflage(c):
    """The DOS renderer uses the Instant Action enemy's camouflage for textured hull polygons."""
    files = _dos_instant_fixture(c)
    frames = {}
    striped = files['INSTMAP1.BWD']
    for label, name in (('striped', b'jscamoia'), ('plain', b'jscamo_f')):
        files['INSTMAP1.BWD'] = striped.replace(b'jscamoia', name)
        r = c.run('_' + label, secs=0.5, shots=[(0.4, 'enemy')], size='640x480',
                  mission='PROVSCN1', dos_look=True, nostart=True, files=files, mech=None,
                  env={'MW2_START': '55858,-180000', 'MW2_START_HEADING': 0, 'MW2_TEST_TOD_START': 3000})
        frames[label] = r.shots['enemy']
    d = mean_diff(frames['plain'], frames['striped'], (0.445, 0.48, 0.563, 0.644))
    c(d > 0.8, "changing the enemy star's texture changes its hull", 'mean RGB difference %.2f' % d)


@sequence
def dos_instant_action_native_contacts(c):
    """Replay the original configured three-on-three roster on the captured DOS schedule."""
    files = _dos_instant_fixture(c)
    frames = [*range(168, 3109, 14), *range(3127, 10994, 19)]
    cases = (
        ('CHEDSCN1', 4, {8086: (1731, 8338), 9340: (1588, 8248),
                         9454: (1570, 8243), 9473: (1526, 8176), 10119: (2040, 8808)}),
        ('RICOSCN1', 2, {7801: (-5770, 8555), 9853: (14, 14415)}),
        ('COLBSCN1', 2, {}),
    )
    for mission, actor, positions in cases:
        result = c.run('_' + mission, secs=frames[-1]/182 + 0.01, throttle=0, twist=0,
                       mission=mission, dos_look=True, mech=None, files=files, size='640x480', dump='/0.001',
                       env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, frames)), 'SDL_AUDIODRIVER': 'none',
                            'MW2_WATCH_ACTOR': str(actor)})
        samples = {state['now'] * 182 // 1000: state for state in result.states}
        for tick, expected in positions.items():
            state = samples.get(tick, {})
            actual = (state.get('w_x'), state.get('w_z'))
            c(actual == expected, '%s keeps the recorded position at tick %d' % (mission, tick), str(actual))
        if mission == 'COLBSCN1':
            first = samples.get(4286, {}).get('w_key', math.inf)
            second = samples.get(4305, {}).get('w_key', -math.inf)
            c(second > first + 0.25, 'COLBSCN1 keeps walking at the original terrain cell edge',
              'animation key %s to %s' % (first, second))


@sequence
def dos_instant_action_starmate_formation(c):
    """Starmates use the player's last placed transform on the first advance."""
    files = _dos_instant_fixture(c)
    frames = range(168, 2563, 14)
    cases = (
        ('WHIZSCN1', {2324: (-13500, -10488), 2408: (-13500, -9734)}),
        ('SWISSCN1', {2506: (8647, 8936), 2534: (8722, 9016)}),
    )
    for mission, positions in cases:
        result = c.run('_' + mission, secs=frames[-1] / 182 + 0.01, throttle=-9, twist=0,
                       mission=mission, dos_look=True, mech=None, files=files, size='640x480', dump='/0.001',
                       keys=[(1757 / 182, '0'), (2037 / 182, 'e')], hold=[(2233 / 182, 22, 'space')],
                       env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, frames)), 'SDL_AUDIODRIVER': 'none',
                            'MW2_WATCH_ACTOR': '0'})
        samples = {state['now'] * 182 // 1000: state for state in result.states}
        for tick, expected in positions.items():
            state = samples.get(tick, {})
            actual = (state.get('w_x'), state.get('w_z'))
            c(actual == expected, '%s follows in formation at DOS tick %d' % (mission, tick), str(actual))


@sequence
def dos_instant_action_startup_contact(c):
    """An NPC can resolve an overlap on its first online movement update."""
    files = _dos_instant_fixture(c)
    frames = range(168, 1429, 14)
    result = c.run(secs=frames[-1] / 182 + 0.01, throttle=0, twist=0, mission='COLBSCN1',
                   dos_look=True, mech=None, files=files, size='640x480', dump='/0.001',
                   env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, frames)), 'SDL_AUDIODRIVER': 'none',
                        'MW2_WATCH_ACTOR': '3'})
    samples = {state['now'] * 182 // 1000: state.get('w_z') for state in result.states}
    expected = (91500, 92700, 92714)
    actual = tuple(samples.get(tick) for tick in (1386, 1400, 1414))
    c(actual == expected, 'COLBSCN1 resolves the startup overlap on the original DOS frame', str(actual))


@sequence
def shell_trial_promotion(c):
    """Wolf Trial 1 promotion, honor and campaign progress follow the DOS Combat Variables."""
    gd, cfg = _shell_game(c)
    archive = os.path.join(gd, 'MW2.PRJ')
    if not os.path.exists(archive):
        os.symlink(os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2', 'MW2.PRJ'), archive)
    path = os.path.join(gd, 'MW2REG.CFG')
    registry = bytearray(20 * 60)
    struct.pack_into('<6I', registry, 0, 1, 1, 0, 4, 0, 1500)
    registry[40:45] = b'Test\0'
    result = bytearray(0x9d4)
    struct.pack_into('<10I', result, 0, 0x4d32574d, 1, 0, 18, 2, 1, 1, 0, 8, 1)
    result[40:63] = b'Destroy First Mech Star'
    normal = bytes((0, 0, 1, 1, 1, 1, 0, 0))
    e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SHELL_SCREEN': '3', 'MW2_SHELL_CLAN': '0',
              'MW2_SHELL_FRAMES': '2', 'MW2_SHELL_AFTERMATH': '1',
              'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'aftermath.ppm')})
    def debrief(combat, mission, pilot_registry=None, career=bytes(80)):
        files = [('MW2MSN.CFG', mission), ('MW2CAR.CFG', career), ('MW2DIF.CFG', combat)]
        if pilot_registry is not None:
            files.append(('MW2REG.CFG', pilot_registry))
        for name, data in files:
            with open(os.path.join(gd, name), 'wb') as f:
                f.write(data)
        run = subprocess.run([os.path.join(REPO, 'mw2shell')], env=e, capture_output=True,
                             text=True, timeout=60 * TSCALE, check=True)
        with open(path, 'rb') as f:
            saved = struct.unpack_from('<3I', f.read(), 12)
        return run.stdout, saved

    log, saved = debrief(normal, result, registry)
    c('title 1 (Star Commander)' in log, 'Aftermath reports Star Commander', log[-300:])
    c(saved == (5, 1, 6500), 'the registry records progress, promotion and honor', str(saved))

    for name, index, value in (('unlimited ammo', 0, 1), ('invulnerability', 1, 1), ('collisions off', 3, 0)):
        combat = bytearray(normal)
        combat[index] = value
        _, saved = debrief(combat, result, registry)
        c(saved == (4, 0, 1500), name + ' blocks advancement and honor', str(saved))

    combat = bytearray(normal)
    combat[4] = 0
    _, saved = debrief(combat, result, registry)
    c(saved == (5, 0, 1500), 'heat tracking off allows advancement without promotion or honor', str(saved))
    no_result = bytes(len(result))
    log, _ = debrief(normal, no_result)
    c('title 0 (Mechwarrior) honor 1500' in log, 'the unpromoted pilot stays unpromoted on reload', log[-300:])

    career = bytearray(80)
    struct.pack_into('<H', career, 0x4a, 1)  # a vehicle adds 125 honor before the multiplier
    hard = bytearray(normal)
    hard[5] = 2
    _, saved = debrief(hard, result, registry, career)
    c(saved == (5, 1, 8162), 'Hard truncates the 1537.5-point difficulty adjustment', str(saved))
    easy = bytearray(normal)
    easy[5] = 0
    _, saved = debrief(easy, result, registry, career)
    c(saved == (5, 1, 5600), 'Easy deducts 20% of mission honor', str(saved))
    career = bytearray(80)
    for hits, expected in ((69, 6500), (70, 7250), (100, 7250), (101, 6500)):
        struct.pack_into('<HH', career, 0x13, 100, hits)
        _, saved = debrief(normal, result, registry, career)
        c(saved == (5, 1, expected), 'accuracy %d%% gives the DOS honor award' % hits, str(saved))

    # Older saves can contain campaign progress past Trial 1 with the base rank still recorded.
    struct.pack_into('<3I', registry, 12, 5, 0, 6500)
    log, _ = debrief(normal, no_result, registry)
    c('title 1 (Star Commander) honor 6500' in log, 'a legacy pilot recovers the earned title', log[-300:])

    struct.pack_into('<3I', registry, 12, 14, 0, 1500)
    registry[40:54] = b'FREEBIRTHTOAD\0'
    log, _ = debrief(normal, no_result, registry)
    c('title 0 (Mechwarrior) honor 1500' in log, 'mission select progress alone leaves the pilot at the base rank',
      log[-300:])

    # Launch Golden Spade with only its default 85-ton Warhawk. DOS scores against all three 90-ton slots.
    os.unlink(os.path.join(gd, 'MW2PRM.CFG'))
    win = os.path.join(gd, 'trial-win.cfg')
    with open(win, 'wb') as f:
        f.write(result)
    e.update({'MW2_SHELL_SCREEN': '0', 'MW2_SHELL_AUTOLAUNCH': '1', 'MW2_NO_LOADING': '1',
              'MW2_SIM': 'cp "$MW2_INSTALL_DIR/trial-win.cfg" "$MW2_INSTALL_DIR/MW2MSN.CFG"'})
    registry[40:54] = b'Test\0'.ljust(14, b'\0')
    struct.pack_into('<3I', registry, 12, 14, 3, 1500)
    log, saved = debrief(normal, no_result, registry)
    c('GOLDSCN1' in log and saved == (15, 3, 11125), 'Golden Spade awards 4625 honor for the unused tonnage',
      str(saved))

    # A failed or interrupted launch can leave only a stale career file or a success header.
    for command in ('false', 'head -c 20 "$MW2_INSTALL_DIR/trial-win.cfg" > "$MW2_INSTALL_DIR/MW2MSN.CFG"'):
        e['MW2_SIM'] = command
        log, saved = debrief(normal, result, registry, career)
        c('GOLDSCN1' in log and 'aftermath:' not in log and saved == (14, 3, 1500),
          'an incomplete launch leaves the campaign record alone', str(saved))
        c(not os.path.exists(os.path.join(gd, 'MW2CAR.CFG')), 'the launch clears the previous flight’s career counters')


@sequence
def shell_trial_debrief_shows_resolved_times(c):
    """Resolved and unfinished objective times have their own column, as do the kill counts."""
    from PIL import Image, ImageChops
    gd, cfg = _shell_game(c)
    registry = bytearray(1200)
    struct.pack_into('<6i', registry, 600, 1, 1, 1, 4, 0, 3825)
    registry[640:645] = b'Test\0'
    result = bytearray(0x9d4)
    struct.pack_into('<4s4i', result, 0, b'MW2M', 2, 0, 110, 2)
    struct.pack_into('<5i32s', result, 20, 1, 1, 0, 35, 1, b'Destroy First Trial Mech')
    struct.pack_into('<5i32s', result, 72, 1, 1, 35, 101, 1, b'Destroy Second Trial Mech')
    shot = os.path.join(OUT, c.name, 'debrief.ppm')
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    env = _shell_env(gd, MW2_CONFIG=cfg, MW2_SHELL_CLAN=1, MW2_SHELL_SCREEN=3, MW2_SHELL_FRAMES=1, MW2_SHELL_SHOT=shot)

    def capture(career=bytes(80)):
        for name, data in (('MW2REG.CFG', registry), ('MW2MSN.CFG', result), ('MW2CAR.CFG', career),
                           ('MW2DIF.CFG', bytes((0, 0, 1, 1, 1, 1, 0, 0)))):
            with open(os.path.join(gd, name), 'wb') as file:
                file.write(data)
        subprocess.run([shell], env=env, capture_output=True, timeout=30 * TSCALE, check=True)
        with Image.open(shot) as image:
            return image.copy()

    original = capture()
    struct.pack_into('<i', result, 32, -1)
    struct.pack_into('<i', result, 84, 109)
    bounds = ImageChops.difference(original, capture()).getbbox()
    c(bounds and 98 <= bounds[0] < bounds[2] < 145 and 115 <= bounds[1] < bounds[3] < 150 and
      bounds[3] - bounds[1] > 12, 'both reported times render in their own column', str(bounds))
    original = capture()
    career = bytearray(80)
    struct.pack_into('<H', career, 0x07, 2)
    struct.pack_into('<H', career, 0x44, 6)
    bounds = ImageChops.difference(original, capture(career)).getbbox()
    c(bounds and 300 <= bounds[0] < bounds[2] < 350 and 175 <= bounds[1] < bounds[3] < 222 and
      bounds[3] - bounds[1] > 12, 'both direct kill counts render in their own column', str(bounds))
    result[92:124] = b'Scan'.ljust(32, b' ')
    original = capture()
    result[124:138] = b'the relay mast'
    bounds = ImageChops.difference(original, capture()).getbbox()
    c(bounds and 265 <= bounds[0] < bounds[2] < 460 and 130 <= bounds[1] < bounds[3] < 157,
      'the last objective shows the caption beyond the row boundary', str(bounds))


@sequence
def shell_star_formation_change_mech(c):
    """Each formation maps the occupied bays and their Change Mech buttons to the same member."""
    gd, cfg = _shell_game(c)
    archive = os.path.join(gd, 'MW2.PRJ')
    if not os.path.exists(archive):
        os.symlink(os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2', 'MW2.PRJ'), archive)
    registry = bytearray(20 * 60)
    struct.pack_into('<6I', registry, 0, 1, 1, 0, 14, 0, 1500)  # Golden Spade allows three members
    registry[40:45] = b'Test\0'
    with open(os.path.join(gd, 'MW2REG.CFG'), 'wb') as f:
        f.write(registry)
    path = os.path.join(gd, 'MW2PRM.CFG')
    with open(path, 'rb') as f:
        prm = bytearray(f.read())
    env = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    env.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SHELL_SCREEN': '13', 'MW2_SHELL_CLAN': '0',
                'MW2_SHELL_FRAMES': '3', 'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'star.ppm')})
    bays = ('170,210', '402,175', '600,235')
    for formation, members in enumerate(((0, 1, 2), (2, 1, 0), (2, 0, 1), (0, 1, 2), (2, 0, 1), (2, 0, 1))):
        for size in (1, 3):
            for bay, member in zip(bays, members):
                struct.pack_into('<I', prm, 0x10, (formation - 1) % 6)
                struct.pack_into('<I', prm, 0x1c, size)
                with open(path, 'wb') as f:
                    f.write(prm)
                run = subprocess.run([os.path.join(REPO, 'mw2shell')], cwd=REPO, capture_output=True, text=True,
                                     timeout=30 * TSCALE, env={**env, 'MW2_SC_EVENTS': 'l 280,445;l ' + bay})
                slots = re.findall(r'sc: change mech slot (\d+)', run.stdout)
                c(run.returncode == 0 and slots == ([str(member)] if member < size else []),
                  'formation %d, size %d, bay %s resolves to its visible member' % (formation, size, bay), str(slots))


@sequence
def shell_star_name_typing(c):
    """Star Configuration name typing (MW2SHELL FUN_0003b420 -> the line editor FUN_0002a910): a left press in a member's
    name box (0x84210 / 0x8421c: x box..+99, y box..+9) for a member <= the star's size, the player's (member 0) only in
    Instant Action, edits the record's name in place with a '_' cursor; 0x20..0x7f except '~', under 15 characters and
    under 100 px with the cursor; Backspace; Enter / Esc (the text kept either way) / a left press end; stored in the star
    record (MW2PRM.CFG 0x840dc / 0x8415c names, strcpy - the old tail stays). DOSBox (docs/reference/
    dos_ia_star_name_typing.png, _formation.png): "MIKE" + "ab~c", Backspace, 16 x W -> "MIKEabWWWW_"; Enter; Friend 1 +
    "Q", Esc -> "Friend 1Q"; NEXT FORMATION -> the names in their new boxes"""
    from PIL import Image
    import numpy as np
    shell = os.path.join(REPO, 'mw2shell')
    gd, cfg = _shell_game(c)
    ref = os.path.join(REPO, 'docs', 'reference')
    orig = open(os.path.join(gd, 'MW2PRM.CFG'), 'rb').read()[0x10 + 0x14 + 0x14:0x10 + 0x14 + 0x24]

    def run(name, events, clan=2):
        out = os.path.join(OUT, c.name, name + '.ppm')
        e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
        e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_BITMAP_TEXT': '1',
                  'MW2_SHELL_SCREEN': '13', 'MW2_SHELL_CLAN': str(clan), 'MW2_SHELL_FRAMES': '3', 'MW2_SHELL_MOUSE': '600,20',
                  'MW2_SC_EVENTS': events, 'MW2_SHELL_SHOT': out})
        r = subprocess.run([shell], env=e, cwd=REPO, capture_output=True, text=True, timeout=120 * TSCALE)
        return r.stdout, out

    def differ(out, refn, ptr, rows=(0, 480)):
        if not os.path.exists(out):
            return -1
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        d = np.abs(a - b).max(2) > 6
        x0, y0, x1, y1 = ptr
        d[y0:y1, x0:x1] = False   # the DOS mouse pointer
        return int(d[rows[0]:rows[1]].sum())

    typing = 'l 85,170;tab~c;k backspace;tWWWWWWWWWWWWWWWW'
    log, out = run('typing', typing)
    c("'MIKE'" in log, 'still typing: the record unchanged', log[-200:])
    n = differ(out, 'dos_ia_star_name_typing.png', (124, 160, 162, 200))
    c(n == 0, 'typing "MIKEabWWWW_" matches DOSBox (cursor, ~ refused, 100 px limit)', '%d px differ' % n)
    log, out = run('formation', typing + ';k enter;l 315,136;tQ;k esc;l 280,445')
    c("sc: name 0 'MIKEabWWWW'" in log and "sc: name 1 'Friend 1Q'" in log, 'Enter / Esc keep the typed names', log[-300:])
    n = differ(out, 'dos_ia_star_name_formation.png', (270, 430, 320, 480), (0, 260))   # the heading and boxes (the grid
    c(n == 0, 'NEXT FORMATION: the names in their boxes as DOSBox', '%d px differ' % n)            # animates; the DOS hover label)
    nm = _prm_names(gd)
    c(nm[0] == ['MIKEabWWWW', 'Friend 1Q', 'Friend 2'], 'stored in record 0x840dc (MW2PRM.CFG)', str(nm))
    raw = open(os.path.join(gd, 'MW2PRM.CFG'), 'rb').read()[0x10 + 0x14 + 0x14:0x10 + 0x14 + 0x24]
    c(raw == b'MIKEabWWWW\0' + orig[11:], 'strcpy over the field: the old tail stays', '%r (was %r)' % (raw, orig))
    log, _ = run('wolf', 'l 85,170;tZZ;k enter', clan=0)
    c("sc: name 0" not in log and _prm_names(gd)[0][0] == 'MIKEabWWWW', 'a clan star: the player\'s own name is not typed', log[-200:])
    log, _ = run('wolf2', 'l 315,136;k backspace;tX;k enter', clan=0)
    c(_prm_names(gd)[0][1] == 'Friend 1X', 'a clan star: a wingman\'s name is (the shared record)', str(_prm_names(gd)))


@sequence
def shell_ia_names_from_record(c):
    """the Instant Action pilots' names come from the star records (MW2SHELL: friendly record 0x840dc - the clans' star,
    whose slot 0 the roster fills with the pilot's name (0x370ba / 0x38644) - and enemy 0x8415c); FUN_0001d540 writes
    each slot's name into the lance files (GPS +0x36, 15 characters). The port had used the registered pilot"""
    shell = os.path.join(REPO, 'mw2shell')
    gd, cfg = _shell_game(c)
    p = os.path.join(gd, 'MW2PRM.CFG')
    d = bytearray(open(p, 'rb').read())
    for base, k, name in ((0x10, 0, b'ZED'), (0x10, 2, b'Wingo'), (0x90, 1, b'Baddie')):
        o = base + 0x14 + 0x24 * k + 0x14
        d[o:o + 16] = name + b'\0' * (16 - len(name))
    open(p, 'wb').write(bytes(d))
    e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SAVE_DIR': gd,
              'MW2_SHELL_SCREEN': '13', 'MW2_SHELL_CLAN': '2', 'MW2_SHELL_FRAMES': '2', 'MW2_SC_EVENTS': '',
              'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'sc.ppm')})
    log = subprocess.run([shell], env=e, cwd=REPO, capture_output=True, text=True, timeout=120 * TSCALE).stdout
    c("sc: names 'ZED' 'Friend 1' 'Wingo'" in log, 'Star Configuration: the record\'s names (not the registry\'s MIKE)', log[-200:])
    e.update({'MW2_SHELL_SCREEN': '7', 'MW2_SHELL_CLICKS': '0', 'MW2_SIM': 'echo %s', 'MW2_SHELL_FRAMES': '3'})
    del e['MW2_SC_EVENTS']
    subprocess.run([shell], env=e, cwd=REPO, capture_output=True, timeout=120 * TSCALE)

    def names(fn):
        b = open(os.path.join(gd, fn), 'rb').read()
        out, i = [], b.find(b'GPS')
        while i >= 0:
            out.append(b[i + 54:i + 69].split(b'\0')[0].decode('latin-1'))
            i = b.find(b'GPS', i + 3)
        return out
    u, en = names('USERSTAR.BWD'), names('EN01STAR.BWD')
    c(u[:1] == ['ZED'] and 'Wingo' in u, 'USERSTAR.BWD: the player and wingmen as the record names them', str(u))
    c('Baddie' in en, 'EN01STAR.BWD: the enemy names from record 0x8415c', str(en))


@sequence
def shell_customize_ammo_bins(c):
    """CUSTOMIZE ammo bin numbers as MW2SHELL keeps them (internal id 10000 + weapon x 100 + bin; load 0x310e2 numbers a
    weapon's bins 1.. in the file's link order; ADD AMMO 0x2f590 = its bins + 1; DELETE AMMO 0x2f820 takes bin #n
    wherever it sits; DELETE WEAPON 0x2f230 / 0x2b0d0 numbers the type's later weapons (and their bins) down; the save
    0x30732 writes link ids 10000 + type x 100 + 1.. per type in table order). Dire Wolf DRW00STD: links 11701 (UAC/5),
    10201 (LRM 10), 11702, 11703, 10202 - the right torso holds UAC/5 bins #2 / #3, the right arm #1 (the port had
    numbered by slot order: #1 / #2 / #3)"""
    shell = os.path.join(REPO, 'mw2shell')
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    d = os.path.join(OUT, c.name)
    os.makedirs(d, exist_ok=True)

    def run(ops):
        e = _shell_env(d, MW2_SHELL_LAB_EDIT='drw00std', MW2_LAB_PAGE=10, MW2_SHELL_FRAMES=1, MW2_LAB_OPS=ops + ';',
                       MW2_SHELL_SHOT=os.path.join(d, 'lab.ppm'))
        out = subprocess.run([shell, mech2], env=e, capture_output=True, text=True, timeout=120).stdout
        crit = dict((l.split(':')[0][9:], l.split(': ', 1)[1]) for l in out.splitlines() if l.startswith('crit loc '))
        pool = [l[11:] for l in out.splitlines() if l.startswith('crit pool: ')]
        links = next((l.split(':', 1)[1].split() for l in out.splitlines() if l.startswith('saved links:')), [])
        return crit, pool, links

    crit, pool, links = run('')
    c(crit.get('1 slot 8') == 'Ammo (Ultra AC/5 #1) #2' and crit.get('1 slot 9') == 'Ammo (Ultra AC/5 #1) #3' and
      crit.get('4 slot 10') == 'Ammo (Ultra AC/5 #1) #1' and crit.get('3 slot 10') == 'Ammo (LRM 10 #1) #2',
      'loaded: bins numbered in the link order', str(crit))
    c(links == ['11701>1701', '10201>201', '11702>1701', '11703>1701', '10202>201'], 'saved as the retail file', str(links))
    crit, pool, links = run('d4')
    c(crit.get('1 slot 9') == '-' and crit.get('1 slot 8') == 'Ammo (Ultra AC/5 #1) #2', 'DELETE AMMO: bin #3 goes (placed)', str(crit))
    crit, pool, links = run('d4;a4')
    c(pool == ['Ammo (Ultra AC/5 #1) #3 (1)'], 'ADD AMMO: bin #3 again, unassigned', str(pool))
    crit, pool, links = run('a5;a5;a4')
    c(pool == ['Ammo (LRM 10 #1) #3 (1)', 'Ammo (LRM 10 #1) #4 (1)', 'Ammo (Ultra AC/5 #1) #4 (1)'], 'ADD AMMO numbers per weapon', str(pool))
    c(links[-3:] == ['10203>201', '10204>201', '11704>1701'], 'saved link ids per type in table order', str(links))
    crit, pool, links = run('x6')   # Pulse Laser (Large) #1 deleted: #2..#4 become #1..#3
    c(crit.get('4 slot 2') == 'Pulse Laser (Large) #1' and crit.get('5 slot 4') == 'Pulse Laser (Large) #3',
      'DELETE WEAPON: the type\'s later weapons number down', str(crit))


def _gf1_patch(path, vib=(0, 0, 0), trem=(0, 0), sustain=200, modes=0x65, rates=None, offs=None, rate=44100, n=44100,
               hz=440, root=440000):
    """a GF1 patch (GF1PATCH110) with one 16-bit looped (whole sample) sine sample, by default 440 Hz at 44100 for 1 s
    with root 440 Hz: envelope rates 63 to the sustain level (or rates / offs), vibrato (sweep, rate, depth), tremolo
    (rate, depth)"""
    import struct
    data = b''.join(struct.pack('<h', int(20000 * math.sin(2 * math.pi * hz * i / rate))) for i in range(n))
    hdr = b'GF1PATCH110\0ID#000002\0' + b'\0' * 60 + bytes([1, 0, 0]) + struct.pack('<HHI', 1, 127, len(data)) + b'\0' * 36
    ins = struct.pack('<H', 0) + b'test'.ljust(16, b'\0') + struct.pack('<I', len(data) + 96) + bytes([1]) + b'\0' * 40
    lay = bytes([0, 0]) + struct.pack('<I', len(data) + 96) + bytes([1]) + b'\0' * 40
    smp = b'sine'.ljust(7, b'\0') + bytes([0]) + struct.pack('<III', len(data), 0, len(data)) + struct.pack('<H', rate)
    smp += struct.pack('<III', 8176, 12543854, root) + struct.pack('<h', 0) + bytes([7])
    smp += bytes(rates or [63, 63, 63, 63, 63, 63]) + bytes(offs or [sustain, sustain, sustain, 0, 0, 0])
    smp += bytes([0, trem[0], trem[1], vib[0], vib[1], vib[2], modes]) + struct.pack('<hH', 60, 1024) + b'\0' * 36
    assert len(hdr) == 129 and len(ins) == 63 and len(lay) == 47 and len(smp) == 96
    with open(path, 'wb') as f:
        f.write(hdr + ins + lay + smp + data)


def _xmi(events):
    """FORM XMID / EVNT from [(delay ticks, bytes)]"""
    import struct
    ev = b''
    for delay, b in events:
        while delay > 127:
            ev += bytes([127]); delay -= 127
        if delay:
            ev += bytes([delay])
        ev += b
    ev += b'\xff\x2f\x00'
    body = b'XMID' + b'EVNT' + struct.pack('>I', len(ev)) + ev
    return b'FORM' + struct.pack('>I', len(body)) + body


def _vlq(v):
    out = [v & 0x7f]
    v >>= 7
    while v:
        out.insert(0, (v & 0x7f) | 0x80); v >>= 7
    return bytes(out)


@sequence
def gus_driver_lfo_volume(c):
    """the GUS music as MW2's Miles driver ULTRA.MDI plays it (src/gusmid.c): vibrato a triangle LFO ticked by GF1 timer 2
    (45.29 Hz) - patch rate 50 -> (50 x 2334 + 5000) / 100 = 1217 mHz -> 9 ticks a quarter, a 0.795 s period; depth 84
    (4 semitones, ratio 1.2599) -> +-13 % of the pitch; tremolo only at the sustain point, depth 255 -> +-16 of the
    8-bit level (12 dB from trough to peak); velocity / volume through the curve 0x5196 into the envelope levels
    (offset x v / 255 in the GF1's log scale): sustain 200 at velocity 127 / volume 100 -> level 193, velocity 64 -> 170"""
    import struct, wave
    import numpy as np
    xmiplay = os.path.join(REPO, 'xmiplay')
    d = os.path.join(OUT, c.name)
    os.makedirs(os.path.join(d, 'MIDI'), exist_ok=True)
    _gf1_patch(os.path.join(d, 'MIDI', 'vib.pat'), vib=(0, 50, 84))
    _gf1_patch(os.path.join(d, 'MIDI', 'trem.pat'), trem=(50, 255))
    _gf1_patch(os.path.join(d, 'MIDI', 'plain.pat'))
    with open(os.path.join(d, 'MIDI', 'ULTRAMID.INI'), 'w') as f:
        f.write('0, 0, 0, 0, 0, vib\n1, 1, 1, 1, 1, trem\n2, 2, 2, 2, 2, plain\n')

    def render(name, events, secs):
        xp = os.path.join(d, name + '.xmi')
        open(xp, 'wb').write(_xmi(events))
        out = os.path.join(d, name + '.wav')
        subprocess.run([xmiplay, xp, '-', d, out, str(secs)], capture_output=True, timeout=120)
        w = wave.open(out)
        a = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).astype(float).reshape(-1, 2)
        return a[:, 0] + a[:, 1]

    # vibrato: the pitch from the zero crossings (A4 = 440 Hz)
    x = render('vib', [(0, b'\xc0\x00'), (0, b'\x90\x45\x7f' + _vlq(600))], 4)
    z = np.nonzero((x[:-1] <= 0) & (x[1:] > 0))[0]
    zt = z / 44100.0
    fr = 1.0 / np.diff(zt)
    tm = zt[1:]
    sel = (tm > 0.5) & (tm < 3.5)
    fmax, fmin = fr[sel].max(), fr[sel].min()
    c(abs(fmax / 440 - 1.12996) < 0.012 and abs(fmin / 440 - 0.87004) < 0.012, 'vibrato +-13 % (depth 84: 2^(4/12), half)',
      '%.1f .. %.1f Hz' % (fmin, fmax))
    pk = tm[sel][np.argmax(fr[sel])]
    peaks = [t for t, f in zip(tm[sel], fr[sel]) if f > 440 * 1.11]
    groups = [peaks[0]] if peaks else []
    for t in peaks[1:]:
        if t - groups[-1] > 0.3:
            groups.append(t)
    per = np.diff(groups).mean() if len(groups) > 1 else 0
    c(abs(per - 36 / (1 / (69 * 320e-6))) < 0.03, 'vibrato period 36 ticks of 45.29 Hz (0.795 s)', '%.3f s (%s)' % (per, groups[:5]))
    # tremolo: the level at the sustain point swings 4 x (16 x 16 12-bit units each way = 2 octaves of the GF1 scale)
    x = render('trem', [(0, b'\xc0\x01'), (0, b'\x90\x45\x7f' + _vlq(600))], 4)
    env = np.abs(x).reshape(-1, 441).max(1)   # 10 ms peaks
    e = env[50:350]
    c(abs(e.max() / e.min() - 4.0) < 0.35, 'tremolo depth 255: 12 dB trough to peak', '%.2f' % (e.max() / e.min()))
    # velocity through the curve: sustain 200 -> 193 (vel 127) vs 170 (vel 64), the GF1 log scale
    x = render('vel', [(0, b'\xc0\x02'), (0, b'\x90\x45\x7f' + _vlq(60)), (120, b'\x90\x45\x40' + _vlq(60))], 3)
    a127, a64 = np.abs(x[int(0.2 * 44100):int(0.45 * 44100)]).max(), np.abs(x[int(1.2 * 44100):int(1.45 * 44100)]).max()
    gf1 = lambda v: (256 + (v & 255)) * 2.0 ** (v >> 8)
    want = gf1(193 * 16) / gf1(170 * 16)
    c(abs(a127 / a64 / want - 1) < 0.03, 'velocity 127 / 64: levels 193 / 170 of the 8-bit log volume', '%.3f want %.3f' % (a127 / a64, want))


@sequence
def red_flash_dropped_while_fading(c):
    """a red flash asked for while a palette fade runs is dropped (0x1002ad50 / DOS 0x3e7d0 with mode 1: no source palette,
    return 0) - its way back included - but still counted (DAT_1024cd5c, 0x1001e6c0): hits at 4.0 s (n 1: 72 ticks, the
    fade in 36 + back 36 = 0.4 s; DOS 36 + 5 frames), 4.15 s (n 2: inside it, dropped), 5.0 s (n 3: 217 ticks; DOS 73 / 218 in its fixed
    point, its way back in frames)"""
    hits = {'MW2_TEST_RFLASH': '4:1,4.15:1,5:1'}   # (the request a breaching CT / head hit raises, combat.c)
    for tag, extra in (('', {}), ('_dos', {'dos_look': True})):
        r = c.run(tag, secs=7, env=hits, nostart=True, **extra)
        durs = [int(x) for x in re.findall(r'^FLASH now=\d+ dur=(\d+)', r.out, re.M)]
        drop = re.findall(r'^FLASH_DROPPED now=(\d+) dur=(\d+) n=(\d+)', r.out, re.M)
        want = [72, 217] if not tag else [73, 218]
        c(durs == want, tag + ' flashes: the first and the third (n = 3: the dropped one counted)', '%s' % durs)
        c(len(drop) == 1 and drop[0][2] == '2', tag + ' the second, inside the first fade, dropped', '%s' % drop)


@sequence
def dos_cockpit_projection(c):
    """the DOS look's cockpit pixel for pixel as DOSBox (YELLSCN1 1024 x 768 at rest, docs/reference/
    dos_cockpit_yell_dosbox.png): MW2.EXE projects in integers - round(world) - round(eye) (whole cm), the camera rows
    built from the 16.16 angles through its sine table (0x3a838, 0x3b522, 0x3f230) and scaled by the zoom mantissas
    (0x3ece0), >> 27 rounded, ((x << s) / z + 2) >> 2 (0x3dfb7) - and draws the cockpit set's polygons in the order its
    quicksort leaves them (0x3cea0, equal keys not kept in order). dosbox-debug: every cockpit vertex's camera integers
    and screen point and the draw list's order reproduced. Before: strut edges 1-3 px off and two equal-key polygons
    swapped (77 % of the strut pixels as DOS, the dither phase flipping with the edges); now every one"""
    from PIL import Image
    import numpy as np
    ref = np.array(Image.open(os.path.join(REPO, 'docs', 'reference', 'dos_cockpit_yell_dosbox.png')).convert('RGB')).astype(np.int32)
    r = c.run('', secs=8, throttle=0, nostart=True, mech='maddog/mdg00std', size='1024x768', dos_look=True, shots=[(7.5, 'cp')])
    path = r.shots.get('cp')
    c(path and os.path.exists(path), 'picture')
    if not path or not os.path.exists(path):
        return
    w, h, px = ppm(path)
    a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)
    sat = lambda im: (im.max(2) - im.min(2)) > 40   # the HUD's own colours (green, amber, ...) left out, and their edges
    hud = sat(ref) | sat(a)
    for _ in range(4):
        hud = hud | np.roll(hud, 1, 0) | np.roll(hud, -1, 0) | np.roll(hud, 1, 1) | np.roll(hud, -1, 1)
    strut = ((ref.sum(2) < 160) | (a.sum(2) < 160)) & ~hud
    strut[:60] = False                 # (the HUD's heading tape)
    strut[550:700, 20:210] = False     # (the target display)
    agree = (a == ref).all(2)[strut].mean()
    c(strut.sum() > 80000, 'the struts in view', '%d px' % strut.sum())
    c(agree >= 0.999, 'every strut pixel as DOSBox (edges, dither phase, overlaps)', '%.5f (before: 0.766)' % agree)


@sequence
def titanium_bank1_frames(c):
    """TEXTURES TITANIUM steps its own map's bank-1 frame groups as the 3D editions do (Mw2win.exe 0x401560 loads
    MERCSW.DLL - SimMain / SimWindowProc - as the 16-bit build's engine; mercsw 0x10001c74 every frame: (now - time) /
    rate frames round the group, chunk handlers 0x100719c8.. BMPJ / BMID / BSEC / BMEN as 0x1002cf10..). MAROSCN1's fire
    slot 0x9b in the Titanium table: 17 frames at 10 ticks; the port had held frame 0 (skipped without titanium/)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    r = c.run(secs=3.2, mission='MAROSCN1', mech=None, nostart=True,
              env={'MW2_CONFIG': titanium_cfg('titanium_bank1_frames', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'),
                   'MW2_TEXTURES': 'titanium', 'MW2_ANIM_LOG': '0x9b'})
    a = [(float(t), int(f), int(n), int(rt)) for t, f, n, rt in re.findall(r'^TIANIM t=([\d.]+) slot 0x9b frame (\d+) of (\d+) rate (\d+)', r.out, re.M)]
    c(a and all(n == 17 and rt == 10 for t, f, n, rt in a), 'the Titanium slot 0x9b: 17 frames, 10 ticks each', str(a[:2]))
    c(len(set(f for t, f, n, rt in a)) == 17, 'every frame shown in 3 s', str(sorted(set(f for t, f, n, rt in a))))
    c(a and all(f == int(t * 182 / 10 + 1e-6) % 17 or f == (int(t * 182 / 10) - 1) % 17 for t, f, n, rt in a),
      'frame = (ticks / 10) mod 17 from the mission start', str(a[:4]))


@sequence
def dos_unit_hips_eye(c):
    """the DOS edition stands a mech's hips at its feet + the MGEO centre (dosbox-debug memory, MAROSCN1 / YELLSCN1: the
    player's root object at y 550, its hips node's local translation (0, 0, 0) though the record's OBJ gives (0, 671, 17)
    for the Mad Dog, every object's world position whole units). So the cockpit eye - the camera, DAT_0014fe94.. - is at
    (42388, 931, -32100) at the MARO start, not the port's (42371, 1052, -32100): the whole world had sat ~1.2 m too low
    in the DOS look (the MARO start view ~10-20 px lower than DOSBox). The 3D looks keep the port's placement"""
    r = c.run('', secs=1.0, mission='MAROSCN1', mech='maddog/mdg00std', nostart=True, dos_look=True, env={'MW2_DEBUG_EYE': '1'})
    e = re.findall(r'^eye (-?\d+) (-?\d+) (-?\d+)', r.out, re.M)
    c(e and e[-1] == ('42388', '931', '-32100'), 'DOS look: the eye where DOSBox has the camera', '%s' % e[-1:])
    r3 = c.run('_3d', secs=1.0, mission='MAROSCN1', mech='maddog/mdg00std', nostart=True, env={'MW2_DEBUG_EYE': '1'})
    e3 = re.findall(r'^eye (-?\d+) (-?\d+) (-?\d+)', r3.out, re.M)
    c(e3 and e3[-1] == ('42395', '1084', '-32109'), 'the 3D looks unchanged (the 3Dfx Mad Dog, hips at its OBJ offset)', '%s' % e3[-1:])


def no_star_files():
    return dict.fromkeys(['USERSTAR.BWD', *('EN%02dSTAR.BWD' % k for k in range(1, 6))])


@sequence
def no_units_player_runs(c):
    """PROVSCN1 launched alone (no star files: no units at all) - DOS ends it at once ("Press any key to exit...",
    DOSBox, the start view drawn: docs/reference/prov_start_dosbox.png); the port had skipped the whole player update when
    a mission had no actors (no cockpit, no camera of the player's). Now the player runs and the mission ends at once as
    in DOS"""
    r = c.run('', secs=1.0, mission='PROVSCN1', mech=None, nostart=True, dos_look=True, files=no_star_files(), dump='/0.0333',
              env={'MW2_DEBUG_EYE': '1'})
    c(re.search(r'^eye ', r.out, re.M) is not None, 'the cockpit camera rides the player\'s eye')
    first_win = next((s for s in r.states if s.get('outcome') == 2), None)
    c(first_win is not None and first_win['now'] <= 100, 'successful within the opening frames',
      str(first_win and first_win['now']))


@sequence
def dos_fog_polygon_key(c):
    """the DOS fog is one step per polygon: the level less ((key << 4) / LITE +24) >> 4 with the key the polygon's largest
    corner camera z in quarter units (0x3e1de -> 0x38ae0 -> 0x38ee0; DAT_0014fcc0 = 0), not the pixel's depth in cm.
    PROVSCN1's start view (docs/reference/prov_start_dosbox.png, DOSBox: the mission ends at once with the view drawn):
    the spire and its mirrored PROVMTN2 copy below the horizon (OBJ y scale -2 / -3) were 1-3 levels too dark. Before:
    86 % of the spire area as DOSBox, now 97.6 % (whole view 87 -> 93 %; MARO 86 -> 91 %, YELL 94.5 -> 97.7 % of the whole frame)"""
    from PIL import Image
    import numpy as np
    ref = np.array(Image.open(os.path.join(REPO, 'docs', 'reference', 'prov_start_dosbox.png')).convert('RGB')).astype(np.int32)
    config = os.path.join(OUT, c.name, 'exact.cfg')
    os.makedirs(os.path.dirname(config), exist_ok=True)
    with open(config, 'w') as f:
        f.write('render=full-native\n')
    r = c.run('', secs=1.0, throttle=0, mission='PROVSCN1', nostart=True, mech='maddog/mdg00std', size='1024x768', dos_look=True,
              shots=[(0.6, 'p')], files={name: None for name in no_star_files() if name != 'USERSTAR.BWD'},
              env={'MW2_CONFIG': config})
    c(r.msg_time('Destroy Enemy Mech Star 1 successful.') is None,
      'speech-enabled Proving Grounds does not display an objective banner')
    path = r.shots.get('p')
    c(path and os.path.exists(path), 'picture')
    if not path or not os.path.exists(path):
        return
    w, h, px = ppm(path)
    a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)
    sp = (a[200:580, 100:360] == ref[200:580, 100:360]).all(2).mean()
    c(sp >= 0.95, 'the spire and its mirrored copy as DOSBox (fog per polygon)', '%.4f (before: 0.864)' % sp)
    allf = (a[:700] == ref[:700]).all(2).mean()
    c(allf >= 0.92, 'the start view above the message bar', '%.4f (before: 0.870)' % allf)


@sequence
def ati_ground_mips(c):
    """RENDERER = ATI RAGE (user report: "the ATi mode doesn't load the textures the same way"): one filter state,
    "Filter Textures" on = C3D_ETFILT_MINPNT_MAG2BY2 (0x10068570), but the sky and ground fills register their textures
    with a mip chain (0x1002e690 / 0x1002e7a0 -> 0x1002bc60 mip flag 1 -> 0x10068450 -> 0x10068240: 2x2 box levels,
    0x10068080) while models, terrain and scrub have none (0x1002e059 / 0x100686b0: mip flag 0). The port had point
    sampled the ground's full-size texture: a grainy, sparkling ground toward the horizon (high-frequency level 7-9x the
    enhanced look's). Now point sampled in the nearest mip level: within 2x of the enhanced look's (trilinear), still
    above it (point, not bilinear). TNJ1 and CYAN"""
    def hf(path, box):
        if not (path and os.path.exists(path)):
            return -1.0
        import numpy as np
        w, h, a = ppm(path)
        A = np.frombuffer(a, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.float64).mean(2)
        x0, y0, x1, y1 = int(box[0] * w), int(box[1] * h), int(box[2] * w), int(box[3] * h)
        S = A[y0 - 1:y1 + 1, x0 - 1:x1 + 1]
        m = sum(S[1 + dy:S.shape[0] - 1 + dy, 1 + dx:S.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)) / 9.0
        return float(np.abs(A[y0:y1, x0:x1] - m).mean())
    # the flat ground just below the horizon (strongest minification), clear of the mechs and the cockpit struts
    for mission, ground in (('TNJ1SCN1', (0.55, 0.52, 0.70, 0.62)), ('CYANSCN1', (0.40, 0.52, 0.60, 0.62))):
        a = c.run('_ati_' + mission[:4], secs=1.5, throttle=0, twist=0, mission=mission, nostart=True, shots=[(1, 'v')],
                  size='640x400', lookati=True)
        e = c.run('_enh_' + mission[:4], secs=1.5, throttle=0, twist=0, mission=mission, nostart=True, shots=[(1, 'v')],
                  size='640x400')
        ha, he = hf(a.shots.get('v'), ground), hf(e.shots.get('v'), ground)
        c(he > 0 and he < ha < 2.0 * he, mission + ': the ATi ground point sampled in its nearest mip level',
          'high-frequency ATi %.2f, enhanced %.2f (without mips: 7-9x)' % (ha, he))
        c.note('%s ground high-frequency: ATi %.2f, enhanced %.2f' % (mission, ha, he))


# ---------------------------------------------------------------- RENDERER RENDITION (the Titanium plugin zredline.dll)

@sequence
def rendition_look(c):
    """RENDERER RENDITION (port; the Titanium edition's Rendition Verite plugin zredline.dll): the Titanium textures
    whatever TEXTURES says, bilinear without mips (VL_SetSrcFilter 1 at 0x10002623, mip pick 0x10004390 never on) and
    the Titanium fog per vertex (VL_SetF per vertex, 0x100056d8). CYANSCN1 against RENDERER ENHANCED + TEXTURES
    TITANIUM, the same frame (SILVSCN1: Titanium fog Z 15000): the same scene, the textures sharper and shimmering where
    minified - the distant ground and world, the clouds (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    shots = [(2.5, 'view')]
    r = c.run(secs=3, throttle=0, nostart=True, mission='SILVSCN1', shots=shots, edition='rendition',
              env={'MW2_CONFIG': titanium_cfg('rendition_look', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'),
                   'MW2_TEXTURES': 'original'})   # (RENDITION takes the Titanium textures all the same)
    m = re.search(r'titanium: (\d+) textures from the Titanium archive', r.out)
    c(m is not None and int(m.group(1)) > 0, 'the Titanium textures with TEXTURES ORIGINAL asked', m.group(0) if m else 'no titanium line')
    c('rendition: bilinear without mips, the Titanium fog per vertex' in r.out, 'the Rendition look applied')
    e = c.run('_enh', secs=3, throttle=0, nostart=True, mission='SILVSCN1', shots=shots,
              env={'MW2_CONFIG': titanium_cfg('rendition_look_enh', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'),
                   'MW2_TEXTURES': 'titanium'})
    c('rendition:' not in e.out, 'ENHANCED + TITANIUM: not the Rendition look')
    whole = mean_diff(r.shots.get('view'), e.shots.get('view'), box=(0, 0, 1, 1))
    low = mean_diff(r.shots.get('view'), e.shots.get('view'), box=(0, 0.45, 1, 1))
    c(0 <= whole < 12, 'the same scene (sky dome, clear colour, models)', 'mean diff %.2f' % whole)
    c(low > 0.3, 'the ground and world differ (bilinear without mips, vertex fog)', 'lower mean diff %.2f' % low)
    c.note('mean diff vs ENHANCED + TITANIUM: whole %.2f, lower half %.2f' % (whole, low))


@sequence
def rendition_rgb565_frame(c):
    """Rendition's Vulkan mission is blended into an RGB565 framebuffer before presentation."""
    import numpy as np
    tdir = titanium_dir()
    if not tdir:
        c.note('no Titanium folder')
        return
    cfg = titanium_cfg(c.name, tdir)
    env = {'MW2_CONFIG': cfg, 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'), 'MW2_TEST_SKY_STILL': '1'}
    for mode in ('native', '320x200'):
        r = c.run('_' + mode, secs=0.4, throttle=0, nostart=True, mission='SILVSCN1', size='640x480',
                  edition='rendition', env={**env, 'MW2_RENDER': mode})
        if 'gpu: Vulkan (llvmpipe' not in r.out:
            c.note('RGB565 colour attachment check requires software Vulkan')
            return
        path = r.shots['final']
        if not c(os.path.isfile(path), mode + ' frame captured'):
            continue
        w, h, pixels = ppm(path)
        colors = np.frombuffer(pixels, dtype=np.uint8).reshape(h, w, 3).astype(np.float32)
        scale = np.array([31, 63, 31], dtype=np.float32) / 255
        expanded = np.round(colors * scale) / scale
        c(np.count_nonzero(colors) > w * h and np.max(abs(expanded - colors)) <= 1.01,
          mode + ' frame uses the RGB565 colour steps', 'maximum error %.3f' % np.max(abs(expanded - colors)))


@sequence
def rendition_look_switch(c):
    """the in-mission Renderer to RENDITION from ENHANCED / ORIGINAL (switch_look): the Titanium textures come with it
    (TEXTURES follows, locked), and back to ENHANCED the Titanium textures stay; saved as renderer= / textures=; the
    GRAPHICS menu's Textures row is locked with RENDITION (4 does nothing); without the titanium/ folder RENDITION is
    not offered (MW2_EDITION=rendition -> enhanced) (skipped without the titanium/ folder)"""
    tdir = titanium_dir()
    if not tdir:
        c.note('no titanium/ folder: skipped')
        return
    shots = [(2.5, 'before'), (4.0, 'rendition'), (5.5, 'enhanced')]
    cfg = titanium_cfg('rendition_look_switch', tdir)
    r = c.run(secs=6, throttle=0, nostart=True, mission='YELLSCN1', shots=shots,
              env={'MW2_CONFIG': cfg, 'MW2_TEST_VIDEO': '3:rendition,4.5:enhanced'})
    i1 = r.out.find('video mode: rendition, textures titanium')
    i2 = r.out.find('video mode: enhanced, textures titanium')
    c(i1 >= 0, 'Renderer to rendition: textures titanium with it', 'no "video mode: rendition, textures titanium"')
    c(i2 > i1 >= 0, 'Renderer back to enhanced (textures kept)', 'no "video mode: enhanced, textures titanium" after it')
    blue = [count_px(r.shots.get(k), lambda R, G, B: (B > R + 80) & (B > G + 80), (0, 0, 1, 0.45)) for k in ('before', 'rendition', 'enhanced')]
    c(0 <= blue[0] < 200 and blue[1] > 2000, 'the Titanium sky with RENDITION (YELL sky=64,64,200)', 'blue pixels %s' % blue)
    c(r.last.get('t', 0) >= 5.5, 'the mission runs on through the switches')
    with open(cfg) as f:
        saved = f.read()
    c('renderer=enhanced' in saved and 'textures=titanium' in saved, 'saved as renderer= / textures=', saved)
    # the menu: Esc, 2 (Graphics), 4 (Textures) does nothing with RENDITION, 0 accepts
    keys = [(3, 'esc'), (3.3, '2'), (3.6, '4'), (3.9, '0'), (4.2, 'esc')]
    m = c.run('_menu', secs=5, throttle=0, nostart=True, mission='YELLSCN1', keys=keys, edition='rendition',
              env={'MW2_CONFIG': titanium_cfg('rendition_look_switch_menu', tdir), 'MW2_SKYGND': os.path.join(tdir, 'SKYGND.PAR'),
                   'MW2_TEXTURES': 'titanium'})
    c('video mode:' not in m.out, 'RENDITION: the Textures row locked (no look switch)', m.out[-300:])
    # no Titanium folder: RENDITION falls back to the enhanced look
    nt = os.path.join(OUT, 'rendition_look_switch', 'noti.cfg')
    with open(nt, 'w') as f:
        f.write('game=%s\nrenderer=rendition\ntitanium=/nonexistent\n' % os.path.join(OUT, 'rendition_look_switch', 'game'))
    n = c.run('_noti', secs=2, throttle=0, nostart=True, mission='YELLSCN1', edition='rendition', env={'MW2_CONFIG': nt})
    c('rendition:' not in n.out and 'textures from the Titanium archive' not in n.out, 'no titanium/ folder: no Rendition look')
    c.note('saturated-blue sky pixels before / rendition / enhanced: %s' % blue)


@sequence
def rendition_smoke_unkeyed(c):
    """RENDERER RENDITION, an LRM volley: zredline keys nothing for the particles (format-1 texture, Render type 7 ->
    states 0x2a, no chroma, 0x100030d2; ARGB4444 without the key substitution, 0x1000413f), so the black around
    particle.PID's disc is drawn at the same 3 / 15 - the trail darker than ENHANCED + TITANIUM's keyed discs, same
    frame (skipped without the titanium/ folder or particle.PID)"""
    tdir = titanium_dir()
    pid = None
    for d in (tdir, os.path.dirname(os.path.realpath(os.path.join(tdir, 'MW2.PRJ'))) if tdir else None):
        if d and os.path.exists(os.path.join(d, 'particle.PID')):
            pid = os.path.join(d, 'particle.PID')
    if not tdir or not pid:
        c.note('no titanium/ folder or no particle.PID: skipped')
        return
    tmp = os.path.join(OUT, 'rendition_smoke_dir')
    os.makedirs(tmp, exist_ok=True)
    for fn, src in (('MW2.PRJ', os.path.join(tdir, 'MW2.PRJ')), ('SKYGND.PAR', os.path.join(tdir, 'SKYGND.PAR')), ('particle.PID', pid)):
        dst = os.path.join(tmp, fn)
        if not os.path.exists(dst):
            os.symlink(os.path.realpath(src), dst)
    shots = [(3.6, 'smoke')]
    keys, hold = [(2.5, 'backslash')], [(2.8, 3.0, 'space')]
    box = (0.3, 0.25, 0.7, 0.7)
    r = c.run(secs=4, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, keys=keys, hold=hold, edition='rendition',
              env=titanium_chase_env('rendition_smoke', tmp, 4))
    c(re.search(r'titanium: missile smoke from ([\d.]+) s', r.out) is not None, 'the missiles smoke', r.out[-300:])
    e = c.run('_enh', secs=4, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, keys=keys, hold=hold,
              env=titanium_chase_env('rendition_smoke_enh', tmp, 4))
    o = c.run('_off', secs=4, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, keys=keys, hold=hold, edition='rendition',
              env=dict(titanium_chase_env('rendition_smoke_off', tmp, 4), MW2_NO_PARTICLES='1'))
    oe = c.run('_enh_off', secs=4, throttle=0, nostart=True, mission='CYANSCN1', shots=shots, keys=keys, hold=hold,
               env=dict(titanium_chase_env('rendition_smoke_enh_off', tmp, 4), MW2_NO_PARTICLES='1'))

    def dark(p, q):   # the trail's darkening: pixels darker than the same look's frame without particles
        if not (p and q and os.path.exists(p) and os.path.exists(q)):
            return -1
        import numpy as np
        w, h, a = ppm(p)
        _, _, b = ppm(q)
        x0, y0, x1, y1 = int(box[0] * w), int(box[1] * h), int(box[2] * w), int(box[3] * h)
        A = np.frombuffer(a, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[y0:y1, x0:x1].astype(np.int32).sum(2)
        B = np.frombuffer(b, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[y0:y1, x0:x1].astype(np.int32).sum(2)
        return int(((B - A) > 12).sum())
    dr, de = dark(r.shots.get('smoke'), o.shots.get('smoke')), dark(e.shots.get('smoke'), oe.shots.get('smoke'))
    c(dr > 0 and dr > de, 'RENDITION: the unkeyed squares darken more of the trail than the keyed discs', 'darkened px %d vs %d' % (dr, de))
    c.note('pixels darkened by the trail (vs no particles): RENDITION %d, ENHANCED + TITANIUM %d' % (dr, de))

@sequence
def dos_altitude_tape_top(c):
    green = lambda r, g, b: (r < 40) & (g > 90) & (b < 40)
    label_box = (8 / 640, 213 / 480, 46 / 640, 223 / 480)
    for height in (184, 198, 206, 226):
        run = c.run('_' + str(height), secs=0.2, throttle=0, size='640x480', mission='UMBESCN1',
                    dos_look=True, nostart=True, mech=None, env={'MW2_START': f'0,0,{height * 100}', 'MW2_CLAN': '1'})
        image = run.shots['final']
        label = count_px(image, green, label_box)
        upper = count_px(image, green, (8 / 640, 178 / 480, 40 / 640, 208 / 480))
        lower = count_px(image, green, (8 / 640, 235 / 480, 49 / 640, 267 / 480))
        c(upper > 0 if height == 184 else upper == 0,
          f'{height} m draws the expected rows above the caret', str(upper))
        if height > 200:
            c(label == 207, f'{height} m shows the original >200 glyphs', str(label))
        c(lower == 0 if height == 226 else lower > 100,
          f'{height} m clips the remaining tape to its visible rows', str(lower))
    last = 4134
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
    jump = c.run('_jump', secs=last / 182 + 0.01, throttle=0, twist=0, size='640x480', mission='UMBESCN1',
                 dos_look=True, mech='nova/nva00std', dump='/0.001', hold=[(1869 / 182, 30, 'j')],
                 shots=[(22.4, 'above_200')], env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_CLAN': '1'})
    peak = max((state['y'] for state in jump.states), default=0)
    c(peak == 20300, 'the stock Nova reaches the original jump height on Umber Wall', str(peak))
    label = count_px(jump.shots['above_200'], green, label_box)
    c(label == 207, 'the altimeter shows >200 during the jump', str(label))


@sequence
def dos_hud_instrument_windows(c):
    """the HUD's instruments at the engine's pixels for the screen's own size (user report: the DOS-look altitude ladder
    ~27 px higher than DOSBox at 1024 x 768, 0 at y 330 for 357): every instrument window is its CPIT corners converted
    as c << 16 / 319 (199) x (w - 1) (h - 1), rounded (0x10006000 / 0x10005b70), and its reference point a 16.16
    fraction of the window's size in PIXELS (0x10005ec0 / DOS 0x13510) - the port had kept the 640 x 480 numbers in HUD
    units, right only for the 640 set. Altitude tape (DOS table 0x968e0 entry 22, (0.7, 0.5)): caret 1024 x 768 (79, 357), tape at the
    reference - its width, clipped to the window's rows y0..y1 inclusive, target / nav chevron (red for a nav too) two
    caret widths right; compass (entry 23, (0.5, 0.4)): (513, 56), the DOS look in whole degrees, right arrow x1 + 6;
    reticle at the view's centre row (h - 1) - ((h + 1) >> 1) (DOS 0x3f320 / 0x3ef30): 239 / 383; kph at entry 17's
    (0, 0.9): (551, 453) / (882, 727). DOSBox YELLSCN1 at rest, n (Nav Epsilon), e (Falcon Firemoth), 640 x 480 and
    1024 x 768: docs/reference/dos_hud_yell_{640,1024}_{nav,target}.png - every HUD pixel of the four instruments"""
    from PIL import Image
    import numpy as np
    boxes = {'altitude tape': (0, 175, 75, 272), 'compass': (222, 15, 421, 62), 'reticle': (290, 215, 350, 265),
             'kph': (530, 445, 600, 470)}
    for size, tag, k in (('640x480', '640', 1.0), ('1024x768', '1024', 1.6)):
        r = c.run('_' + tag, secs=12, throttle=0, nostart=True, mech=None, size=size, dos_look=True,
                  keys=[(8.5, 'n'), (10.5, 'e')], shots=[(10.0, 'nav'), (11.8, 'target')])
        for shot in ('nav', 'target'):
            path = r.shots.get(shot)
            if not c(path and os.path.exists(path), '%s %s picture' % (tag, shot)):
                continue
            ref = np.array(Image.open(os.path.join(REPO, 'docs', 'reference', 'dos_hud_yell_%s_%s.png' % (tag, shot))).convert('RGB')).astype(np.int32)
            w, h, px = ppm(path)
            a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)
            for name, b in boxes.items():
                x0, y0, x1, y1 = (int(round(v * k)) for v in b)
                A, B = a[y0:y1, x0:x1], ref[y0:y1, x0:x1]
                hud = ((A.max(2) - A.min(2)) > 60) | ((B.max(2) - B.min(2)) > 60)   # the HUD's own colours
                same = ((A == B).all(2) & hud).sum()
                c(hud.sum() > 50 and same == hud.sum(), '%s %s: the %s as DOSBox' % (tag, shot, name),
                  '%d of %d HUD pixels' % (same, hud.sum()))
    # the 3D editions keep their engine's layout at 640 x 480 (the 6 set): the altitude caret ALTMKR1 (0, 255, 85 in
    # the 3Dfx palette) at (50, 223), as before
    r = c.run('_3dfx', secs=1.0, throttle=0, nostart=True, mech=None, size='640x480', look3dfx=True, shots=[(0.6, 'v')])
    path = r.shots.get('v')
    if c(path and os.path.exists(path), '3Dfx picture'):
        w, h, px = ppm(path)
        a = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)[170:280, 0:80]
        mk = (a[..., 0] == 0) & (a[..., 1] == 255) & (a[..., 2] == 85)
        ys, xs = np.nonzero(mk)
        c(len(ys) and ys.min() + 170 == 223 and xs.min() == 50, '3Dfx 640 x 480: the altitude caret unchanged (x 50, y 223)',
          str((int(xs.min()), int(ys.min()) + 170) if len(ys) else None))



def ati_hf(path, box):
    """mean |pixel - its 3x3 mean| (luminance) over box (fractions of the frame); -1 if the shot is missing"""
    if not (path and os.path.exists(path)):
        return -1.0
    import numpy as np
    w, h, a = ppm(path)
    A = np.frombuffer(a, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.float64).mean(2)
    x0, y0, x1, y1 = int(box[0] * w), int(box[1] * h), int(box[2] * w), int(box[3] * h)
    S = A[y0 - 1:y1 + 1, x0 - 1:x1 + 1]
    m = sum(S[1 + dy:S.shape[0] - 1 + dy, 1 + dx:S.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)) / 9.0
    return float(np.abs(A[y0:y1, x0:x1] - m).mean())


def ati_diff_px(p1, p2, box):
    """pixels that differ between two shots inside box (fractions of the frame); -1 if either is missing"""
    if not (p1 and p2 and os.path.exists(p1) and os.path.exists(p2)):
        return -1
    import numpy as np
    w, h, a = ppm(p1)
    w2, h2, b = ppm(p2)
    if (w, h) != (w2, h2):
        return -1
    x0, y0, x1, y1 = int(box[0] * w), int(box[1] * h), int(box[2] * w), int(box[3] * h)
    A = np.frombuffer(a, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[y0:y1, x0:x1].astype(np.int32)
    B = np.frombuffer(b, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[y0:y1, x0:x1].astype(np.int32)
    return int((np.abs(A - B).sum(2) > 0).sum())


@sequence
def ati_texop_alpha(c):
    """RENDERER = ATI RAGE, the alpha flag (ATi MW2.DLL 0x1002dcb0, its 6th argument from the colour-type dispatcher
    0x100281f0): types 5-7 (argument 0) are drawn with C3D_ERS_TMAP_TEXOP (state 10) none - 0x100686b0 / 0x10068830 -
    their alpha-0 texels in their own colour, and so are the sky and ground fills (0x1002e690 / 0x1002e7a0 -> 0x1002bc60
    alpha 0); only types 8-11 (argument 1) set the alpha mask (state 10 = 3). The port had masked every alpha-0 texel:
    RUSTGROU (every texel alpha 0 in the ATi archive, as TEALGROU) left the RUST ground untextured, and the Wolf training
    mechs' SNOW parts (slot 0x138) showed what is behind them instead of SNOW's black texels. MW2_TEST_ATI_TEX=0: the
    port before"""
    gnd = (0.40, 0.70, 0.60, 0.80)   # the flat ground between the cockpit struts
    a = c.run('_rust', secs=1.5, throttle=0, twist=0, mission='RUSTSCN1', nostart=True, shots=[(1, 'v')], lookati=True)
    b = c.run('_rust0', secs=1.5, throttle=0, twist=0, mission='RUSTSCN1', nostart=True, shots=[(1, 'v')], lookati=True,
              env={'MW2_TEST_ATI_TEX': '0'})
    ha, hb = ati_hf(a.shots.get('v'), gnd), ati_hf(b.shots.get('v'), gnd)
    c(ha > 4.0 and 0 <= hb < 1.0, 'RUSTSCN1: the ground drawn textured (texture op none), not dropped by the mask',
      'ground high-frequency %.2f (masked: %.2f)' % (ha, hb))
    mech = (0.43, 0.33, 0.61, 0.65)   # the training mech ahead

    def black(path):
        if not (path and os.path.exists(path)):
            return -1
        import numpy as np
        w, h, d = ppm(path)
        A = np.frombuffer(d, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)
        A = A[int(mech[1] * h):int(mech[3] * h), int(mech[0] * w):int(mech[2] * w)]
        return int((A.sum(2) < 40).sum())
    a = c.run('_tnw1', secs=1.5, throttle=0, twist=0, mission='TNW1SCN1', nostart=True, shots=[(1, 'v')], lookati=True)
    b = c.run('_tnw10', secs=1.5, throttle=0, twist=0, mission='TNW1SCN1', nostart=True, shots=[(1, 'v')], lookati=True,
              env={'MW2_TEST_ATI_TEX': '0'})
    ka, kb = black(a.shots.get('v')), black(b.shots.get('v'))
    c(ka > kb + 100 and kb >= 0, 'TNW1SCN1: the SNOW parts\' alpha-0 texels drawn black', 'black pixels %d (masked: %d)' % (ka, kb))
    c.note('RUST ground hf %.2f / masked %.2f; TNW1 mech black px %d / masked %d' % (ha, hb, ka, kb))


@sequence
def ati_affine_types(c):
    """RENDERER = ATI RAGE, perspective correction by colour type (DISPLAY DETAIL high): types 7 / 8 go to 0x100686b0
    (C3D_ERS_TMAP_PERSP_COR, state 8, = 0: affine), types 6 / 10 to 0x10068830 (state 8 = 3) but with 0x1018a84c set
    around the call, so every vertex has q = 1 (0x1002de4c -> 0x1002def4): affine as well; types 5 / 9 / 11 perspective-
    correct. MAROSCN1's fire card (type 8, alpha mask) changes shape; nothing else in that view"""
    fire = (0.60, 0.31, 0.74, 0.60)
    a = c.run('_maro', secs=1.5, throttle=0, twist=0, mission='MAROSCN1', nostart=True, shots=[(1, 'v')], lookati=True)
    b = c.run('_maro0', secs=1.5, throttle=0, twist=0, mission='MAROSCN1', nostart=True, shots=[(1, 'v')], lookati=True,
              env={'MW2_TEST_ATI_TEX': '0'})
    n = ati_diff_px(a.shots.get('v'), b.shots.get('v'), fire)
    c(n > 1000, 'MAROSCN1: the fire card drawn affine', '%d pixels differ in the fire card\'s box' % n)
    c.note('fire card: %d pixels differ from the perspective-correct one' % n)


@sequence
def ati_detail_low_affine(c):
    """RENDERER = ATI RAGE with COMBAT VARIABLES DISPLAY DETAIL low (MW2SND.CFG +0x1c = 0): the mission start applies it
    (0x1000a180 -> 0x10066430 -> 0x10066570 -> 0x1002bc50: 0x1018a84c = 1), and every textured polygon gets q = 1 - all
    affine, the terrain's type 5 too. Against the same run with types 5 / 9 / 11 kept perspective-correct
    (MW2_TEST_ATI_TEX=1): the YELL hills differ"""
    snd = bytearray(open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb').read())
    snd[0x1c:0x20] = b'\0\0\0\0'
    f = {'MW2SND.CFG': bytes(snd)}
    below = (0.0, 0.45, 1.0, 1.0)
    a = c.run('_low', secs=1.5, throttle=0, twist=0, mission='YELLSCN1', nostart=True, shots=[(1, 'v')], lookati=True, files=f)
    b = c.run('_low1', secs=1.5, throttle=0, twist=0, mission='YELLSCN1', nostart=True, shots=[(1, 'v')], lookati=True, files=f,
              env={'MW2_TEST_ATI_TEX': '1'})
    n = ati_diff_px(a.shots.get('v'), b.shots.get('v'), below)
    c(n > 15000, 'DISPLAY DETAIL low: the type 5 terrain drawn affine', '%d pixels differ below the horizon' % n)
    c.note('detail low: %d pixels differ from types 5 / 9 / 11 perspective-correct' % n)


# ---------------------------------------------------------------- the 3D engines' texturing per colour type (other looks)

@sequence
def look3d_affine_types(c):
    """RENDERERs 3DFX, S3 VIRGE, MATROX MYSTIQUE and the enhanced look (the 3Dfx engine's rules) draw colour types 6 / 7 /
    8 / 10 affine, as ATI RAGE: 3Dfx 0x10026e80 -> 0x1002c880 with the 4th argument 0 (types 7, 8) or 0x1024e224 set
    around the call (6, 10) puts oow = 1.0 in every vertex; S3 0x1001da40 (0x1001dc70) and Matrox 0x1005104c (0x1005133e)
    the same. MAROSCN1's fire card (type 8) changes shape against every polygon perspective-correct (MW2_TEST_ATI_TEX=0);
    PowerVR (SGL, perspective-correct in hardware) does not change"""
    fire = (0.60, 0.31, 0.74, 0.60)
    for tag, kw in (('3dfx', {'look3dfx': True}), ('s3', {'look': 's3'}), ('mga', {'look': 'mga'}), ('enh', {}),
                    ('pvr', {'look': 'pvr'})):
        a = c.run('_' + tag, secs=1.5, throttle=0, twist=0, mission='MAROSCN1', nostart=True, shots=[(1, 'v')],
                  env={'MW2_TEST_SKY_STILL': '1'}, **kw)
        b = c.run('_' + tag + '0', secs=1.5, throttle=0, twist=0, mission='MAROSCN1', nostart=True, shots=[(1, 'v')],
                  env={'MW2_TEST_SKY_STILL': '1', 'MW2_TEST_ATI_TEX': '0'}, **kw)
        n = ati_diff_px(a.shots.get('v'), b.shots.get('v'), fire)
        if tag == 'pvr':
            c(n == 0, 'PowerVR: every polygon perspective-correct', '%d pixels differ' % n)
        else:
            c(n > 1000, tag + ': the fire card drawn affine', '%d pixels differ in the fire card\'s box' % n)
        c.note('%s: %d fire-card pixels differ from the perspective-correct one' % (tag, n))


@sequence
def look3d_detail_low_affine(c):
    """RENDERER 3DFX with DISPLAY DETAIL low: 0x10065390 -> 0x1002a8d0 sets 0x1024e224 = 1 (S3 0x1002d9a0 -> 0x100476b0:
    0x10061fc4; Matrox 0x1001715d: 0x100adecc), so 0x1002c880 gives every textured polygon oow = 1 - the type 5 terrain
    affine too. Against the same run with types 5 / 9 / 11 kept perspective-correct (MW2_TEST_ATI_TEX=1): the YELL hills
    differ"""
    snd = bytearray(open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb').read())
    snd[0x1c:0x20] = b'\0\0\0\0'
    f = {'MW2SND.CFG': bytes(snd)}
    below = (0.0, 0.45, 1.0, 1.0)
    a = c.run('_low', secs=1.5, throttle=0, twist=0, mission='YELLSCN1', nostart=True, shots=[(1, 'v')], look3dfx=True, files=f)
    b = c.run('_low1', secs=1.5, throttle=0, twist=0, mission='YELLSCN1', nostart=True, shots=[(1, 'v')], look3dfx=True,
              files=f, env={'MW2_TEST_ATI_TEX': '1'})
    n = ati_diff_px(a.shots.get('v'), b.shots.get('v'), below)
    c(n > 15000, 'DISPLAY DETAIL low: the type 5 terrain drawn affine', '%d pixels differ below the horizon' % n)
    c.note('3dfx detail low: %d pixels differ from types 5 / 9 / 11 perspective-correct' % n)


@sequence
def enhanced_ground_unmasked(c):
    """The enhanced look (ATi textures, the 3Dfx engine's rules): the sky and ground fills (3Dfx 0x1002d460 / 0x1002d590 ->
    0x1002d760 with alpha argument 0) and types 5-7 have no alpha test - only the alpha flag (types 8-11) sets a blend
    (0x10067240 / 0x100674c0). RUSTGROU and TEALGROU are all alpha 0 in the ATi archive: the port had drawn no RUST /
    TEAL ground in the enhanced look. MW2_TEST_ATI_TEX=0: the port before"""
    gnd = (0.40, 0.70, 0.60, 0.80)   # RUST: the flat ground between the cockpit struts
    a = c.run('_RUST', secs=1.5, throttle=0, twist=0, mission='RUSTSCN1', nostart=True, shots=[(1, 'v')])
    b = c.run('_RUST0', secs=1.5, throttle=0, twist=0, mission='RUSTSCN1', nostart=True, shots=[(1, 'v')],
              env={'MW2_TEST_ATI_TEX': '0'})
    ha, hb = ati_hf(a.shots.get('v'), gnd), ati_hf(b.shots.get('v'), gnd)
    c(ha > 2.0 and 0 <= hb < 1.0, 'RUSTSCN1: the ground drawn textured, not dropped by the alpha test',
      'ground high-frequency %.2f (masked: %.2f)' % (ha, hb))
    # TEAL (a dark texture): the ground left of the fire card is TEALGROU's teal, not the clear colour's grey
    left = (0.02, 0.52, 0.20, 0.70)
    a = c.run('_TEAL', secs=1.5, throttle=0, twist=0, mission='TEALSCN1', nostart=True, shots=[(1, 'v')])
    b = c.run('_TEAL0', secs=1.5, throttle=0, twist=0, mission='TEALSCN1', nostart=True, shots=[(1, 'v')],
              env={'MW2_TEST_ATI_TEX': '0'})
    n = ati_diff_px(a.shots.get('v'), b.shots.get('v'), left)
    tot = int(0.18 * 640) * int(0.18 * 400)
    teal = count_px(a.shots.get('v'), lambda R, G, B: (G > R + 8) & (B > R + 8), left)
    c(n > 0.8 * tot and teal > 0.6 * tot, 'TEALSCN1: the ground drawn textured (teal), not the grey behind it',
      '%d of %d pixels differ, %d teal' % (n, tot, teal))
    c.note('RUST ground hf %.2f / masked %.2f; TEAL ground %d / %d px differ, %d teal' % (ha, hb, n, tot, teal))


@sequence
def look3d_type8_unlit(c):
    """Colour type 8 (0x8000: the fire / smoke / jet cards) is unlit in every 3D engine: 0x10026e80 passes light 0xf with
    the perspective argument 0, and 0x1002c880 lights a polygon only when that argument is set or the light is 0..14
    (colour 255 otherwise); type 11 passes 0x80000000 (unlit). S3 0x1001dd34, ATi 0x1002dfa1, Matrox 0x10051417 alike;
    PowerVR's classifier 0x100619a0 gives 0x8000 / 0xb000 the unlit material. MAROSCN1's fire card drawn at full
    brightness: brighter than lit (MW2_TEST_LIT_8, the port before) in the enhanced and PowerVR looks"""
    fire = (0.60, 0.31, 0.74, 0.60)

    def lum(path):
        if not (path and os.path.exists(path)):
            return -1.0
        import numpy as np
        w, h, d = ppm(path)
        A = np.frombuffer(d, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.float64)
        A = A[int(fire[1] * h):int(fire[3] * h), int(fire[0] * w):int(fire[2] * w)]
        return float(A.sum(2).mean())
    for tag, kw in (('enh', {}), ('pvr', {'look': 'pvr'})):
        a = c.run('_' + tag, secs=1.5, throttle=0, twist=0, mission='MAROSCN1', nostart=True, shots=[(1, 'v')],
                  env={'MW2_TEST_SKY_STILL': '1'}, **kw)
        b = c.run('_' + tag + 'L', secs=1.5, throttle=0, twist=0, mission='MAROSCN1', nostart=True, shots=[(1, 'v')],
                  env={'MW2_TEST_SKY_STILL': '1', 'MW2_TEST_LIT_8': '1'}, **kw)
        la, lb = lum(a.shots.get('v')), lum(b.shots.get('v'))
        c(lb > 0 and la > lb + 5, tag + ': the fire card unlit (full brightness)', 'mean %.1f, lit %.1f' % (la, lb))
        c.note('%s fire card mean %.1f (lit: %.1f)' % (tag, la, lb))


@sequence
def look3dfx_alpha_reading(c):
    """RENDERERs 3DFX and S3 VIRGE read a texture by the drawing polygon's alpha flag: ARGB4444 for types 8-11 (3Dfx
    0x10067240: 0x10265710 = flag 2 -> 0x10066e70 -> 0x10066a30: Glide format 0xc, else 0xb; its mw2.mip cache, used only
    for alpha polygons (0x100669f0), holds the A9FIR fire frames as format 0xc, bits unchanged; S3 0x100107a0 ->
    0x10010170: S3DTK_TEXARGB4444 / 1555). TEALSCN1's fire card (type 8, 0x8f9x, A9FIR frames) had been read as RGB555:
    a blue square around the flames. No such blue left"""
    box = (100 / 640.0, 120 / 400.0, 300 / 640.0, 330 / 400.0)
    for tag, kw in (('3dfx', {'look3dfx': True}), ('s3', {'look': 's3'})):
        r = c.run('_' + tag, secs=1.5, throttle=0, twist=0, mission='TEALSCN1', nostart=True, shots=[(1, 'v')], **kw)
        n = count_px(r.shots.get('v'), lambda R, G, B: (B > 100) & (R < 40) & (G < 40), box)
        c(0 <= n < 200, tag + ': the fire card without its RGB555 blue square', '%d blue pixels (RGB555: ~15600)' % n)
        c.note('%s: %d blue pixels in the fire card\'s box' % (tag, n))

@sequence
def dos_hud_windows_sweep(c):
    """the DOS look's HUD in the engine's own windows at 640 x 480 and 1024 x 768 (agent DH, after dos_hud_instrument_windows):
    the selected weapon framed as its whole CPIT window (corners (x, y)-(x + w - 1, y + h - 1); 0x10006450), the text at the
    window's (0.07, 0.13) (DOS 0x96ac0); the damage outline centred in window 2 (0x1001b230 / DOS 0x2f190), drawn whole
    first, the damaged regions over it; the target viewer's frame in window 13, the name at window 14's corner, the range
    inset (0.01, 0.01) one font line down, formatted as Watcom's %2.2f (17 digits, half to even: Nav Epsilon 1075 m ->
    "1.08k", in green); the radar's VFX ellipse in colour 2, cone lines in colour 1, label at (0, 0.04), the out-of-range
    nav target as RTGTOFF ("+") on the rim; heat / dH/dT bars from windows 19 / 20 (0x1001c250 / DOS 0x30fc0); the
    throttle bar from window 17 with (0.119, 0.554) (frame, zero line, fill); the rear view box in window 2 with its label
    at top + 2; the message text at (0.01 W, (bar - font) / 2). DOSBox YELLSCN1 (-VG=VESA480.DLL for 640 x 480):
    docs/reference/dos_hud_yell_{640,1024}_{nav,target,throttle,rearview,message}.png"""
    from PIL import Image
    import numpy as np

    def cmp(tag, k, shot, ref, boxes, tol=None):
        path = shot
        if not c(path and os.path.exists(path), '%s %s picture' % (tag, ref)):
            return
        B = np.array(Image.open(os.path.join(REPO, 'docs', 'reference', 'dos_hud_yell_%s_%s.png' % (tag, ref))).convert('RGB')).astype(np.int32)
        w, h, px = ppm(path)
        A = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)
        for name, b in boxes.items():
            x0, y0, x1, y1 = (int(round(v * k)) for v in b)
            a, bb = A[y0:y1, x0:x1], B[y0:y1, x0:x1]
            hud = ((a.max(2) - a.min(2)) > 60) | ((bb.max(2) - bb.min(2)) > 60)
            bad = int(((a != bb).any(2) & hud).sum())
            lim = (tol or {}).get(name, 0)
            c(hud.sum() > 20 and bad <= lim, '%s %s: the %s as DOSBox' % (tag, ref, name), '%d of %d HUD pixels differ' % (bad, hud.sum()))

    for size, tag, k in (('640x480', '640', 0.625), ('1024x768', '1024', 1.0)):
        r = c.run('_' + tag, secs=12, throttle=0, nostart=True, mech='maddog/mdg00std', size=size, dos_look=True,
                  keys=[(8.5, 'n'), (10.5, 'e')], shots=[(10.0, 'nav'), (11.8, 'target')])
        common = {'weapon list': (680, 50, 1000, 160), 'damage outline': (826, 558, 993, 688), 'heat bars': (340, 680, 670, 725),
                  'throttle bar': (995, 535, 1024, 760), 'kph': (870, 715, 960, 745)}
        # the radar: the Wolf Dropship's 2 x 2 blip the port still shows at 10 s (it moves; the DOSBox capture's clock is
        # later) is allowed - the cone and the rest exact (dos_radar_integers)
        rad = {'radar': (10, 10, 275, 270)}
        cmp(tag, k, r.shots.get('nav'), 'nav', dict(common, **dict(rad, **{'target viewer, nav': (20, 550, 330, 740)})), {'radar': 4})
        cmp(tag, k, r.shots.get('target'), 'target', dict(common, **dict(rad, **{'target viewer text': (20, 692, 330, 740)})), {'radar': 4})
        r = c.run('_thr' + tag, secs=12, nostart=True, mech='maddog/mdg00std', size=size, dos_look=True, keys=[(9.0, '5')], shots=[(11.5, 'v')])
        cmp(tag, k, r.shots.get('v'), 'throttle', {'throttle bar at 5': (995, 535, 1024, 760)})
        r = c.run('_vp' + tag, secs=13, throttle=0, nostart=True, mech='maddog/mdg00std', size=size, dos_look=True, env={'MW2_VOICE_TEXT': '1'},
                  keys=[(8.5, 'l'), (9.5, 'l'), (10.5, 'F7')], shots=[(9.2, 'msg'), (12.0, 'vp')])
        cmp(tag, k, r.shots.get('vp'), 'rearview', {'rear view frame and label': (826, 558, 993, 600), 'frame bottom': (826, 680, 993, 688)})
        cmp(tag, k, r.shots.get('msg'), 'message', {'message text': (0, 12, 400, 34)})   # (both sizes: dos_message_bar_window)


@sequence
def dos_mfd_backgrounds(c):
    """DOSBox YELL, Mad Dog at rest: rear-view haze uses the main frame's width, and idle weapon view is opaque black."""
    from PIL import Image
    import numpy as np

    r = c.run(secs=15, throttle=0, nostart=True, mech='maddog/mdg00std', size='1024x768', dos_look=True,
              keys=[(7, 'f7'), (12, 'f9'), (13.5, 'f8')], hold=[(9, 10.6, 'up')],
              shots=[(8, 'rear'), (11.25, 'rear_pitched'), (12.5, 'weapon_idle'), (14.5, 'down')])
    ref_path = os.path.join(REPO, 'docs', 'reference', 'dos_hud_yell_1024_rearview.png')
    crop = (837, 563, 865, 600)   # sky to the left of the MFD label and above the terrain
    with Image.open(ref_path) as ref, Image.open(r.shots['rear']) as rear, Image.open(r.shots['weapon_idle']) as idle:
        ref_sky = np.array(ref.convert('RGB').crop(crop), dtype=np.int16)
        rear_sky = np.array(rear.convert('RGB').crop(crop), dtype=np.int16)
        rear_error = np.abs(rear_sky - ref_sky).mean()
        idle_peak = np.array(idle.convert('RGB').crop(crop)).max()
    sky = (837, 563, 865, 594)
    with Image.open(r.shots['rear']) as rear, Image.open(r.shots['rear_pitched']) as pitched:
        rear_level = np.array_equal(np.array(rear.crop(sky)), np.array(pitched.crop(sky)))
    with Image.open(r.shots['down']) as down:
        down_ground = (np.array(down.convert('RGB').crop(crop)) == (125, 109, 73)).all()
    c(rear_error < 4, 'rear-view haze matches the DOSBox sky ramp', 'mean RGB error %.2f' % rear_error)
    c(abs(r.at(11.25)['campitch']) > 10, 'the cockpit camera pitches while the rear view is open')
    c(rear_level, 'rear-view horizon stays level when the cockpit pitches')
    c(idle_peak == 0, 'idle weapon view is opaque black', 'maximum RGB channel %d' % idle_peak)
    c(down_ground, 'the DOS down view shows the ground directly below the mech')


@sequence
def dos_missile_camera_fin_spans(c):
    """The stock Timber Wolf's LRM fins use the original clipped spans in the F9 view."""
    from PIL import Image
    ticks = ' '.join(str(t) for t in range(168, 2361, 14))
    hold = [((start - 7) / 182, (start + 21) / 182, 'enter') for start in range(1204, 1653, 56)]
    hold.append((1921.5 / 182, 1953 / 182, 'space'))
    r = c.run(secs=12.85, dos_look=True, size='640x480', throttle=0, twist=0, hold=hold, keys=[(1757 / 182, 'f9')],
              shots=[(1981 / 182, 'missile')], env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    with Image.open(r.shots['missile']) as shot:
        sample = shot.convert('RGB').load()
        fin = tuple(tuple(x for x in range(520, 620) if max(sample[x, y]) - min(sample[x, y]) <= 8
                          and sample[x, y][0] < 65) for y in range(393, 418))
    native = ((561, 575), (559, 577), (558, 579), (556, 580), (554, 582), (552, 553, 584),
              (551, 586), (549, 587), (547, 589), (546, 591), (544, 593), (542, 594),
              (540, 541, 596), (539, 598), (537, 600), (535, 536, 601), (534, 603), (532, 605),
              (530, 607), (528, 529, 608), (527, 610), (525, 612), (523, 614), (522, 615), (520, 617))
    c(fin == native, 'clipped fin pixels match the original coordinates', str(fin))


def _gus_render(d, name, events, secs):
    """an XMIDI of [(delay ticks, bytes)] through xmiplay with the patches in d/MIDI -> mono samples at 44100"""
    import wave
    import numpy as np
    xp = os.path.join(d, name + '.xmi')
    open(xp, 'wb').write(_xmi(events))
    out = os.path.join(d, name + '.wav')
    subprocess.run([os.path.join(REPO, 'xmiplay'), xp, '-', d, out, str(secs)], capture_output=True, timeout=120)
    w = wave.open(out)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).astype(float).reshape(-1, 2)
    return a[:, 0] + a[:, 1]


def _gus_cycles(x):
    """(time, frequency) of each cycle from the rising zero crossings, interpolated"""
    import numpy as np
    z = np.nonzero((x[:-1] <= 0) & (x[1:] > 0))[0]
    t = (z + (-x[z]) / (x[z + 1] - x[z])) / 44100.0
    return t[1:], 1.0 / np.diff(t)


@sequence
def gus_driver_pitch_fc(c):
    """the GUS music's pitch as ULTRA.MDI programs the GF1 (src/gusmid.c): FC = ((f << 9 + root / 2) / root << 9 + r / 2)
    / r, r = (22050 << 9 + rate / 2) / rate (0x3c49, 0x2b47), integers - a 440 Hz sine at 5600 Hz with root 440 Hz:
    r = 2016, FC = 130 -> 439.90 Hz; the vibrato (depth 84) adds ((1290 x 130 >> 10) - 130) >> 1 = 16 FC units at
    the peak (146 / 130, not 2^(4/12) / 2), in whole FC steps held for a timer tick each (0x3812). Pitch bend (0x4c87 ->
    0x35e7): range 2 to start, FC x factor >> 10 re-written to the sounding note: +8191 -> 1148 / 1024 (493.3 Hz);
    data entry 12 with RPN 0 / 0 (their start values) -> 2047 / 1024 (879.6 Hz) from the next bend; RPN 101 = 127 then
    data entry is ignored; -8192 with 12 -> 2^20 / 2048 = 512 (220 Hz)"""
    import numpy as np
    d = os.path.join(OUT, c.name)
    os.makedirs(os.path.join(d, 'MIDI'), exist_ok=True)
    _gf1_patch(os.path.join(d, 'MIDI', 'vib.pat'), vib=(0, 50, 84), rate=5600, n=5600)
    _gf1_patch(os.path.join(d, 'MIDI', 'plain.pat'))
    with open(os.path.join(d, 'MIDI', 'ULTRAMID.INI'), 'w') as f:
        f.write('0, 0, 0, 0, 0, vib\n1, 1, 1, 1, 1, plain\n')
    f0 = 440 * (130 / 512 * 22050) / 5600
    x = _gus_render(d, 'vib', [(0, b'\xc0\x00'), (0, b'\x90\x45\x7f' + _vlq(600))], 4)
    tm, fr = _gus_cycles(x)
    sel = (tm > 0.5) & (tm < 3.5)
    r = fr[sel] / f0 * 130
    near = np.abs(r - np.round(r)) < 0.2
    hi, lo = np.percentile(fr[sel], 99) / f0, np.percentile(fr[sel], 1) / f0   # (a stray cycle's interpolation left out)
    c(abs(hi - 146 / 130) < 0.003, 'vibrato peak FC 130 + 16 (x 1.1231; the exact 2^(4/12) / 2 would be x 1.1300)', '%.4f' % hi)
    c(abs(lo - 114 / 130) < 0.003, 'vibrato trough FC 130 - 16', '%.4f' % lo)
    c(near.mean() > 0.75, 'the pitch in whole FC units (130 + n) - the GF1 register steps', '%.0f %% of the cycles' % (100 * near.mean()))
    # bend: re-written to the sounding note; the range set by data entry with RPN 0 / 0
    big = b'\xe0\x7f\x7f'
    ev = [(0, b'\xc0\x01'), (0, b'\x90\x45\x7f' + _vlq(700)),
          (60, big),                                   # 0.5 s: +2 semitones -> 1148
          (60, b'\xb0\x06\x0c'),                       # 1.0 s: range 12 (not applied until the next bend)
          (60, big),                                   # 1.5 s: -> 2047
          (60, b'\xb0\x65\x7f'), (0, b'\xb0\x06\x02'),   # 2.0 s: RPN null, data entry ignored
          (60, big),                                   # 2.5 s: still 2047
          (60, b'\xe0\x00\x00')]                       # 3.0 s: -12 -> 512
    x = _gus_render(d, 'bend', ev, 4)
    tm, fr = _gus_cycles(x)
    at = lambda a, b: np.median(fr[(tm > a) & (tm < b)])
    want = [(0.1, 0.45, 440.0), (0.6, 0.95, 440 * 1148 / 1024), (1.1, 1.45, 440 * 1148 / 1024), (1.6, 1.95, 440 * 2047 / 1024),
            (2.6, 2.95, 440 * 2047 / 1024), (3.1, 3.45, 220.0)]
    got = [at(a, b) for a, b, _ in want]
    c(all(abs(g / w - 1) < 0.002 for g, (_, _, w) in zip(got, want)),
      'bend: 440, +2 (1148 / 1024), range 12 from the next bend (2047 / 1024), RPN null ignored, -12 (512)',
      ' '.join('%.1f' % g for g in got))


@sequence
def gus_driver_ramp_playout(c):
    """ULTRA.MDI's volume ramps (src/gusmid.c): a volume change (CC7, 0x3260) on a note held at its sustain point ramps
    from the current level to the new one at rate 0x43 (3/8 of a 12-bit step a GF1 frame: level 233 -> 195 takes
    38 x 16 / 0.375 / 22050 = 74 ms) instead of jumping; during the attack the new level is put at the same fraction of
    the stage's new start..target (no jump at the change); after the envelope's last stage the level stays and the
    sample's loop is switched off (0x4804): it plays on to its end - a drum patch (envelope, no sustain, levels 246) sounds
    its whole sample, a looped 1 s sample plays once more to its end and stops"""
    import numpy as np
    d = os.path.join(OUT, c.name)
    os.makedirs(os.path.join(d, 'MIDI'), exist_ok=True)
    _gf1_patch(os.path.join(d, 'MIDI', 'hold.pat'), sustain=240)
    _gf1_patch(os.path.join(d, 'MIDI', 'att.pat'), sustain=240, rates=[0x41, 63, 63, 63, 63, 63])   # 1/8 a frame: 1.32 s
    _gf1_patch(os.path.join(d, 'MIDI', 'drum.pat'), offs=[246] * 6, modes=0x41, n=22050)   # 0.5 s, no loop / sustain
    _gf1_patch(os.path.join(d, 'MIDI', 'loop.pat'), offs=[246] * 6, modes=0x45)            # 1 s looped, no sustain
    with open(os.path.join(d, 'MIDI', 'ULTRAMID.INI'), 'w') as f:
        f.write('0, 0, 0, 0, 0, hold\n1, 1, 1, 1, 1, att\n2, 2, 2, 2, 2, drum\n3, 3, 3, 3, 3, loop\n')
    gf1 = lambda v: (256 + (int(v) & 255)) * 2.0 ** (int(v) >> 8)
    v11 = lambda cv: 191 * 255 * {100: 248, 30: 208}[cv] // 48705
    L0, L1 = 240 * v11(100) // 255, 240 * v11(30) // 255
    pk = lambda x, t, w=0.003: np.abs(x[int(t * 44100):int((t + w) * 44100)]).max()
    x = _gus_render(d, 'hold', [(0, b'\xc0\x00'), (0, b'\x90\x45\x7f' + _vlq(400)), (120, b'\xb0\x07\x1e')], 2)
    a0 = pk(x, 0.9)
    dur = (L0 - L1) * 16 / 0.375 / 22050
    mid = pk(x, 1.0 + dur / 2 - 0.0015) / a0
    end = pk(x, 1.0 + dur + 0.05) / a0
    want_mid = gf1(L0 * 16 - 0.375 * 22050 * dur / 2) / gf1(L0 * 16)
    c((L0, L1) == (233, 195), 'levels 233 -> 195 (volume 100 -> 30 through the curve)', '%d %d' % (L0, L1))
    c(abs(mid / want_mid - 1) < 0.15, 'half way through the 0x43 ramp (%.0f ms)' % (dur * 500), '%.3f want %.3f' % (mid, want_mid))
    c(abs(end / (gf1(L1 * 16) / gf1(L0 * 16)) - 1) < 0.1, 'then at the new level', '%.3f' % end)
    # at 1 s the attack is at 2836 (80 + 22050 / 8): 2836 / 3728 -> 779 / 1024 of 5..195 = 150 (8-bit), from 177 down at
    # 0x43 (53 ms), then on up at the stage's rate to 195
    x = _gus_render(d, 'att', [(0, b'\xc0\x01'), (0, b'\x90\x45\x7f' + _vlq(400)), (120, b'\xb0\x07\x1e')], 2)
    before, after, low = pk(x, 1.0 - 0.004), pk(x, 1.0 + 0.001), pk(x, 1.0 + 0.052)
    c(abs(after / before - 1) < 0.15, 'a volume change in the attack: no jump', '%.3f (rescaled at once: 0.30)' % (after / before))
    c(abs(low / before / (gf1(150 * 16) / gf1(2836)) - 1) < 0.15, 'down to 150 at 0x43', '%.3f want %.3f' % (low / before, gf1(150 * 16) / gf1(2836)))
    c(abs(pk(x, 1.6) / before / (gf1(195 * 16) / gf1(2836)) - 1) < 0.1, 'then on to the stage\'s new level 195', '%.3f' % (pk(x, 1.6) / before))
    for name, prog, secs, want in (('drum', 2, 2, 0.5), ('loop', 3, 3, 1.0)):
        x = _gus_render(d, name, [(0, bytes([0xc0, prog])), (0, b'\x90\x45\x7f' + _vlq(240))], secs)
        nz = np.nonzero(np.abs(x) > 50)[0]
        last = nz.max() / 44100 if len(nz) else 0
        c(abs(last - want) < 0.02, '%s: the sample played to its end after the envelope (%.1f s)' % (name, want), '%.3f s' % last)


@sequence
def look3d_texcache_first_poly(c):
    """RENDERERs 3DFX and S3 VIRGE keep one reading per texture: the texture cache is keyed by the texture's data (3Dfx
    0x10066e70: entry +8 = the texel pointer; S3 0x1000fff0) and the reading is made by the first polygon that draws it
    (the alpha flag: ARGB4444, else ARGB1555 - 0x10066a30 / 0x10010170); a frame's polygons are drawn farthest first (key
    the deepest corner, 0x1002b9b0; quicksort 0x10029ff0). The Wolf training's scrub patches (TNW1SCR1 0xbc38: slot 0x138
    V1_PLAIN with the alpha flag) reach 134 m in the first frame, the training mech stands at 45 m: V1_PLAIN is ARGB4444
    for the whole mission, the mechs' plain parts orange-brown (the dark grey RGB555 read as 4-bit fields) - the original's
    look. The Jade Falcon training (no alpha polygon on 0x138) keeps ARGB1555. Before: each polygon its own flag's reading
    (docs/reference/look3d_texcache_tnw1_{3dfx,s3}_{before,after}.png)"""
    box = (300 / 640.0, 180 / 400.0, 352 / 640.0, 250 / 400.0)
    orange = lambda R, G, B: (R > G + 25) & (G > B) & (R > 80)
    for tag, kw in (('3dfx', {'look3dfx': True}), ('s3', {'look': 's3'})):
        n = {}
        for sub, env in (('', {}), ('_own', {'MW2_TEST_NO_TEXCACHE': '1'})):
            env['MW2_TEST_SKY_STILL'] = '1'
            r = c.run('_' + tag + sub, secs=2, nostart=True, mission='TNW1SCN1', env=env, shots=[(1.8, 'v')], **kw)
            n[sub] = count_px(r.shots.get('v'), orange, box)
            if not sub:
                c('TEXCACHE slot=0x138 cel=1352 fmt=4444' in r.out, tag + ': V1_PLAIN held as ARGB4444 (a scrub patch drawn first)')
        c(n[''] > 150, tag + ': the training mech\'s plain parts in the ARGB4444 reading', '%d orange-brown pixels' % n[''])
        c(0 <= n['_own'] < 30, tag + ': (each polygon its own reading: dark)', '%d orange-brown pixels' % n['_own'])
        c.note('%s: %d orange-brown pixels on the training mech (each polygon its own reading: %d)' % (tag, n[''], n['_own']))
    r = c.run('_tnj', secs=2, nostart=True, mission='TNJ1SCN1', look3dfx=True)
    c('TEXCACHE slot=0x138 cel=1352 fmt=1555' in r.out, 'TNJ1: V1_PLAIN as ARGB1555 (no alpha polygon draws it)')

@sequence
def look3d_texcache_tie_s3_reload(c):
    """The overlapping training flags share a CEL and a depth key.
    Their draw order decides how the texture is read. A palette reload resets
    S3's choice, while 3Dfx retains it until the next mission."""
    from PIL import Image, ImageChops
    for name, x, fmt in (('opaque', -2991, '1555'), ('alpha', -2791, '4444')):
        pics = []
        for sub, env in (('', {}), ('_own', {'MW2_TEST_NO_TEXCACHE': '1'})):
            env.update({'MW2_TEST_SKY_STILL': '1', 'MW2_START': f'{x},-28000',
                        'MW2_START_HEADING': '0', 'MW2_TEST_NO_ALPHA_BLEND': '1'})
            r = c.run('_flag_' + name + sub, secs=1, nostart=True, mission='TNJ1SCN1',
                      look3dfx=True, env=env, shots=[(0.8, 'v')])
            pics.append(r.shots.get('v'))
            if not sub:
                c(f'TEXCACHE slot=0x122 cel=1354 fmt={fmt}' in r.out, f'{name} first: ARGB{fmt}')
        if c(all(p and os.path.exists(p) for p in pics), f'{name} flag pictures'):
            bb = ImageChops.difference(*(Image.open(p).convert('RGB') for p in pics)).getbbox()
            c((bb is None) == (name == 'opaque'), f'{name}: shared texture changes the flag only for ARGB4444',
              f'changed bounds {bb}')
    for tag, kw, want in (('s3', {'look': 's3'}, 2), ('3dfx', {'look3dfx': True}, 1)):
        r = c.run('_amp_' + tag, secs=4, nostart=True, mission='TNW1SCN1', keys=[(1.0, 'l')], **kw)
        k = sum(1 for l in r.out.splitlines() if l.startswith('TEXCACHE slot=0x138'))
        c('PALSLOT' in r.out and k == want, '%s: V1_PLAIN decided %d time(s) around the light amplification reload' % (tag, want), '%d' % k)


@sequence
def controls_player_wasd_maps(c):
    """first public bug report (2026-10-23): "controls keep getting reset ... trying to set up a nice WASD keyboard and
    mouse setup ... some keys are reserved". The sim reads GAMEKEY.MAP / INPUT.MAP as every game file (install folder,
    then the disc's MECH2 folder, ANY case of the name - the port had opened only exact upper-case names in the install
    folder, so lower-case copies, and the disc copy the documented layout keeps them in, were ignored and the built-in
    bindings used every time). A WASD set in lower-case files: GAMEKEY.MAP moves TOGGLE_AUTOPILOT (a), SHUTDOWN_MECH (s)
    and ENHANCED_VISION (w) off (MW2.EXE 0x484e0: one command per key, only what the file says); INPUT.MAP drives with
    W/S (throttle) and A/D (legs); the port's development keys (G free camera, [ ] fog) are off in missions"""
    gk = (b'\xef\xbb\xbf# WASD\r\nMAIN_MENU\tEsc\r\nTOGGLE_AUTOPILOT p\r\nSHUTDOWN_MECH ctrl+d\r\nSTARTUP_MECH CTRL+s\r\n'
          b'ENHANCED_VISION v\r\nINFRARED l\r\nEXIT_SIM Ctrl+Q\r\n')
    im = (b'throttle_plus {\r\n\t+ keyboard\tW\r\n}\r\nthrottle_minus {\r\n\t+ keyboard\tS\r\n}\r\n'
          b'legs_pan_minus {\r\n\t+ keyboard\tA\r\n}\r\nlegs_pan_plus {\r\n\t+ keyboard\tD\r\n}\r\n'
          b'weapon_fire {\r\n\t+ keyboard\tSpace\r\n}\r\n')
    r = c.run(secs=17, files={'GAMEKEY.MAP': None, 'INPUT.MAP': None, 'gamekey.map': gk, 'input.map': im},
              keys=[(9.5, 'a'), (9.7, 's'), (9.9, 'w'), (10.1, 'g'), (10.3, ']'), (10.5, ']'), (15.0, 'p')],
              hold=[(UP + 1.5, UP + 4.5, 'w'), (UP + 5, UP + 6, 'd')])
    if not c(len(r.states) > 0, 'the mission ran'):
        return
    c(re.search(r'controls: GAMEKEY.MAP \S*/gamekey\.map, INPUT.MAP \S*/input\.map', r.out) is not None,
      'the lower-case gamekey.map / input.map are the ones read', (re.findall(r'controls: .*', r.out) or ['-'])[0])
    s1 = r.at(11.0)
    c(s1['autopilot'] == 0 and s1['shut'] == 0 and s1['vision'] == 0, 'a / s / w do nothing once moved off in GAMEKEY.MAP',
      'autopilot %d shut %d vision %d' % (s1['autopilot'], s1['shut'], s1['vision']))
    c(s1['pilot'] == 1 and s1['fog'] == r.at(9.4)['fog'], 'g and ] are not port debug keys in a mission',
      'pilot %d fog %s -> %s' % (s1['pilot'], r.at(9.4)['fog'], s1['fog']))
    c(r.at(UP + 4.4)['throttle'] > 0.3, 'held W raises the throttle (INPUT.MAP throttle_plus)', 'throttle %.2f' % r.at(UP + 4.4)['throttle'])
    h0, h1 = r.at(UP + 5)['heading'], r.at(UP + 6.2)['heading']
    c(abs(h1 - h0) > 5, 'held D turns the legs (INPUT.MAP legs_pan_plus)', 'heading %.1f -> %.1f' % (h0, h1))
    c(r.at(15.5)['autopilot'] == 1, 'p is TOGGLE_AUTOPILOT now', 'autopilot %d' % r.at(15.5)['autopilot'])


@sequence
def cockpit_controls_current_config(c):
    """Cockpit Controls keeps the current configuration as the original (MW2SHELL FUN_00021020): GIDDI\\CONFIG00.CPC is
    loaded on entry ("Current Config:" its name, the devices it uses selected - the disc's "Joystick w/Mouse": joystick,
    keyboard, mouse), ACCEPT with the selection unchanged writes nothing (0x1f7e0) - a hand-edited input.map survives;
    a changed selection writes the defaults and saves CONFIG00 in the install folder; Save Custom 2 renames "Default
    Config" to "Custom Config #2" (FUN_00020b00) and ACCEPT CONFIG AND EXIT keeps it as the current one; the next visit
    shows it. INPUT.MAP is written under the spelling already there (input.map), never beside it"""
    shell = os.path.join(REPO, 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    os.makedirs(os.path.join(OUT, c.name), exist_ok=True)
    gd = install_dir(c.name, 'timbrwlf/tbr00std')
    for name in ('INPUT.MAP', 'GIDDI'):
        path = os.path.join(gd, name)
        if os.path.lexists(path):
            os.unlink(path)
    mine = b'# mine\nthrottle_plus {\n\t+ keyboard\tW\n}\n'
    with open(os.path.join(gd, 'input.map'), 'wb') as f:
        f.write(mine)
    os.chmod(os.path.join(gd, 'input.map'), 0o444)
    cfg = os.path.join(OUT, c.name, 'mw2port.cfg')

    def visit(clicks):
        e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
        e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SHELL_MENU': '2',
                  'MW2_MENU_COCKPIT': '1', 'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'cc.ppm'), 'MW2_CC_CLICKS': clicks})
        p = subprocess.run([shell], env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
        out = p.stdout.decode('latin-1')
        with open(os.path.join(OUT, c.name, 'log.txt'), 'a') as f:
            f.write('--- %s\n%s' % (clicks, out))
        return [l for l in out.splitlines() if l.startswith('cc: ')]

    def names():
        return sorted(os.listdir(gd))

    v = visit('10,300')   # ACCEPT, nothing changed
    c(v and v[0] == 'cc: current "Joystick w/Mouse" devices joystick keyboard mouse', 'CONFIG00.CPC is the current configuration', str(v[:1]))
    c(open(os.path.join(gd, 'input.map'), 'rb').read() == mine and 'INPUT.MAP' not in names() and 'GIDDI' not in names(),
      'ACCEPT with the devices unchanged writes nothing', str(names()))
    v = visit('10,190;10,300')   # mouse off, ACCEPT
    c('cc: accepted "Default Config"' in v, 'a changed selection is accepted with its defaults', str(v))
    im = open(os.path.join(gd, 'input.map'), 'rb').read()
    c(im.startswith(b'# mw2shell CockPit Config generated map file') and b'joystick' in im and b'mouse' not in im and 'INPUT.MAP' not in names(),
      'INPUT.MAP rewritten under its own name (input.map), the read-only one moved to INPUT.BAK', str(names()))
    c(os.path.exists(os.path.join(gd, 'GIDDI', 'CONFIG00.CPC')), 'CONFIG00.CPC saved in the install folder')
    v = visit('10,322;10,396;10,443')   # CUSTOM CONFIGURATION, Save Custom 2, ACCEPT CONFIG AND EXIT
    c(v and v[0] == 'cc: current "Default Config" devices joystick keyboard', 'the next visit shows the accepted one', str(v[:1]))
    c('cc: accepted "Custom Config #2"' in v and os.path.exists(os.path.join(gd, 'GIDDI', 'CONFIG02.CPC')),
      'Save Custom 2 names it Custom Config #2 and writes CONFIG02.CPC', str(v))
    v = visit('10,440')   # ABORT
    c(v and v[0] == 'cc: current "Custom Config #2" devices joystick keyboard', 'kept as the current configuration', str(v[:1]))



def _dos_ref(name):
    from PIL import Image
    import numpy as np
    return np.array(Image.open(os.path.join(REPO, 'docs', 'reference', name)).convert('RGB')).astype(np.int32)


def _ppm_arr(path):
    import numpy as np
    w, h, px = ppm(path)
    return np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3).astype(np.int32)


def _hud_diff(a, b, box):
    x0, y0, x1, y1 = box
    A, B = a[y0:y1, x0:x1], b[y0:y1, x0:x1]
    hud = ((A.max(2) - A.min(2)) > 60) | ((B.max(2) - B.min(2)) > 60)
    return int(((A != B).any(2) & hud).sum()), int(hud.sum())


@sequence
def dos_hud_marker_projection(c):
    """the DOS look's nav marker and target bracket through MW2.EXE's integer projection (agent HD; dispatcher 0x29470):
    the point through 0x3f320 - d = round(point) - round(eye), rows x mantissas >> 27 rounded, ((c << s) / z + 2) >> 2,
    y = (y1 - y0) - (q + centre): one row above the 3D vertices' - the nav's own NAVP point (0x4f518 -> 0x35e20, not the
    ground), a mech's corners TGTGP1-4 at (x -+ q, y -+ q), q = ((zoom x half width) x radius >> 8) / z >> 6 (0x298c0),
    out of view TGTOFF at 0x14020 / 0x14240's edge point. DOSBox YELLSCN1 n / e (docs/reference/dos_hud_yell_{640,1024}_
    {nav,target}.png): the nav marker at the right edge and the Firemoth's bracket to the pixel at both sizes (before:
    the nav 1 px high - 2 with the integers but the ground's height - and the bracket 22 px wide for 21)"""
    for size, tag, nav_box, tgt_box in (('640x480', '640', (590, 200, 640, 280), (590, 200, 640, 280)),
                                         ('1024x768', '1024', (940, 320, 1024, 450), (940, 320, 1024, 450))):
        r = c.run('_' + tag, secs=12, throttle=0, nostart=True, mech='maddog/mdg00std', size=size, dos_look=True,
                  keys=[(8.5, 'n'), (10.5, 'e')], shots=[(10.0, 'nav'), (11.8, 'target')])
        for shot, box in (('nav', nav_box), ('target', tgt_box)):
            path = r.shots.get(shot)
            if not c(path and os.path.exists(path), '%s %s picture' % (tag, shot)):
                continue
            bad, n = _hud_diff(_ppm_arr(path), _dos_ref('dos_hud_yell_%s_%s.png' % (tag, shot)), box)
            c(n > 100 and bad == 0, '%s: the %s marker as DOSBox' % (tag, 'nav' if shot == 'nav' else 'target bracket'),
              '%d of %d HUD pixels differ' % (bad, n))
        c(r.at(10.0).get('bracket') == 3 and r.at(11.8).get('bracket') == 1, tag + ': the nav marker, then the mech bracket, in view',
          '%s / %s' % (r.at(10.0).get('bracket'), r.at(11.8).get('bracket')))


@sequence
def dos_radar_integers(c):
    """the DOS look's radar in MW2.EXE's integers (agent HD): the blips through the radar's own view (0x11950 -> 0x12c20,
    0x13130) - straight down from the player's EYE object (unit +0x44), yaw the legs' heading, rows from the sine table x
    0x2000 / (aspect >> 3), x = ((R0.d >> 27) << 3) / (range / W) + 2 >> 2 from W >> 1, y = (H - 1) - (... + H >> 1); in
    range by 0x14530; the cone ends by 0x14670 -> 0x147c0 (the arctangent table 0x3a9e5, built by 0x3aa92). DOSBox
    YELLSCN1, x three times ("R: 2.0km"; docs/reference/dos_hud_yell_{640,1024}_radar2k.png): the three navs and the
    enemies to the pixel at both sizes (the port's float rule: Nav Alpha 2 px low at 640 x 480, the blips 1 px off; the
    scale 122 px a km, DOS W / range); the 1 km radar at rest with its cone exact (the 640 x 480 cone end - "1 px off" -
    is the circle drawn over the line's end, as DOS). Allowed: the Wolf Dropship's blip (it moves; the DOSBox clock)."""
    for size, tag, k, drop in (('640x480', '640', 175, (78, 112, 100, 140)), ('1024x768', '1024', 280, (125, 185, 155, 215))):
        r = c.run('_' + tag, secs=11.7, throttle=0, nostart=True, mech='maddog/mdg00std', size=size, dos_look=True,
                  keys=[(9.0, 'x'), (9.5, 'x'), (10.0, 'x')], shots=[(11.5, 'r')])
        path = r.shots.get('r')
        if not c(path and os.path.exists(path), tag + ' picture'):
            continue
        A, B = _ppm_arr(path), _dos_ref('dos_hud_yell_%s_radar2k.png' % tag)
        x0, y0, x1, y1 = drop
        A[y0:y1, x0:x1] = B[y0:y1, x0:x1]   # (the dropship)
        bad, n = _hud_diff(A, B, (0, int(k * 0.17), k, k))
        c(n > 400 and bad == 0, tag + ' "R: 2.0km": every nav / enemy blip, ring and cone pixel as DOSBox', '%d of %d differ' % (bad, n))
    for tag, size in (('640', '640x480'), ('1024', '1024x768')):
        r = c.run('_rest' + tag, secs=11.9, throttle=0, nostart=True, mech='maddog/mdg00std', size=size, dos_look=True,
                  keys=[(10.5, 'e')], shots=[(11.8, 'target')])
        path = r.shots.get('target')
        if c(path and os.path.exists(path), tag + ' rest picture'):
            k = 175 if tag == '640' else 280
            bad, n = _hud_diff(_ppm_arr(path), _dos_ref('dos_hud_yell_%s_target.png' % tag), (0, 0, k, k))
            c(n > 600 and bad == 0, tag + ' 1 km radar at rest (cone, ring, the out-of-range target on the rim) as DOSBox',
              '%d of %d differ' % (bad, n))


@sequence
def dos_scripted_nav_visit_waits_for_startup(c):
    """Cold Crescent marks its starting waypoint when the DOS startup finishes."""
    run = c.run(secs=8.8, throttle=0, mission='CYANSCN1', mech='maddog/mdg00std',
                dos_look=True, dump='/0.1')
    before, after = run.at(4.3), run.at(8.4)
    start_nav = 1 << 11
    c(before['pow'] == 1 and not (before['navseen'] & start_nav),
      'the starting waypoint remains unvisited during startup', str((before['pow'], before['navseen'])))
    c(after['pow'] == 2 and after['navseen'] & start_nav,
      'the scripted route marks the waypoint once startup finishes', str((after['pow'], after['navseen'])))


@sequence
def dos_radar_dropship(c):
    """the Wolf Dropship early in YELLSCN1 (agent HD): DOSBox 1024 x 768 / 640 x 480 shows it on the radar from the first
    HUD frame - a friendly thing blip (RGPF) just behind the player, then moving out across the ring and gone - and the
    port the same, on the same track (DOSBox (138, 127) .. (150, 219) .. (137, 256) at 1024 x 768; the start point 1-2 px
    from the port's - the dropship's own start position, not the radar)"""
    r = c.run(secs=13, throttle=0, nostart=True, mech=None, dos_look=True, env={'MW2_RADAR_LOG': '1'})
    th = {int(float(t)): int(n) for t, n in re.findall(r'^RADAR t=([\d.]+) units \d+ things (\d+)', r.out, re.M)}
    c(all(th.get(t, 0) >= 1 for t in (1, 3, 5, 7, 9)), 'the dropship on the radar through the first 10 s', str(th))
    c(th.get(12, 1) == 0, 'gone once it is past the ring (DOSBox: after (137, 256))', str(th))
    # its waiting blip (agent HB): a thing's radar point is its object's world bounding centre (0x100257a0 / DOS 0x367f0:
    # object +0x34, the vertex box's middle placed), not the model's origin - DOSBox 2 x 2 blip from (87, 79) at 640 x 480,
    # (138, 127) at 1024 x 768 (DOSBox frame series); the port's origin had put it one pixel high: (87, 78) / (137, 126)
    for size, want in (('640x480', (87, 79)), ('1024x768', (138, 127))):
        w = c.run('_' + size, secs=3.2, throttle=0, nostart=True, mech=None, size=size, dos_look=True, env={'MW2_RADAR_LOG': '1'})
        pts = [(int(n), int(x), int(y)) for n, x, y in re.findall(r'^RADARTHING now=(\d+) (\d+) (\d+)', w.out, re.M)]
        at = [(x, y) for n, x, y in pts if 2900 <= n <= 3100]
        c(bool(at) and all(p == want for p in at), size + ': the waiting blip where DOSBox has it %s' % (want,), str(at[:3]))


@sequence
def dos_message_bar_window(c):
    """the DOS look's message line in its window (agent HD; MW2.EXE 0x10f00): the screen window scaled about its centre
    to the bar's VFX bounds ((w - 1) << 16 | (h - 1): MSGBAR6 0x27f001d, MSGBARK 0x3ff0030) by 0x13860 -> 0x137a0, moved
    to the top, the bar drawn at its corner and clipped to it, the text (y1 - y0 + 1 - font) / 2 down: 640 x 480 rows
    0-28 and columns 0-637 of the bar, text at y 7; 1024 x 768 rows 0-48, columns 0-1022 (DOSBox YELLSCN1 l,
    docs/reference/dos_hud_yell_{640,1024}_message.png; the port had drawn all 30 rows, the text 1 px low)"""
    for size, tag, rows, cols in (('640x480', '640', 29, 638), ('1024x768', '1024', 49, 1023)):
        r = c.run('_' + tag, secs=10, throttle=0, nostart=True, mech=None, size=size, dos_look=True,
                  env={'MW2_VOICE_TEXT': '1'}, keys=[(8.5, 'l')], shots=[(9.2, 'msg')])
        path = r.shots.get('msg')
        if not c(path and os.path.exists(path), tag + ' picture'):
            continue
        A, B = _ppm_arr(path), _dos_ref('dos_hud_yell_%s_message.png' % tag)
        same = (A[:rows, :cols] == B[:rows, :cols]).all(2)
        c(same.all(), tag + ': the bar and its text as DOSBox', '%d of %d pixels differ' % ((~same).sum(), same.size))
        grey = lambda p: abs(int(p[0]) - int(p[1])) < 3 and abs(int(p[1]) - int(p[2])) < 3 and p[0] > 40
        c(not grey(A[rows, 300]) and not grey(A[10, A.shape[1] - 1]), tag + ': nothing of the bar below row %d or right of column %d' % (rows - 1, cols - 1),
          '%s %s' % (A[rows, 300], A[10, A.shape[1] - 1]))
    # the 3D looks keep the stretched bar (30 rows at 640 x 480)
    r = c.run('_3dfx', secs=1.2, throttle=0, nostart=True, mech=None, size='640x480', look3dfx=True,
              env={'MW2_TEST_MSG': 'x'}, shots=[(1.0, 'm')])
    path = r.shots.get('m')
    if c(path and os.path.exists(path), '3Dfx picture'):
        A = _ppm_arr(path)
        c(abs(int(A[29, 300, 0]) - int(A[29, 300, 2])) < 3 and A[29, 300, 0] > 20, '3Dfx look: the bar still 30 rows', str(A[29, 300]))


@sequence
def dos_dhdt_integers(c):
    """the DOS look's dH/dT input (agent HD; MW2.EXE 0x311f0): x = (controller +0x94 - +0x9c x frame ticks) >> 6 - the
    frame's heat gain less its dissipation in 16.16, floored, not held at 0 - smoothed s += (x - s) >> 4 (0x49cf0, shift 4
    at 0x96878); the 3D editions truncate the net change to whole units first (0x1001c4a0). A cool mech at rest: DOS s
    settles at about -(dissipation x ticks x 1024) (the bar blue, and slower to rise), the 3Dfx look 0; firing: both up"""
    d = c.run('_dos', secs=8, throttle=0, nostart=True, mech='maddog/mdg00std', dos_look=True)
    e = c.run('_3dfx', secs=8, throttle=0, nostart=True, mech='maddog/mdg00std', look3dfx=True)
    sd, se = d.at(7.5).get('dhdt'), e.at(7.5).get('dhdt')
    c(isinstance(sd, int) and -400 < sd < -20, 'DOS look at rest: s below 0 (the dissipation, unfloored)', str(sd))
    c(se == 0, '3Dfx look at rest: s 0 (whole units)', str(se))
    f = c.run('_fire', secs=3, throttle=0, fire=1, nostart=True, mech='maddog/mdg00std', dos_look=True)
    c(f.at(1.0).get('dhdt', 0) > 0x300, 'DOS look firing everything: past full scale', str(f.at(1.0).get('dhdt')))
@sequence
def look3dfx_alpha_blend(c):
    """RENDERER 3DFX blends its alpha polygons instead of alpha-testing them (3Dfx MW2.DLL 0x10067240, flag 2: colour
    types 8-11 and the bank-0 billboards): grAlphaBlendFunction(SRC_ALPHA, ONE_MINUS_SRC_ALPHA), the alpha test left at
    Glide's ALWAYS; on an ARGB4444 cache entry (0x10066e70 +0x434 = 1) grAlphaCombine(SCALE_OTHER, TEXTURE_ALPHA, CONSTANT,
    TEXTURE) - the texel's alpha squared; on an ARGB1555 one guAlphaSource(ITERATED) with every vertex alpha 230.4 - the
    whole polygon 90 % opaque. No depth buffer (no grDepthBufferMode): farthest first, so the port draws them after
    everything else, sorted by the deepest corner, depth writes off. TEALSCN1's fire card (A9FIR, a mw2.mip CEL: 4444)
    fades at its edges, nothing outside it changes; TNJ1's flag S_BFLAGB (type 9, slot 0x122 held as ARGB1555 -
    look3d_texcache_tie_s3_reload) is now drawn over its type 7 copy S_BFLAGQ (the whole CEL, 90 %, where the type 7 copy
    shows only rows 61-63); the scrub billboards' 4-bit alpha squared. MW2_TEST_NO_ALPHA_BLEND: the 0.5 test, as before"""
    import numpy as np
    box = (100 / 640.0, 120 / 400.0, 300 / 640.0, 330 / 400.0)
    orange = lambda R, G, B: (R > 150) & (R > B + 60)
    pic, n = {}, {}
    for sub, env in (('', {}), ('_test', {'MW2_TEST_NO_ALPHA_BLEND': '1'})):
        env['MW2_TEST_SKY_STILL'] = '1'
        r = c.run('_teal' + sub, secs=1.5, throttle=0, twist=0, mission='TEALSCN1', nostart=True, shots=[(1, 'v')], look3dfx=True, env=env)
        pic[sub] = r.shots.get('v')
        n[sub] = count_px(pic[sub], orange, box)
    if c(all(p and os.path.exists(p) for p in pic.values()), 'fire pictures'):
        w, h, a = ppm(pic[''])
        _, _, b = ppm(pic['_test'])
        d = np.abs(np.frombuffer(a, np.uint8).reshape(h, w, 3).astype(int) - np.frombuffer(b, np.uint8).reshape(h, w, 3).astype(int)).max(2)
        ys, xs = np.nonzero(d)
        inside = len(xs) > 0 and xs.min() >= box[0] * w and xs.max() < box[2] * w and ys.min() >= box[1] * h and ys.max() < box[3] * h
        c(inside, 'TEAL: only the fire card changes', '%d pixels in (%s)' % (len(xs), (xs.min(), ys.min(), xs.max(), ys.max()) if len(xs) else '-'))
    c(0 < n[''] < 0.85 * n['_test'], 'TEAL: the fire card blended by its alpha squared - fewer flame pixels than the 0.5 test',
      '%d (test: %d)' % (n[''], n['_test']))
    c.note('TEAL fire: %d flame pixels blended, %d with the 0.5 test' % (n[''], n['_test']))
    fbox = (310 / 640.0, 115 / 400.0, 345 / 640.0, 145 / 400.0)
    pic = {}
    for sub, env in (('', {}), ('_test', {'MW2_TEST_NO_ALPHA_BLEND': '1'})):
        env.update({'MW2_TEST_SKY_STILL': '1', 'MW2_START': '-2991,-28000', 'MW2_START_HEADING': '0'})
        r = c.run('_flag' + sub, secs=1, nostart=True, mission='TNJ1SCN1', look3dfx=True, env=env, shots=[(0.8, 'v')])
        pic[sub] = r.shots.get('v')
        if not sub:
            c('TEXCACHE slot=0x122 cel=1354 fmt=1555' in r.out, 'the flag held as ARGB1555')
    if c(all(p and os.path.exists(p) for p in pic.values()), 'flag pictures'):
        w, h, a = ppm(pic[''])
        _, _, b = ppm(pic['_test'])
        A = np.frombuffer(a, np.uint8).reshape(h, w, 3).astype(int)[int(fbox[1] * h):int(fbox[3] * h), int(fbox[0] * w):int(fbox[2] * w)]
        B = np.frombuffer(b, np.uint8).reshape(h, w, 3).astype(int)[int(fbox[1] * h):int(fbox[3] * h), int(fbox[0] * w):int(fbox[2] * w)]
        k = int((np.abs(A - B).max(2) > 8).sum())
        c(k > 20, 'TNJ1: the type 9 flag drawn over its type 7 copy (90 %)', '%d pixels changed in the flag box' % k)
    r = c.run('_scrub', secs=1.5, mission='TNJ1SCN1', nostart=True, shots=[(1, 'v')], look3dfx=True, env={'MW2_TEST_SKY_STILL': '1'})
    q = c.run('_scrub_test', secs=1.5, mission='TNJ1SCN1', nostart=True, shots=[(1, 'v')], look3dfx=True,
              env={'MW2_TEST_SKY_STILL': '1', 'MW2_TEST_NO_ALPHA_BLEND': '1'})
    p1, p2 = r.shots.get('v'), q.shots.get('v')
    if c(p1 and p2 and os.path.exists(p1) and os.path.exists(p2), 'scrub pictures'):
        w, h, a = ppm(p1)
        _, _, b = ppm(p2)
        A = np.frombuffer(a, np.uint8).reshape(h, w, 3).astype(int)
        B = np.frombuffer(b, np.uint8).reshape(h, w, 3).astype(int)
        k = int((np.abs(A - B).max(2) > 0).sum())
        c(0 < k < 0.05 * w * h, 'TNJ1: the scrub billboards\' soft edges (alpha squared) - a few pixels change', '%d pixels' % k)



_install_dir_plain = install_dir
_GIDDI_RUNS = set()   # runs whose install folder gets an (empty) giddi folder for their own files


def install_dir(name, mech):
    d = _install_dir_plain(name, mech)
    if name in _GIDDI_RUNS:
        os.makedirs(os.path.join(d, 'giddi'))
    return d


@sequence
def controls_driver_std_menu(c):
    """the sim's per-driver map files (MW2.EXE 0x483b0): after INPUT.MAP, giddi\\<driver>.std is read for each driver
    INPUT.MAP loaded (found like the other control files: the install folder, then the disc, any case). The shipped ones
    bind the menu controls (menu_enter / menu_abort / menu_item / menu_value) to their device; here a player's own
    keyboard.std (lower case, in the install folder) gives the MAIN MENU menu_enter = J and menu_abort = K - the press
    only (a held J opens one page, it does not go on to confirm Abort Mission). Without it (the shipped files: no
    KEYBOARD.STD) J and K do nothing in the menu"""
    std = b'# Menu system controls\r\nmenu_enter {\r\n\t+ keyboard\tJ\r\n}\r\nmenu_abort {\r\n\t+ keyboard\tK\r\n}\r\n'
    _GIDDI_RUNS.add(c.name)
    keys = [(UP, '0'), (10, 'esc')]
    hold = [(11, 12.5, 'j'), (13.5, 13.8, 'k'), (14.5, 14.8, 'k')]
    cd = {'MW2_CD_DIR': os.path.join(GTEST, 'cd')}   # the disc (GIDDI\\KEYBOARD.DLL), as the launcher passes it
    r = c.run(secs=16, files={'GIDDI': None, 'giddi/keyboard.std': std}, keys=keys, hold=hold, env=cd)
    c('controls: 1 driver map file(s)' in r.out, 'giddi/keyboard.std read after INPUT.MAP', (re.findall(r'controls: .*', r.out) or ['-'])[-1])
    c(r.at(10.5)['menu'] == 1, 'Esc opens the MAIN MENU', 'menu %d' % r.at(10.5)['menu'])
    c(r.at(12.4)['menu'] == 2, 'held J (menu_enter): Enter once - Abort Mission opens, not confirmed', 'menu %d' % r.at(12.4)['menu'])
    c(r.tag('over') is None, 'the mission is not aborted')
    c(r.at(14.2)['menu'] == 1 and r.at(15.2)['menu'] == 0, 'K (menu_abort) goes back a page each press',
      'menu %d, %d' % (r.at(14.2)['menu'], r.at(15.2)['menu']))
    r = c.run('_none', secs=16, keys=keys, hold=hold, env=cd)
    c('driver map file' not in r.out, 'the shipped files: no .std read (no KEYBOARD.STD)')
    c(r.at(12.4)['menu'] == 1 and r.at(15.2)['menu'] == 1, 'J and K do nothing in the menu without it',
      'menu %d, %d' % (r.at(12.4)['menu'], r.at(15.2)['menu']))



@sequence
def cockpit_controls_name_typing(c):
    """Cockpit Controls: the configuration's name under "Current Config:" (MW2SHELL table 0x7a9b4, item at (20,286) 150 px
    wide, click handler FUN_0001e350 - a copy of the shell's line editor): a press on it edits the name in place with a
    '_' cursor; 0x20..0x7f except '~' (the font's glyphs), under 62 characters and under 150 px with the cursor (each
    character on its own: "I" still fits after "G" did not); Backspace; Enter / Esc (the text kept either way) / a left
    press (it does nothing else) end. Saved with the configuration: Save Custom 1 keeps a typed name (CONFIG01.CPC),
    ACCEPT CONFIG AND EXIT writes it to CONFIG00.CPC. DOSBox (docs/reference/dos_cockpit_name_typing.png, _width.png):
    3 x Backspace, "Mike~{|}" -> "Default ConMike{|}_"; then A..Z0..9 -> "Default ConMike{|}ABCDEFI_" """
    from PIL import Image
    import numpy as np
    shell = os.path.join(REPO, 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    os.makedirs(os.path.join(OUT, c.name), exist_ok=True)
    gd, cfg = _shell_game(c)
    # This sequence writes CONFIG00 and CONFIG01. Give it its own GIDDI
    # directory so it cannot modify the shared disc data or another test.
    giddi = os.path.join(gd, 'GIDDI')
    if os.path.islink(giddi):
        source = os.path.realpath(giddi)
        os.unlink(giddi)
        shutil.copytree(source, giddi)
    ref = os.path.join(REPO, 'docs', 'reference')

    def run(name, events):
        out = os.path.join(OUT, c.name, name + '.ppm')
        if os.path.exists(out):
            os.remove(out)
        e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
        e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_BITMAP_TEXT': '1',
                  'MW2_SHELL_MENU': '2', 'MW2_MENU_COCKPIT': '1', 'MW2_CC_EDITOR': '1', 'MW2_CC_CLICKS': '',
                  'MW2_SHELL_SHOT': os.path.join(OUT, c.name, 'menu.ppm'), 'MW2_CC_SHOT': out, 'MW2_CC_EVENTS': events})
        p = subprocess.run([shell], env=e, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
        log = p.stdout.decode('latin-1')
        with open(os.path.join(OUT, c.name, 'log.txt'), 'a') as f:
            f.write('--- %s\n%s' % (events, log))
        return log, out

    def differ(out, refn):   # the name's rows of the left column, the DOS pointer (on the name) left out
        if not os.path.exists(out):
            return -1
        a = np.array(Image.open(out).convert('RGB')).astype(int)
        b = np.array(Image.open(os.path.join(ref, refn)).convert('RGB')).astype(int)
        d = np.abs(a - b).max(2) > 6
        d[285:315, 38:66] = False
        return int(d[270:300, 0:172].sum())

    typing = 'l40,290;kbackspace;kbackspace;kbackspace;tMike~{|}'
    log, out = run('typing', typing)
    n = differ(out, 'dos_cockpit_name_typing.png')
    c(n == 0, '"Default ConMike{|}_" matches DOSBox (cursor, ~ refused)', '%d px differ' % n)
    typing += ';tABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'
    log, out = run('width', typing)
    n = differ(out, 'dos_cockpit_name_width.png')
    c(n == 0, '"Default ConMike{|}ABCDEFI_" matches DOSBox (150 px limit)', '%d px differ' % n)
    log, out = run('save', typing + ';kenter;l40,290;ta;kesc;r;tb;l400,300;l10,385;l10,440')
    name = 'Default ConMike{|}ABCDEFI'
    c("cc: name '%s'" % name in log and 'cc: accepted "%s"' % name in log, 'Enter / Esc / a press keep the typed name', log[-300:])
    cpc = [open(os.path.join(gd, 'GIDDI', f), 'rb').read()[:64].split(b'\0')[0].decode('latin-1')
           if os.path.exists(os.path.join(gd, 'GIDDI', f)) else None for f in ('CONFIG00.CPC', 'CONFIG01.CPC')]
    c(cpc == [name, name], 'saved as typed: Save Custom 1 (not renamed) and ACCEPT CONFIG AND EXIT (CONFIG00)', str(cpc))


@sequence
def hud_bar_smoothing(c):
    """the heat, throttle and jets bars smoothed per frame (agent HB): {s, x, shift 1} filters (DOS 0x96858 / 0x96864 /
    0x9687c, 3Dfx 0x1024c818 / 0x1024c828 / 0x1024c848) stepped s += (x - s) >> 1 on each draw (DOS 0x49cf0, 3Dfx
    0x1003ba60), the port at the agreed 30 fps. Heat (DOS 0x310b0 / 3Dfx 0x1001c350): the DOS look in 16.16 (x = 16.16
    heat x length / 100, shown s >> 16), the 3D looks in whole pixels (x = trunc(heat) x length / 100) - so a rising 3Dfx
    bar stops a pixel short (x - s = 1 >> 1 = 0). Throttle (DOS 0x31300 / 3Dfx 0x1001c5b0) in 16.16; jets (DOS 0x31480 /
    3Dfx 0x1001c750) on the whole fuel units (the port had drawn the heat bar raw and eased the others by its own rates)"""
    for look in ('dos_look', 'look3dfx'):
        tag = 'DOS' if look == 'dos_look' else '3Dfx'
        r = c.run('_heat_' + tag, secs=3, throttle=0, fire=1, nostart=True, mech=None, size='1024x768', dump='/0.0333', **{look: True})
        st = [s for s in r.states if 'heats' in s]
        one = bad = 0
        for a, b in zip(st, st[1:]):   # (the frame's x is set before its step: b's)
            s1 = a['heats'] + ((b['heatx'] - a['heats']) >> 1)
            s2 = s1 + ((b['heatx'] - s1) >> 1)
            one += b['heats'] == s1 and s1 != a['heats']
            bad += b['heats'] not in (a['heats'], s1, s2)
        c(one >= 10 and bad == 0, tag + ': heat s += (x - s) >> 1 a frame', '%d one-step pairs, %d off' % (one, bad))
        sh = 16 if tag == 'DOS' else 0
        c(all(s['heatbar'] == s['heats'] >> sh for s in st), tag + ': heat bar length = s' + (' >> 16' if sh else ''))
        lag = any(s['heatbar'] < (s['heatx'] >> sh) - 2 for s in st)
        c(lag, tag + ': the bar lags a rising heat')
        if tag == '3Dfx':
            short = max((sum(1 for _ in g) for k, g in __import__('itertools').groupby(st, key=lambda s: s['heatx'] - s['heats'] == 1) if k), default=0)
            c(short >= 4, '3Dfx: a rising bar stays a pixel short (x - s = 1 >> 1 = 0)', 'longest run %d frames' % short)
        t = c.run('_thr_' + tag, secs=2, throttle=-9, keys=[(1, '0')], nostart=True, mech=None, size='1024x768', dump='/0.0333', **{look: True})
        v = [s['thrbar'] for s in t.span(1.0, 1.9)]
        fin = t.at(1.9)['thrbar']
        gaps = [fin - x for x in v if x < fin]
        c(fin > 100 and len(gaps) >= 3 and all(g2 <= g1 // 2 + 1 for g1, g2 in zip(gaps, gaps[1:])) and gaps[0] > 10,
          tag + ': throttle bar halves its gap a frame', 'final %d, gaps %s' % (fin, gaps))
    j = c.run('_jets', secs=4, mech='summoner/smn00std', hold=[(1, 2.5, 'j')], nostart=True, size='1024x768', dump='/0.0333', look3dfx=True)
    js = j.span(0.9, 3.5)
    one = bad = 0
    for a, b in zip(js, js[1:]):
        x = int(b['fuel'])   # (the dump prints the float fuel rounded: within 1)
        s1 = a['jetsm'] + ((x - a['jetsm']) >> 1)
        s2 = s1 + ((x - s1) >> 1)
        one += abs(b['jetsm'] - s1) <= 1 and abs(s1 - a['jetsm']) > 2
        bad += min(abs(b['jetsm'] - v) for v in (a['jetsm'], s1, s2)) > 1
    full = j.at(0.9)['jetbar']
    c(one >= 10 and bad == 0 and full > 0 and all(s['jetbar'] == min(full, (full + 1) * s['jetsm'] // 0x712) for s in js),
      '3Dfx: jets s += (fuel - s) >> 1 a frame (whole units), bar s x (length + 1) / 0x712', '%d one-step pairs, %d off, full %d' % (one, bad, full))

@sequence
def reticle_not_ready(c):
    """the reticle while the selected weapon is not ready (user report: the lock reticle while the LRMs reload): engine
    0x10022710 (DOS 0x29360) draws RCLINOP whenever the selected slot's state (+8) is not 1 (ready) - firing its volley
    or recycling - and the lock colours (RCLPLOC / RCLGLOC) only for a ready guided weapon. The lock itself (0x10044560)
    runs on regardless: RCLGLOC again the moment the weapon is ready. Chain fire moves the selection on at the trigger's
    release (0x10043f80). DOSBox YELLSCN1 (Mad Dog, ML_r6_*): locked red cross-hair; the volley and, cycled back to the
    reloading LRM, its whole reload show the plain yellow ring; ready again (~14 s): red at once. Setup as missile_lock"""
    cyc = [(2 + 0.4 * i, 2.1 + 0.4 * i, 'enter') for i in range(7)]
    back = [(12.6 + 0.4 * i, 12.7 + 0.4 * i, 'enter') for i in range(9)]   # the 10 weapons round from the other LRM to it
    r = c.run(secs=29, env={'MW2_KILL_ACTOR': '0,9999', 'MW2_TEST_TARGET': '0', 'MW2_TEST_STANDOFF': 16000, 'MW2_TEST_HOLD_ACTOR': '0'},
              hold=cyc + [(11, 11.6, 'space')] + back, dump='/0.1')
    s0 = r.at(10.8)
    lrm = s0['sel']
    c(0 <= lrm < len(s0['w']) and s0['w'][lrm][0] == 0 and s0['lock'] & 0x80 and s0['rcl'] == 5,
      'LRM selected, ready and locked: RCLGLOC', 'sel %d lock 0x%x rcl %d' % (lrm, s0['lock'], s0['rcl']))
    s1 = r.at(11.4)
    c(s1['sel'] == lrm and s1['w'][lrm][1] != 1 and s1['rcl'] == 0, 'firing its volley (state != 1): RCLINOP',
      'sel %d state %d rcl %d' % (s1['sel'], s1['w'][lrm][1], s1['rcl']))
    s2 = r.at(12.2)
    c(s2['sel'] != lrm and s2['rcl'] == 5, 'released: chain fire selects the other (ready) LRM - still locked, RCLGLOC',
      'sel %d rcl %d' % (s2['sel'], s2['rcl']))
    rel = [x for x in r.span(16.6, 25.5)]
    bad = [(x['t'], x['sel'], x['rcl']) for x in rel if x['sel'] != lrm or x['w'][lrm][1] == 1 or x['rcl'] != 0]
    c(rel and not bad, 'cycled back to the reloading LRM: RCLINOP all through the reload, no lock colours',
      '%d dumps, first bad %s' % (len(rel), bad[:1]))
    c(all(x['lock'] & 0x80 for x in r.span(18.5, 25.5)), 'the lock re-acquired meanwhile (cycling past the lasers dropped it;'
      ' 0x10044560 is not gated by readiness) - and still RCLINOP')
    rdy = next((x for x in r.states if x['t'] > 16.6 and x['sel'] == lrm and x['w'][lrm][1] == 1), None)
    c(rdy is not None and rdy['rcl'] == 5 and 24.5 < rdy['t'] < 28, 'reloaded (~13.9 s refire after the volley): RCLGLOC at once',
      't %.2f rcl %d' % (rdy['t'], rdy['rcl']) if rdy else 'never ready')


@sequence
def airborne_wreck_stops_at_wall(c):
    """a unit destroyed in the air (state 4, off the ground) still moves through 0x1000b5e0: refused, 0x10019310 takes
    0x10019ae1 -> 0x1000c4d0 before the position write (0x10019fa0) - the wreck stays where it was and +0x10d bit 0 stops
    its physics for good. Player report (v1.0.0): enemies falling through geometry - the port had flown wrecks with no move
    test (and asked the ground at the feet), so one killed in the air passed through buildings and hillsides. GOLDSCN1:
    the Mad Dog (actor 5) put 10 m up, 145 m south of the player, carrying 30 m/s north toward the temple S_BTMPLE (its
    front face at z ~15540, normal (0, 0.37, -0.93)), destroyed at once: it must stop in front of the face, not come to
    rest inside the temple (z 17090, y 0 before)"""
    r = c.run(secs=5, mission='GOLDSCN1', nostart=True, dump='/0.1',
              env={'MW2_START': '25088,27000', 'MW2_START_HEADING': '180', 'MW2_TEST_PASSIVE': '1',
                   'MW2_TEST_DROP': '2:5:-14500:1000:0:3000', 'MW2_TEST_KILL_ALL': '2:0'})
    d = next((s for s in r.states if s.get('a_dead') == 1 and s['t'] >= 2.0), None)
    c(d is not None and d['a_y'] > 900, 'the Mad Dog destroyed in the air', str(d and d['a_y']))
    if not d:
        return
    moved = [s for s in r.span(2.0, 3.0)]
    c(moved and moved[-1]['a_z'] > d['a_z'] + 1500, 'flies on toward the temple', str(moved and moved[-1]['a_z']))
    end = r.span(3.6, 5.0)
    c(end and all(s['a_z'] < 15541 - 100 for s in end), 'stops in front of the temple face (not inside it)', str(end and end[-1]['a_z']))
    c(end and len(set((s['a_x'], s['a_z'], s['a_y']) for s in end)) == 1, 'frozen where the move was refused',
      str(sorted(set((s['a_x'], s['a_z'], s['a_y']) for s in end))[:3]))
    c(end and end[-1]['a_y'] > 100, 'held where it hit (0x1000c4d0 returns before the position write), not set down inside',
      str(end and end[-1]['a_y']))
    for dos in (False, True):
        edition = 'DOS' if dos else 'Enhanced'
        p = c.run('_player_' + edition.lower(), secs=5, mission='GOLDSCN1', nostart=True, dos_look=dos, dump='/0.1',
                  env={'MW2_START': '25088,27000', 'MW2_TEST_PARMOR': '0.1:0.25',
                       'MW2_TEST_DROP': '2:-1:-14500:1000:0:3000', 'MW2_TEST_PHIT': '2:3:11:40'})
        death = next((s for s in p.states if s.get('dead')), None)
        c(death and death['y'] > 900, edition + ': the player is destroyed in the air', str(death and death['y']))
        final = p.span(3.6, 5.0)
        pos = {(s['x'], s['y'], s['z']) for s in final}
        c(death and final and len(pos) == 1 and final[-1]['y'] > 100 and death['z'] + 1000 < final[-1]['z'] < 15441,
          edition + ': the player wreck reaches the temple face and freezes', str(sorted(pos)[:3]))


@sequence
def scaled_hill_ground_follows_mesh(c):
    """the ground of a type 5 object takes each polygon's normal from its vertices as built - with the OBJ scale - not the
    file's stored normal: the model loader recomputes them all (0x10042140 -> 0x100298c0 -> 0x10029210, 0x10030410
    -(P2-P1)x(P3-P2)) and 0x1000fff0 / 0x1000cf80 use that. Player report (v1.0.0, Silent Thunder): player and enemies sink
    into and fall through the hills - PINKMTN2's hills are scaled (y x 2, x z x 2) and the port had taken the 3Dfx
    archive's stored (unscaled) normals, so the slope was halved / doubled and past a 10 m step the ground was lost (y 0
    inside the hill). PINKSCN1: the player walks east along z 520 m over the TLAMTNWA hill at (1329, 489) m (scale 1 2 1,
    yaw 23): the feet must stay on the drawn surface (heights of its polygons along the line, from the vertices) - before:
    14.5 m at x 1340 m where the hill is 28.8 m, then the ground lost at x ~1370 m and the mech inside the hill at y 0"""
    prof = {124500: 36, 125000: 101, 125500: 167, 126000: 232, 126500: 297, 127000: 363, 127500: 428, 128000: 493,
            128500: 659, 129000: 856, 129500: 1035, 130000: 1214, 130500: 1393, 131000: 1572, 131500: 1751, 132000: 1930,
            132500: 2109, 133000: 2358, 133500: 2617, 134000: 2877, 134500: 3137, 135000: 3396}
    xs = sorted(prof)

    def drawn(x):
        for a, b in zip(xs, xs[1:]):
            if a <= x <= b:
                return prof[a] + (prof[b] - prof[a]) * (x - a) / (b - a)
        return None
    r = c.run(secs=12, throttle=1, twist=0, mission='PINKSCN1', nostart=True, dump='/0.25',
              env={'MW2_START': '120000,52000', 'MW2_START_HEADING': '90', 'MW2_TEST_FALLSIM': '1', 'MW2_TEST_PASSIVE': '1'})
    on = [s for s in r.states if drawn(s['x']) is not None and abs(s['z'] - 52000) < 100]
    c(len(on) >= 10, 'walked up the hill along z 520 m', str(len(on)))
    bad = [(s['t'], s['x'], s['y'], round(drawn(s['x']))) for s in on if abs(s['y'] - drawn(s['x'])) > 100]
    c(not bad, 'the feet on the drawn hill (within 1 m) all the way up', str(bad[:4]))
    c(r.last.get('y', 0) > 2500, 'still on the hill at the end (not fallen inside it)', str(r.last.get('y')))
    c('FALLSIM' not in r.out, 'never under the hill surface (MW2_TEST_FALLSIM)',
      next((l for l in r.out.splitlines() if l.startswith('FALLSIM')), ''))


@sequence
def torso_loop_gate(c):
    """the torso servo sound (0x1001a180 end, 0x1001ad3b..0x1001adb2; DOS MW2.EXE 0x282af..0x2830f): 0x13c (316, TORSLOOP
    in every MW2 archive) only for the player, only in the cockpit view (DAT_1024e678 / DOS 0x96ef4) and only while the
    twist c[3] is more than 2 degrees (0x102473d4; DOS 0x20000) from the demand c[2]. Turning the legs alone is silent (the
    port had also played it on a leg turn, ASSUMED - the Mercs fork's report found the same gate in Mercs); '.' held
    twists the torso and the loop plays at 0.40 (halved) and stops after; in the chase view nothing"""
    settings = full_effects_cfg()
    pcm = lambda r: [(float(t), int(n), float(v)) for t, n, v in re.findall(r'SFXLOG (-?[\d.]+) pcm (\d+) vol ([\d.]+)', r.out)]
    hold = [(UP + 0.5, UP + 2.5, 'left'), (UP + 3.5, UP + 4.0, 'period')]
    env = {'MW2_SFX_LOG': '1', 'MW2_SINK_TRACE': '1'}
    r = c.run(secs=UP + 6, hold=hold, env=env, files=settings)
    sk = [dict((k, float(v.split(',')[0])) for k, v in (kv.split('=') for kv in l.split()[1:]))
          for l in r.out.splitlines() if l.startswith('SINK ')]
    hd = [(s['t'], s.get('heading')) for s in r.states if UP + 0.4 <= s['t'] <= UP + 2.6 and s.get('heading') is not None]
    c(len(hd) >= 2 and abs(hd[-1][1] - hd[0][1]) > 5, 'the legs turned', str(hd[:1] + hd[-1:]))
    c(all(abs(d['dtw'] - d['twist']) <= 2.0 for d in sk if UP + 0.5 <= d['t'] <= UP + 2.6), 'no torso gap while the legs turn')
    loop = [x for x in pcm(r) if x[2] > 0 and x[0] >= UP]
    c(not [x for x in loop if x[0] < UP + 3.4], 'no TORSLOOP on the leg turn', str(loop[:3]))
    tw = [x for x in loop if UP + 3.4 <= x[0] <= UP + 4.2]
    c(len(tw) == 1 and abs(tw[0][2] - 0.40) < 0.01, 'TORSLOOP once at 0.40 while the torso twists', str(loop[:4]))
    ext = dict(env, MW2_AUTOPILOT='%g,-9,-999,0,%s,0,0' % (UP + 6, os.path.join(OUT, c.name + '_ext', 'final.ppm')))
    r = c.run('_ext', secs=UP + 6, hold=hold, env=ext, files=settings)
    c(not [x for x in pcm(r) if x[2] > 0 and x[0] >= UP], 'none in the chase view', str(pcm(r)[:3]))

    dos_env = dict(env, MW2_TEST_FRAME_TICKS=' '.join(map(str, range(168, int((UP + 7) * 182), 6))))
    r = c.run('_dos', secs=UP + 6, dos_look=True, hold=hold, env=dos_env, files=settings)
    requests = [float(t) for t in re.findall(r'^SFXLOG ([\d.]+) snd 316 vol', r.out, re.M)]
    c(len(requests) > 1 and min(requests) >= UP + 3.4 and max(requests) < UP + 5,
      'DOS requests the motor sample each update while the twist is catching up', str(requests[-20:]))


def sflx_reference(d):
    """the engine's SFLX block decoder (3Dfx MW2.DLL 0x1003356c with 0x10033803 / 0x100337ab; DOS MW2.EXE 0x41860,
    0x41aeb / 0x41a93) on one record: a single workspace, delta / raw codes into its first n bytes, the half / quarter
    blocks expanded in place by integer averages reading the workspace's byte n (left from the previous block)"""
    nb, bs = struct.unpack_from('<IH', d, 8)
    p, prev, ws, out = 14, 0, bytearray([0x80]) * 2048, bytearray()
    for _ in range(nb):
        h = d[p]; p += 1
        m, cd = h >> 6, h & 15
        n = bs >> 1 if m == 1 else bs >> 2 if m == 2 else bs
        if cd == 0:
            ws[:n] = b'\x80' * n; prev = 0
        elif cd in (2, 3, 4):
            k, bits = {2: (2, 1), 3: (4, 2), 4: (16, 4)}[cd]
            tab = [x * 2 - 128 for x in d[p:p + k]]; p += k
            i = 0
            while i < n:
                byte = d[p]; p += 1
                for _ in range(8 // bits):
                    prev = max(-127, min(127, prev + tab[byte & (k - 1)])); byte >>= bits
                    ws[i] = prev + 128; i += 1
        elif cd == 5:
            ws[:n] = d[p:p + n]; p += n; prev = ws[n - 1] - 128
        if m in (1, 2):
            tmp, i, f = bytearray(bs + 4), 0, 1 << m
            while True:
                a, b = ws[i >> m], ws[(i >> m) + 1]
                mid = (a + b) >> 1
                tmp[i:i + f] = bytes([a, mid]) if m == 1 else bytes([a, (a + mid) >> 1, mid, (mid + b) >> 1])
                i += f
                if i >= bs - 1:
                    break
            ws[:bs] = tmp[:bs]
        out += ws[:bs]
    return bytes(out)


@sequence
def sflx_interpolated_blocks(c):
    """SFLX blocks coded at half / a quarter of the samples (header bits 6-7 = 1 / 2) are expanded as the engine does
    (0x10033803 / 0x100337ab, DOS 0x41aeb / 0x41a93): in place, integer averages a, (a+b)>>1 (quarters: a, (a+m)>>1, m,
    (m+b)>>1), the last coded sample paired with the workspace's next byte (the previous block's), and a repeated block
    is the expanded one; mode 3 codes the whole block (0x1003358b). The port had interpolated linearly, held the last
    sample, and taken mode 3 as a quarter. MECSEXX2 241 (30 such blocks), MECSONX2 245 (15), MECMGUN1 226 (1)"""
    tool = os.path.join(REPO, 'prjtool')
    if not os.path.exists(tool):
        c.note('no prjtool built: skipped')
        return
    for sid, name in ((241, 'MECSEXX2'), (245, 'MECSONX2'), (226, 'MECMGUN1')):
        rec = os.path.join(OUT, c.name, name + '.sflx')
        os.makedirs(os.path.dirname(rec), exist_ok=True)
        subprocess.run([tool, 'extract', os.path.join(GAME, '3d', 'models.prj'), 'SNDS', name, rec], capture_output=True)
        dump = os.path.join(OUT, c.name, name + '.pcm')
        if os.path.exists(dump):
            os.remove(dump)
        c.run('_' + name, secs=0.2, nostart=True, env={'MW2_TEST_SNDS_DUMP': '%d:%s' % (sid, dump)})
        want = sflx_reference(open(rec, 'rb').read()) if os.path.exists(rec) else None
        got = open(dump, 'rb').read() if os.path.exists(dump) else None
        bad = [i for i in range(min(len(want or b''), len(got or b''))) if want[i] != got[i]]
        c(want and got and len(want) == len(got) and not bad, '%s: the decoded samples as the engine' % name,
          '%s / %s bytes, first differences %s' % (len(got or b''), len(want or b''), bad[:6]))


@sequence
def voice_pcm_effects_muted(c):
    """A loose KEATING instructor line uses the Voice slider with Effects muted."""
    cfg = bytearray(open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb').read())
    for label, dos, slider, volume in (
        ('enhanced-full', False, 0x10000, '1.00'),
        ('dos-full', True, 0x10000, '0.79'),
        ('dos-half', True, 0x8000, '0.40'),
        ('dos-quiet', True, 256, '0.00'),
    ):
        struct.pack_into('<ii', cfg, 4, 0, slider)
        r = c.run('_' + label, secs=3, dump='/0.5', env={'MW2_SFX_LOG': '1', 'MW2_CD_DIR': DISC},
                  mission='TNJ1SCN1', dos_look=dos, files={'MW2SND.CFG': bytes(cfg)})
        pl = re.findall(r'^SFXLOG [\d.]+ pcm \d+ vol (\S+) voice$', r.out, re.M)
        c(pl and pl[0] == volume, label + ' instructor voice gain', str(pl[:2]))
        fx = re.findall(r'^SFXLOG [\d.]+ snd \d+ vol (\S+)$', r.out, re.M)
        c(all(float(v) == 0 for v in fx), label + ' effects silent', str(fx[:4]))


@sequence
def ai_out_of_weapons_replaces_forced(c):
    """the out-of-weapons reaction (0x1001ea40, 0x1001ecc8..0x1001ed7d) does not test the forced manoeuvre +0x174: one
    forced earlier in the same step (manoeuvre 0 under 45 m -> 10, 0x1001f950; the missile dodge 11 / 4) is replaced by
    the jump / charge / flee; nor does it react while fleeing (state +0x14a == 4). The port had skipped it while anything
    was forced, so the unit first ran the forced manoeuvre (before: 8 -> 0 -> 10 -> 6, the 0 at 20 m forcing a back-off).
    YELL's Jenner (actor 2), the player 20 m south: a manoeuvre 0 forced (test hook) in the frame it is disarmed (level
    1, no jets): it goes straight to the charge (6)"""
    env = {'MW2_TEST_AIM': '2,2000,0', 'MW2_TEST_MAN': '9.0:2:0', 'MW2_TEST_DISARM': '9.0:2:1', 'MW2_AI_MAN_TRACE': '1'}
    r = c.run(secs=10, env=env)
    seq = {}
    for p, mn in re.findall(r'^aiman (\S+) (-?\d+)', r.out, re.M):
        seq.setdefault(p, []).append(int(mn))
    jen = [v for v in seq.values() if 6 in v]
    c(len(jen) == 1, 'the Jenner charges (6)', str(seq)[:300])
    if jen:
        v = jen[0]
        c(v.index(6) > 0 and v[v.index(6) - 1] == 8, 'the forced 0 replaced at once: 8 (running) -> 6, no 0 between', str(v[:8]))

@sequence
def dos_native_gouraud(c):
    """Native DOS shading interpolates at full resolution and preserves exact fixed modes and other renderers."""
    import numpy as np

    def picture(label, dos=True, **overrides):
        run = c.run('_' + label, secs=0.8, dos_look=dos, size='1600x900',
                    env={'MW2_TEST_SKY_STILL': '1', **overrides})
        path = run.shots['final']
        c(os.path.isfile(path), '%s frame captured' % label)
        if os.path.isfile(path):
            w, h, pixels = ppm(path)
            c((w, h) == (1600, 900), '%s uses the full output' % label, '%dx%d' % (w, h))
            if (w, h) == (1600, 900):
                return np.frombuffer(pixels, dtype=np.uint8).reshape(-1, 3)
        return None

    def compare_frames(a, b, label, different=False):
        if a is not None and b is not None:
            changed = np.count_nonzero(np.any(a != b, axis=1))
            if different:
                error = np.mean(np.abs(a.astype(np.int16) - b))
                c(changed > 32 and error < 3, label, '%d changed pixels, mean error %.3f' % (changed, error))
            else:
                c(changed <= 32, label, '%d changed pixels' % changed)

    config = os.path.join(OUT, c.name, 'exact.cfg')
    os.makedirs(os.path.dirname(config), exist_ok=True)
    with open(config, 'w') as f:
        f.write('render=full-native\nhud_layout=original\n')
    fast = picture('native')
    exact = picture('exact', MW2_CONFIG=config)
    compare_frames(fast, exact, 'Interpolation preserves the scene with different pixel shading', different=True)

    fixed = {'MW2_RENDER': '640x480'}
    compare_frames(picture('fixed', **fixed), picture('fixed_reference', MW2_CONFIG=config, **fixed),
                   'the fixed DOS mode keeps its exact letterboxed frame')
    compare_frames(picture('enhanced', dos=False), picture('enhanced_reference', dos=False, MW2_CONFIG=config),
                   'enhanced rendering is identical in both native modes')


@sequence
def dos_native_chase_clipping(c):
    """Native DOS shading keeps nearby terrain visible while the chase camera turns."""
    import numpy as np
    os.makedirs(os.path.join(OUT, c.name), exist_ok=True)
    final = os.path.join(OUT, c.name, 'final.ppm')
    shots = [(3 + i / 30, f'turn{i}') for i in range(5)]
    r = c.run(secs=3.3, size='1280x720', dos_look=True, nostart=True, shots=shots,
              hold=[(2, 3.3, 'right')], env={'MW2_AUTOPILOT': f'3.3,60,-999,0,{final},0,0'})
    for _, name in shots:
        path = r.shots[name]
        c(os.path.isfile(path), f'{name} frame captured')
        if os.path.isfile(path):
            w, h, pixels = ppm(path)
            black = np.count_nonzero(~np.frombuffer(pixels, dtype=np.uint8).reshape(h, w, 3).any(axis=2))
            c(black < 2_000, f'{name} has no black terrain triangles', f'{black} black pixels')


@sequence
def dos_scenery_draws_selected_detail(c):
    """High detail extends the Chemical Plant's visual LOD. Low still uses the DOS threshold."""
    with open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb') as f:
        settings = bytearray(f.read())
    box = (265 / 640, 297 / 480, 378 / 640, 338 / 480)
    ground = []
    for mode, high in (('high', 1), ('low', 0)):
        settings[0x1c:0x20] = high.to_bytes(4, 'little')
        run = c.run('_' + mode, secs=0.37, nostart=True, size='640x480', dos_look=True, mission='SILVSCN1',
                    throttle=0, twist=0, files={'MW2SND.CFG': bytes(settings)},
                    env={'MW2_START': '-1315,-19500', 'MW2_START_HEADING': 0,
                         'MW2_TEST_SKY_STILL': '1', 'MW2_NO_FAR_CULL': '1'})
        ground.append(count_px(run.shots['final'],
                              lambda red, green, blue: (red == 28) & (green == 28) & (blue == 4), box))
    c(2350 < ground[1] < 2600 and abs(ground[0] - ground[1]) > 200,
      'High extends the detailed plant silhouette beyond the original boundary', f'ground pixels {ground}')

    # The DOS sight sits 188 cm behind the Mad Dog. Low uses the original
    # 8500 cm threshold for the parts centred on Z=2401 at 640 x 480.
    import numpy as np
    images = []
    for z in (-5911, -5910):
        edge = c.run(f'_{z}', secs=0.37, nostart=True, size='640x480', dos_look=True, mission='SILVSCN1',
                     mech='maddog/mdg00std', throttle=0, twist=0,
                     files={'MW2SND.CFG': bytes(settings)},
                     env={'MW2_START': f'-1315,{z},0', 'MW2_START_HEADING': 0,
                          'MW2_TEST_SKY_STILL': '1', 'MW2_RENDER': '640x480'})
        w, h, pixels = ppm(edge.shots['final'])
        images.append(np.frombuffer(pixels, dtype=np.uint8).reshape(h, w, 3)[180:290, 175:415])
    changed = np.count_nonzero((images[0] != images[1]).any(axis=2))
    c(changed > 700, 'the full plant silhouette returns one centimetre inside the DOS threshold',
      f'{changed} changed pixels')


@sequence
def dos_umber_wall_mountain_detail(c):
    """Umber Wall's opening view matches the mountain mesh, texels and lighting from DOS."""
    tick = 812
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    with open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb') as f:
        settings = bytearray(f.read())
    settings[0x1c:0x20] = bytes(4)
    run = c.run(secs=5, throttle=0, mission='UMBESCN1', dos_look=True, size='640x480',
                files={'MW2SND.CFG': bytes(settings)},
                shots=[((tick - 21) / 182, 'mountain')], env={'MW2_TEST_FRAME_TICKS': frames})
    box = (16 / 640, 240 / 480, 32 / 640, 256 / 480)
    # Count both adjacent shades so texture sampling at the edge does not
    # change the result when the correct mesh fills the patch.
    shade = count_px(run.shots['mountain'], lambda r, g, b:
                     (((r == 117) & (g == 32)) | ((r == 125) & (g == 36))) & (b >= 24) & (b <= 26), box)
    c(shade > 190, 'the mountain slope fills the original raster patch', '%d matching shade pixels' % shade)
    w, _, pixels = ppm(run.shots['mountain'])
    start = (200 * w + 99) * 3
    # Sample the texel boundary on a scanline clipped at the viewport edge.
    c(pixels[start:start + 21] == bytes((138, 40, 28)) + bytes((125, 36, 24)) * 6,
      'the mountain texel boundary matches the DOS scanline')
    start = (210 * w + 200) * 3
    c(pixels[start:start + 36] == bytes((138, 40, 28)) * 12,
      'the distant face uses the original DOS shade level', str(tuple(pixels[start:start + 3])))


@sequence
def dos_umber_wall_campaign_crest(c):
    """The Umber Wall DropShip and Hovertrain match samples from the original SVGA opening."""
    tick = 812
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    setup = dict(secs=5, throttle=0, mech=None, mission='UMBESCN1', dos_look=True, size='640x480',
                 shots=[((tick - 21) / 182, 'hull')],
                 env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480', 'MW2_CLAN': '1'})
    run = c.run(**setup)
    w, _, pixels = ppm(run.shots['hull'])
    start = (122 * w + 309) * 3
    c(pixels[start:start + 3] == bytes((130, 65, 36)),
      'the DropShip crest draws the native DOS palette index 0xb3', str(tuple(pixels[start:start + 3])))
    start = (125 * w + 337) * 3
    c(pixels[start:start + 3] == bytes((69, 36, 28)),
      'the hull samples DOS palette index 0xc3 with the SVGA reciprocal depth', str(tuple(pixels[start:start + 3])))
    start = (139 * w + 151) * 3
    c(pixels[start:start + 3] == bytes((73, 40, 32)),
      'the overlapping hull faces draw the nearer DOS sort key last', str(tuple(pixels[start:start + 3])))
    start = (250 * w + 346) * 3
    c(pixels[start:start + 3] == bytes((150, 48, 32)),
      'the Hovertrain uses the native carriage detail for the current camera depth', str(tuple(pixels[start:start + 3])))
    start = (227 * w + 256) * 3
    c(pixels[start:start + 3] == bytes((113, 48, 32)),
      'the carried ramp uses its authored heights for DOS shading', str(tuple(pixels[start:start + 3])))
    run = c.run('_zoom', hold=[((392 - 21) / 182, (644 - 21) / 182, 'z')], **setup)
    w, _, pixels = ppm(run.shots['hull'])
    start = (144 * w + 317) * 3
    c(pixels[start:start + 3] == bytes((60, 32, 28)),
      'the hull samples DOS palette index 0xc4 at 4x zoom', str(tuple(pixels[start:start + 3])))


@sequence
def dos_rust_heart_terrain_lighting(c):
    """Rust Heart uses the original slope lighting and shoreline height."""
    tick = 812
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    run = c.run(secs=5, throttle=0, mech=None, mission='RUSTSCN1', dos_look=True, size='1024x768',
                shots=[((tick - 21) / 182, 'slope')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '1024x768'})
    w, _, pixels = ppm(run.shots['slope'])
    start = (396 * w + 692) * 3
    c(pixels[start:start + 3] == bytes((44, 40, 48)),
      'the Rust Heart slope uses DOS palette index 0xd2', str(tuple(pixels[start:start + 3])))
    start = (488 * w + 982) * 3
    c(pixels[start:start + 3] == bytes((60, 48, 56)),
      'the shoreline edge draws DOS palette index 0xba at its authored height', str(tuple(pixels[start:start + 3])))


@sequence
def dos_opening_surface_raster(c):
    """Gouraud spans, flat lighting and texture samples from DOS openings."""
    tick = 812
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    cases = (
        # The departing DropShip banks using the original path controller.
        ('YELLSCN1', '0', '640x480', ((100, 49, (48, 48, 48)), (113, 36, (52, 56, 56)))),
        ('JENNSCN1', '0', '640x480', ((615, 86, (4, 4, 8)), (616, 332, (4, 4, 8)), (305, 245, (0, 0, 0)))),
        ('PLUMSCN1', '1', '640x480', ((466, 258, (40, 44, 8)), (413, 246, (40, 32, 8)))),
        ('CINDSCN1', '1', '640x480', ((356, 275, (8, 12, 12)), (267, 275, (12, 16, 20)))),
        # The grid stays at its authored height and the arena can cover its lines.
        ('CIN2SCN1', '1', '640x480', ((52, 283, (0, 0, 0)), (61, 302, (32, 60, 170)),
                                    (206, 315, (56, 40, 40)), (142, 413, (56, 40, 40)),
                                    # The near roof extends past the DOS rasterizer's screen coordinate range.
                                    (57, 80, (69, 48, 73)), (29, 45, (56, 40, 60)))),
        ('TEALSCN1', '0', '640x480', ((217, 232, (255, 203, 130)), (195, 224, (219, 105, 40)),
                                    # The animated light object shades both sides of the cockpit.
                                    (3, 154, (12, 16, 20)), (60, 478, (65, 81, 69)))),
        # Grey's negative fog distance brightens the terrain at each depth.
        ('GREYSCN1', '0', '640x480', ((96, 51, (93, 154, 146)), (491, 161, (81, 138, 134)),
                                    (629, 222, (40, 77, 77)), (219, 110, (8, 8, 8)))),
        ('MAROSCN1', '0', '640x480', ((616, 93, (8, 8, 8)), (78, 58, (12, 16, 16)), (620, 303, (4, 4, 4)),
                                    (256, 123, (32, 85, 93)), (268, 200, (16, 16, 16)),
                                    (277, 132, (32, 85, 97)))),
        # DOS suspends the world range limit for the detached sky tree.
        ('TAN_SCN1', '1', '640x480', ((156, 229, (44, 36, 28)), (238, 237, (32, 32, 24)),
                                    # Fixed-point cockpit placement preserves stipple phase across the strut.
                                    (177, 440, (32, 44, 44)), (150, 451, (36, 48, 48)), (124, 470, (36, 48, 48)),
                                    # Rotate the normalized model normal into the cockpit pose.
                                    (253, 80, (40, 52, 52)))),
        ('KIM_SCN1', '0', '640x480', ((434, 359, (56, 40, 40)), (553, 392, (4, 4, 8)))),
        # The Firemoth's lower crossbar and uprights share the native depth sort.
        ('MARYSCN1', '1', '640x480', ((141, 423, (28, 28, 36)), (509, 423, (28, 32, 44)),
                                     (63, 479, (28, 28, 36)), (590, 479, (28, 32, 44)),
                                     # These flat faces share a depth key but have different painter ranks.
                                     (312, 159, (0, 255, 85)))),
        ('BLONSCN1', '1', '640x480', ((18, 101, (32, 85, 93)), (38, 213, (0, 0, 0)), (2, 78, (32, 85, 93)))),
        # The cockpit reuses the current scene's average-depth sort mode.
        ('FUCHSCN1', '1', '640x480', ((224, 37, (28, 36, 44)), (155, 431, (36, 44, 56)),
                                    (90, 87, (0, 227, 0)))),
        # Gold detaches the pedestal, which leaves the sidewalk outside the range exception.
        ('GOLDSCN1', '0', '640x480', ((196, 242, (0, 0, 0)), (288, 242, (12, 16, 12)))),
        # This dome is in the terrain list and still uses the normal limit.
        ('MAR2SCN1', '0', '640x480', ((21, 210, (36, 36, 36)), (18, 216, (36, 36, 36)))),
        # The gunship rotors are coplanar in DOS and use both transparent and opaque texels.
        ('BRONSCN1', '1', '640x480', ((60, 39, (81, 117, 117)), (283, 18, (28, 28, 28)), (528, 193, (28, 28, 28)),
                                     (512, 211, (20, 28, 32)), (513, 211, (20, 28, 32)),
                                     # The gunships use their own affiliation's camouflage slot.
                                     (91, 6, (0, 0, 24)), (173, 81, (0, 0, 24)), (523, 187, (16, 28, 44)),
                                     # Horizontal segments partway down a textured edge consume a row.
                                     (606, 254, (109, 154, 150)), (607, 254, (109, 154, 150)),
                                     # The decorative terrain detail and gunship depths determine the overlap.
                                     (356, 210, (97, 138, 134)), (352, 181, (93, 134, 130)),
                                     (319, 258, (109, 154, 150)))),
        ('JILLSCN1', '1', '640x480', ((409, 214, (24, 36, 48)), (409, 220, (20, 32, 40)), (409, 228, (16, 28, 36)),
                                     (109, 41, (16, 16, 20)), (85, 19, (12, 12, 16)))),
        ('TNJ6SCN1', '1', '640x480', ((45, 157, (20, 36, 40)), (28, 140, (16, 32, 36)))),
        # Viewport clipping rounds the texture edge before advancing its pixel spans.
        ('PINKSCN1', '1', '640x480', ((93, 37, (8, 8, 8)), (176, 81, (0, 0, 0)))),
        ('AQUASCN1', '0', '640x480', ((586, 0, (12, 12, 12)), (572, 4, (12, 12, 12)),
                                     (497, 49, (8, 4, 8)), (561, 81, (20, 16, 20)))),
        # This flat face has a horizontal join below its top row.
        ('CINDSCN1', '1', '320x200', ((159, 66, (0, 255, 85)), (160, 66, (0, 255, 85)))),
        # XGA catches both the textured span edge and its overlap with the shaded terrain.
        ('CINDSCN1', '1', '1024x768', ((349, 388, (12, 16, 20)), (665, 388, (12, 16, 20)),
                                    (355, 389, (4, 4, 8)), (665, 265, (4, 4, 8)), (560, 264, (0, 0, 0)))),
    )
    for mission, clan, size, samples in cases:
        run = c.run(f'_{mission}_{size}', secs=5, throttle=0, mech=None, mission=mission, dos_look=True,
                    size=size, shots=[((tick - 21) / 182, 'opening')],
                    env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': size,
                         'MW2_CLAN': clan, 'SDL_AUDIODRIVER': 'none'})
        width, _, pixels = ppm(run.shots['opening'])
        if mission == 'PLUMSCN1' and 'gpu: OpenGL' in run.out:
            # The scrub sprite's fixed-point U is just below texel 32.
            samples += ((452, 259, (65, 44, 24)), (452, 262, (65, 44, 24)))
        if mission == 'GOLDSCN1' and 'gpu: OpenGL' in run.out:
            # The colour task leaves the rest of the DropShip's mesh Gouraud-shaded.
            samples += ((400, 191, (0, 8, 8)), (401, 192, (0, 4, 4)), (402, 193, (0, 8, 8)))
        for x, y, rgb in samples:
            offset = (y * width + x) * 3
            sample = tuple(pixels[offset:offset + 3])
            c(sample == rgb, '%s matches the DOS surface at (%d, %d)' % (mission, x, y), str(sample))

    # A Falcon Trial floor face exceeds the signed raster range during the glance.
    run = c.run('_falcon_glance', secs=5, throttle=0, mech=None, mission='CINDSCN1', dos_look=True,
                size='640x480', shots=[((tick - 21) / 182, 'floor')],
                hold=[(616 / 182, 756 / 182, 'kp7')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                     'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    width, _, pixels = ppm(run.shots['floor'])
    for x, y, expected in ((333, 259, (8, 12, 12)), (303, 262, (12, 16, 20)), (412, 278, (8, 12, 12))):
        offset = (y * width + x) * 3
        sample = tuple(pixels[offset:offset + 3])
        c(sample == expected, f'Falcon Trial matches the DOS ground texture at ({x}, {y})', str(sample))

    run = c.run('_training_glance', secs=5, throttle=0, mech=None, mission='TNJ1SCN1', dos_look=True,
                size='640x480', shots=[((tick - 21) / 182, 'windows')],
                hold=[(616 / 182, 756 / 182, 'kp7')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                     'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    width, _, pixels = ppm(run.shots['windows'])
    # Integer projection reverses the winding of a narrow face over the sky.
    samples = ((400, 232, (44, 52, 73)),)
    if 'gpu: OpenGL' in run.out:
        samples += ((44, 211, (48, 52, 69)), (62, 225, (44, 52, 73)), (77, 232, (20, 20, 24)))
    for x, y, expected in samples:
        offset = (y * width + x) * 3
        sample = tuple(pixels[offset:offset + 3])
        c(sample == expected, f'Cadet Training draws the native surface at ({x}, {y})', str(sample))

    with open(os.path.join(GTEST, 'MW2SND.CFG'), 'rb') as source:
        snd = bytearray(source.read())
    snd[0x18:0x1c] = bytes(4)
    run = c.run('_terrain_off', secs=5, throttle=0, mech=None, mission='CINDSCN1', dos_look=True,
                size='640x480', shots=[((tick - 21) / 182, 'opening')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                     'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'},
                files={'MW2SND.CFG': bytes(snd)})
    width, _, pixels = ppm(run.shots['opening'])
    for x, y in ((224, 139), (409, 142), (376, 146)):
        offset = (y * width + x) * 3
        sample = tuple(pixels[offset:offset + 3])
        c(sample == (4, 4, 8), f'Falcon Trial uses the DOS roof colour at ({x}, {y}) with terrain textures off',
          str(sample))


@sequence
def dos_iron_piston_boundary_dither(c):
    """The Iron Piston boundary retains the DOS span phase during a glance."""
    tick = 2240
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    run = c.run(secs=tick / 182 + 1.7, throttle=0, mech=None, mission='BLONSCN1', dos_look=True,
                size='640x480', shots=[((tick - 21) / 182, 'wall')],
                keys=[(980 / 182, '5')], hold=[(2044 / 182, 2170 / 182, 'kp7')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                     'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    width, _, pixels = ppm(run.shots['wall'])
    for x, y, shade in ((94, 225, 16), (95, 225, 0), (105, 228, 16), (104, 228, 0)):
        offset = (y * width + x) * 3
        sample = tuple(pixels[offset:offset + 3])
        c(sample == (shade,) * 3, f'Iron Piston matches the DOS dither phase at ({x}, {y})', str(sample))


@sequence
def dos_later_textured_surface_raster(c):
    """Preserve the DOS sort and affine samples while glancing across terrain."""
    tick = 2240
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    cases = (
        ('TNJ1SCN1', (), ((303, 205, (36, 36, 40)), (298, 214, (32, 32, 36)),
                         (263, 220, (24, 28, 36)), (267, 230, (24, 28, 36)))),
        # The native scan converter still paints faces whose corners merge or winding reverses.
        ('PLUMSCN1', ((474, 242, (8, 8, 4)),), ()),
        ('UMBESCN1', ((317, 191, (113, 48, 32)), (311, 199, (125, 48, 32)), (314, 212, (113, 48, 32))),
                     ((8, 228, (125, 36, 24)), (114, 237, (117, 32, 24)))),
    )
    for mission, samples, gl_samples in cases:
        run = c.run('_' + mission, secs=tick / 182 + 1.7, throttle=0, mech=None, mission=mission,
                    dos_look=True, size='640x480', shots=[((tick - 21) / 182, 'terrain')],
                    keys=[(980 / 182, '5')], hold=[(2044 / 182, 2170 / 182, 'kp7')],
                    env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '640x480',
                         'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
        if 'gpu: OpenGL' in run.out:
            samples += gl_samples
        width, _, pixels = ppm(run.shots['terrain'])
        for x, y, expected in samples:
            offset = (y * width + x) * 3
            sample = tuple(pixels[offset:offset + 3])
            c(sample == expected, f'{mission} matches the DOS surface at ({x}, {y})', str(sample))


@sequence
def dos_outline_uses_active_palette(c):
    """The Falcon Trial floor lines use the current DOS palette."""
    tick = 658
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    samples = (
        ('normal', [], 0, (32, 60, 170)),
        ('amplified', [(1.0, 'l')], 1, (0, 48, 215)),
    )
    for name, keys, vision, expected in samples:
        run = c.run(f'_{name}', secs=3.8, throttle=0, mech=None, mission='CIN2SCN1',
                    dos_look=True, size='640x480', keys=keys, shots=[((tick - 21) / 182, 'floor')],
                    env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_CLAN': '1',
                         'MW2_RENDER': '640x480', 'SDL_AUDIODRIVER': 'none'})
        c(run.at(3.5).get('vision') == vision, f'{name} vision is active')
        width, _, pixels = ppm(run.shots['floor'])
        offset = (309 * width + 327) * 3
        colour = tuple(pixels[offset:offset + 3])
        c(colour == expected, f'{name} floor outline takes colour 7 from the DOS palette', str(colour))


@sequence
def dos_opening_ranked_gouraud(c):
    """Check ranked Gouraud edges and terrain tied around moving point lights."""
    tick = 812
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    cases = (
        # The last triangle in this overlap paints the near-left edge.
        ('IRENSCN1', '0', ((1, 350, (0, 0, 0)), (2, 350, (4, 4, 8)))),
        # Armor Veil's narrow terrain spans reach the edge of the sky.
        ('PUCESCN1', '1', ((51, 243, (0, 77, 113)), (540, 250, (0, 81, 121)))),
        # The DropShip's two point lights influence the order of terrain faces.
        ('PINKSCN1', '1', ((341, 16, (36, 4, 12)), (542, 93, (24, 0, 12)))),
        # DOS samples the scrub sprites on integer spans and draws the foreground over them.
        ('PLUMSCN1', '1', ((42, 259, (65, 44, 24)), (245, 270, (65, 44, 24)),
                           (291, 310, (65, 44, 24)), (586, 253, (36, 32, 24)))),
        # An offscreen source triangle cannot paint a scrub sprite at the viewport edge.
        ('TNJ4SCN1', '1', ((0, 252, (56, 44, 32)), (0, 329, (56, 44, 32)))),
    )
    for mission, clan, samples in cases:
        run = c.run(f'_{mission}', secs=5, throttle=0, mech=None, mission=mission, dos_look=True, size='640x480',
                    shots=[((tick - 21) / 182, 'opening')], env={'MW2_TEST_FRAME_TICKS': frames,
                        'MW2_RENDER': '640x480', 'MW2_CLAN': clan, 'SDL_AUDIODRIVER': 'none'})
        width, _, pixels = ppm(run.shots['opening'])
        for x, y, expected in samples:
            offset = (y * width + x) * 3
            sample = tuple(pixels[offset:offset + 3])
            c(sample == expected, f'{mission} matches the DOS span at ({x}, {y})', str(sample))


@sequence
def dos_cadet_collinear_face_order(c):
    """Collinear faces use the DOS fallback normal in the world sort."""
    tick = 812
    run = c.run(secs=5, throttle=0, mech=None, mission='TNJ5SCN1', dos_look=True, size='640x480',
                shots=[((tick - 21) / 182, 'opening')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, tick + 43, 14))),
                     'MW2_RENDER': '640x480', 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none'})
    width, _, pixels = ppm(run.shots['opening'])
    # The distant gun's rejected sphere also affects an equal-depth pair elsewhere.
    for x, y, expected in ((304, 238, (24, 24, 28)), (305, 239, (24, 24, 28)), (298, 313, (8, 8, 12))):
        offset = (y * width + x) * 3
        sample = tuple(pixels[offset:offset + 3])
        c(sample == expected, f'Cadet lesson 5 matches the DOS draw order at ({x}, {y})', str(sample))


@sequence
def falcon_trial_hex_grid_enhancement(c):
    """Hazen Arena's hex grid remains visible with the red world outline in Image Enhancement."""
    r = c.run(secs=2, throttle=0, mission='CINDSCN1', size='640x480', mech=None, dos_look=True, nostart=True,
              shots=[(1.8, 'floor')], env={'MW2_CLAN': '1', 'MW2_VISION': '2',
                                           'MW2_EYE_PITCH': '-55', 'MW2_START': '10000,0,-1600'})
    red = count_px(r.shots['floor'], lambda red, green, blue: (red == 60) & (green == 0) & (blue == 0),
                   (85 / 640, 70 / 480, 550 / 640, 320 / 480))
    c(red > 150, 'the arena floor shows the red hexagon edges', str(red))


@sequence
def fixed_resolution_fits_small_window(c):
    """Fixed-resolution views must retain both sides of the scene in a smaller drawable."""
    for mode, size, dimensions in (('1024x768', '480x360', (480, 360)),
                                   ('320x200', '240x180', (240, 180))):
        r = c.run('_' + mode, secs=0.5, nostart=True, size=size, dos_look=True,
                  env={'MW2_RENDER': mode, 'MW2_TEST_SKY_STILL': '1'})
        path = r.shots['final']
        if not c(os.path.isfile(path), mode + ' frame captured'):
            continue
        w, h, _ = ppm(path)
        c((w, h) == dimensions, mode + ' keeps the drawable size', '%dx%d' % (w, h))
        for label, box in (('left', (0.03, 0.16, 0.20, 0.30)), ('right', (0.80, 0.16, 0.97, 0.30))):
            sky = count_px(path, lambda red, green, blue: (blue > red + 20) & (blue > green + 10), box)
            c(sky > 100, mode + ' shows sky on the ' + label, '%d pixels' % sky)


@sequence
def dos_cockpit_strut_seams(c):
    """DOS look: a cockpit polygon crossing the near plane is drawn as GL clips it (the vertex shader leaves it unexpanded)
    and its fragments must not be cut to the DOS span - the shader had taken "as many corners after clipping as before"
    (m == n) for "not clipped", but a quad with two corners behind the plane keeps four, so those pixels were discarded
    and the sky showed through the joins of the canopy struts as a dotted line (DOSBox YELLSCN1: the struts solid). YELL,
    the Timber Wolf's struts at the top of the view, the torso twisting: no sky pixel between strut pixels"""
    import numpy as np
    for size in ('640x400', '1600x1000'):
        r = c.run('_' + size, secs=UP + 1.5, shots=[(UP + 0.5, 'a'), (UP + 1.4, 'b')], dos_look=True, size=size,
                  hold=[(UP, UP + 1.5, 'period')])
        for k in ('a', 'b'):
            if not os.path.exists(r.shots.get(k, '')):
                c(False, '%s shot %s' % (size, k))
                continue
            w, h, px = ppm(r.shots[k])
            im = np.frombuffer(px, dtype=np.uint8, count=w * h * 3).reshape(h, w, 3)[:h * 30 // 400].astype(np.int32)
            sky = im[:, :, 2] - im[:, :, 0] > 30
            dark = (im.sum(axis=2) < 140) & ~sky
            # A dotted seam is a sky pixel touching both sides of the join.
            holes = np.argwhere(sky[:, 1:-1] & dark[:, :-2] & dark[:, 2:])
            holes[:, 1] += 1
            c(len(holes) == 0, '%s shot %s has no sky through the strut joins' % (size, k),
              '%d pixels, e.g. %s' % (len(holes), holes[:4].tolist()))


@sequence
def star_time_limit_by_edition(c):
    """DOS stamps zero at mission setup. The 3D logic keeps the earlier start at -1 s."""
    for dos, seconds in ((True, 12), (False, 11)):
        look = 'DOS' if dos else 'Enhanced'
        display = {'size': '640x480', 'keys': [(8.5, 'f12')], 'shots': [(12.4, 'timeout')]} if dos else {}
        r = c.run('_' + look, secs=14, nostart=True, dos_look=dos, dump='/0.1',
                  env={'MW2_TEST_TIME_LIMIT': '12'}, **display)
        o = next((s for s in r.states if s.get('outcome') == 4), None)
        c(o is not None and seconds * 1000 <= o['now'] <= seconds * 1000 + 120,
          f'{look}: the 12-second time limit is reached at {seconds} s', str(o and o['now']))
        if dos:
            time_text = count_px(r.shots['timeout'], lambda r, g, b: (r == 0) & (g == 0) & (b == 199),
                                 (59 / 640, 320 / 480, 248 / 640, 347 / 480))
            c(time_text == 389, 'F12 draws the original "Out of time at 00:00:12" footer', str(time_text))


# ---- the port's movie looks (mw2port.cfg videos= / video_fit=; a port presentation option, not original behaviour)
def _movie(d, name, cfg, out=None, frame=300, extra=None):
    """agent VF: a cinematic decoded headless (TEST ONLY MW2_SHELL_MOVIE): its 640x480 frame, the source frame and, with
    out='WxH', the window's picture (MW2_SHELL_MOVIE_SHOT) and the geometry log line; returns (frame, raw, shot, log)"""
    from PIL import Image
    import numpy as np
    os.makedirs(d, exist_ok=True)
    cfgp = os.path.join(d, 'movie.cfg')
    with open(cfgp, 'w') as f:
        f.write('game=%s\n' % GAME)
        f.write(''.join('%s=%s\n' % kv for kv in cfg.items()))
    tag = '_'.join(str(v).replace(':', '') for k, v in cfg.items() if k != 'cd') + '_' + str(out)
    f640, raw, win = (os.path.join(d, '%s_%s.ppm' % (k, tag)) for k in ('frame', 'raw', 'win'))
    e = dict(os.environ, **HEADLESS, MW2_CONFIG=cfgp, MW2_SHELL_MOVIE=name, MW2_SHELL_MOVIE_FRAME=str(frame),
             MW2_SHELL_SHOT=f640, MW2_SHELL_MOVIE_RAW=raw, MW2_SHELL_MOVIE_LOG='1')
    if out:
        e.update(MW2_SHELL_MOVIE_OUT=out, MW2_SHELL_MOVIE_SHOT=win)
    e.update(extra or {})
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    for p in (f640, raw, win):
        if os.path.exists(p):
            os.remove(p)
    r = subprocess.run([shell], env=e, capture_output=True, text=True, timeout=120)
    log = [l for l in r.stderr.splitlines() if l.startswith('movie: ')]
    ld = lambda p: np.array(Image.open(p).convert('RGB')).astype(int) if os.path.exists(p) else None
    return ld(f640), ld(raw), ld(win), (log[-1] if log else '')


def _movie_rect(fit, w, h):
    """the 4:3 picture in a w x h window (4:3: inside, fill: covering, stretch: the window), as movie_fit_rect"""
    if fit == 'stretch':
        return 0, 0, w, h
    by_h = (w * 3 < h * 4) if fit == 'fill' else (w * 3 > h * 4)
    dw, dh = (h * 4 / 3.0, h) if by_h else (w, w * 3 / 4.0)
    dw, dh = max(1, int(dw + 0.5)), max(1, int(dh + 0.5))
    return (w - dw) // 2, (h - dh) // 2, dw, dh


@sequence
def shell_movie_original(c):
    """agent VF: the movie looks' default (videos=original, video_fit=4:3 - also with no setting) is the playback as it
    was: the 640x480 frame is the source frame scaled by x*320/640, y*200/480 (play_cinematic's loop, unchanged - its
    MINTRO frame 300 was checked byte-identical to the base build's), and a window shows it whole-pixel scaled and
    centred (the renderer's 640x480 integer-scale presentation); every look leaves the 640x480 frame alone"""
    import numpy as np
    d = os.path.join(OUT, c.name)
    base = None
    for cfg in ({}, {'videos': 'original', 'video_fit': '4:3'}):
        fr, raw, win, log = _movie(d, 'MINTRO', cfg, '1920x1080')
        if fr is None or raw is None or win is None:
            c(False, 'captured %s' % cfg)
            return
        ys = (np.arange(480) * 200) // 480
        xs = (np.arange(640) * 320) // 640
        c(np.array_equal(fr, raw[ys][:, xs]), 'the 640x480 frame = the source scaled as before %s' % cfg)
        c('look frame640' in log and 'picture 320,60 1280x960' in log, 'the window: the 640x480 frame at 2x, centred %s' % cfg, log)
        exp = np.zeros((1080, 1920, 3), int)
        exp[60:1020, 320:1600] = np.kron(fr, np.ones((2, 2, 1), int))
        c(np.array_equal(win, exp), 'the window picture = the frame whole-pixel scaled %s' % cfg)
        base = fr
    for look in ('smooth', 'scanlines', 'crt', 'crt_curved'):
        fr, _, _, _ = _movie(d, 'MINTRO', {'videos': look})
        c(fr is not None and np.array_equal(fr, base), '%s: the 640x480 frame unchanged' % look)


@sequence
def shell_movie_iso(c):
    """The opening cinematic decodes the same frames from an ISO and from an extracted disc."""
    import numpy as np
    image = os.environ.get('MW2_TEST_CD_ISO')
    if not image:
        c.note('MW2_TEST_CD_ISO unset: skipped')
        return
    d = os.path.join(OUT, c.name)
    _, folder, _, _ = _movie(d, 'MINTRO', {'cd': DISC})
    _, iso, _, _ = _movie(d, 'MINTRO', {'cd': os.path.abspath(image)})
    c(folder is not None and iso is not None and np.array_equal(folder, iso), 'ISO decodes the same opening frame')


@sequence
def shell_movie_looks(c):
    """agent VF: each movie look (smooth / scanlines / crt / crt_curved, src/vidfx.c) draws MINTRO at the window's pixel
    size - a 1920x1080 window, 4:3: the picture 1440x1080 at x 240, black bars - differing from the plain pixels (the
    source scaled to 1440x1080 nearest) but the same picture (mean brightness within 35 %); the curved CRT's corners
    black; the bands drawn on 1 thread or several are the same pixels; the 640x480 menu-art clips (AWORGSTR) keep the
    original frame whatever the look"""
    import numpy as np
    d = os.path.join(OUT, c.name)
    _, raw, _, _ = _movie(d, 'MINTRO', {})
    if raw is None:
        c(False, 'source frame')
        return
    ys = (np.arange(1080) * 200) // 1080
    xs = (np.arange(1440) * 320) // 1440
    plain = raw[ys][:, xs]
    for look in ('smooth', 'scanlines', 'crt', 'crt_curved'):
        _, _, win, log = _movie(d, 'MINTRO', {'videos': look}, '1920x1080')
        if win is None:
            c(False, '%s: captured' % look, log)
            continue
        c(win.shape == (1080, 1920, 3), '%s: 1920x1080' % look, str(win.shape))
        c('picture 240,0 1440x1080' in log and 'look ' + look in log, '%s: the 4:3 picture in the window' % look, log)
        c(win[:, :240].max() == 0 and win[:, 1680:].max() == 0, '%s: black bars' % look)
        pic = win[:, 240:1680]
        diff = np.abs(pic - plain).mean()
        c(diff > 1.0, '%s: differs from the plain pixels' % look, 'mean abs diff %.2f' % diff)
        m0, m1 = plain.mean(), pic.mean()
        c(abs(m1 - m0) < 0.35 * m0, '%s: the same picture (brightness)' % look, '%.1f vs %.1f' % (m1, m0))
        if look == 'scanlines':   # dark gaps between the lines: rows' brightness swings within each source line
            rows = pic.mean((1, 2))
            c(rows.std() > 0.15 * rows.mean(), 'scanlines: line structure', 'row std %.1f mean %.1f' % (rows.std(), rows.mean()))
        if look == 'crt_curved':
            c(pic[:4, :4].max() == 0 and pic[-4:, -4:].max() == 0, 'curved: the corners black')
            _, _, w1, _ = _movie(d, 'MINTRO', {'videos': look}, '1920x1080', extra={'MW2_SHELL_MOVIE_THREADS': '1'})
            _, _, w4, _ = _movie(d, 'MINTRO', {'videos': look}, '1920x1080', extra={'MW2_SHELL_MOVIE_THREADS': '5'})
            c(w1 is not None and w4 is not None and np.array_equal(w1, win) and np.array_equal(w4, win), 'curved: 1 / 5 / the default bands the same')
    fr0, _, _, _ = _movie(d, 'AWORGSTR', {}, frame=5)
    fr1, _, _, log = _movie(d, 'AWORGSTR', {'videos': 'crt', 'video_fit': 'stretch'}, '1920x1080', frame=5)
    c(fr0 is not None and fr1 is not None and np.array_equal(fr0, fr1) and 'look frame640' in log, 'AWORGSTR (640x480 menu art): the original frame', log)


@sequence
def shell_movie_fit(c):
    """agent VF: the movie fits' geometry (video_fit=, movie_fit_rect): 4:3 the largest 4:3 picture inside the window,
    fill the smallest covering it (centred, the rows outside not drawn), stretch the window - for 1920x1080, 3840x2160,
    3600x2260, 1280x960 and a portrait 1080x1920; ORIGINAL with fill / stretch: the source's own pixels in blocks at
    those sizes (nearest), exactly"""
    import numpy as np
    import re
    d = os.path.join(OUT, c.name)
    for w, h in ((1920, 1080), (3840, 2160), (3600, 2260), (1280, 960), (1080, 1920)):
        for fit in ('4:3', 'fill', 'stretch'):
            _, _, win, log = _movie(d, 'MINTRO', {'videos': 'scanlines', 'video_fit': fit}, '%dx%d' % (w, h))
            x, y, dw, dh = _movie_rect(fit, w, h)
            m = re.search(r'picture (-?\d+),(-?\d+) (\d+)x(\d+) rows (\d+)-(\d+)', log)
            got = tuple(int(v) for v in m.groups()) if m else None
            want = (x, y, dw, dh, max(0, -y), min(dh, h - y))
            c(got == want, '%dx%d %s: picture and rows' % (w, h, fit), '%s want %s' % (got, want))
            if win is not None and fit == '4:3' and (x > 0 or y > 0):
                bars = win[:, :x] if x > 0 else win[:y]
                c(bars.max() == 0, '%dx%d 4:3: black bars' % (w, h))
            if win is not None and fit != '4:3':
                c(win[0].max() > 0 or win[-1].max() > 0 or win[:, 0].max() > 0, '%dx%d %s: no bars (the edge rows / columns drawn)' % (w, h, fit))
    for fit in ('fill', 'stretch'):
        _, raw, win, log = _movie(d, 'MINTRO', {'videos': 'original', 'video_fit': fit}, '1920x1080')
        if raw is None or win is None:
            c(False, 'original %s captured' % fit)
            continue
        x, y, dw, dh = _movie_rect(fit, 1920, 1080)
        ys = ((np.arange(1080) - y) * 200) // dh
        xs = ((np.arange(1920) - x) * 320) // dw
        c(np.array_equal(win, raw[ys][:, xs]), 'original %s: the source in blocks' % fit, log)


@sequence
def shell_movie_settings(c):
    """agent VF: the movie settings in Combat Variables (TEST ONLY MW2_CV_EVENTS): OBJECT DENSITY's right part (x 495 on)
    cycles FMV ORIGINAL / SMOOTH / SCANLINES / CRT / CURVED CRT, CHUNKY EXPLOSIONS' right part FMV 4:3 / FILL / STRETCH,
    saved as mw2port.cfg videos= / video_fit= and read back (shown on the screen); the rows' left part still toggles the
    original's OBJECT DENSITY / CHUNKY EXPLOSIONS (MW2SND.CFG +0x20 / +0x24)"""
    import numpy as np
    from PIL import Image
    import struct
    d = os.path.join(OUT, c.name)
    mech2 = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    g = os.path.join(d, 'game')
    if os.path.isdir(g):
        shutil.rmtree(g)
    os.makedirs(g)
    for f in os.listdir(mech2):   # links to MECH2, but our own copies of the files Combat Variables writes
        if f.upper() in ('MW2SND.CFG', 'MW2DIF.CFG'):
            shutil.copy(os.path.join(mech2, f), os.path.join(g, f))
        else:
            os.symlink(os.path.join(mech2, f), os.path.join(g, f))
    cfg, shot = os.path.join(d, 'x.cfg'), os.path.join(d, 'cv.ppm')
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')

    def cv(events):
        e = dict(os.environ, **HEADLESS, MW2_CONFIG=cfg, MW2_BITMAP_TEXT='1', MW2_SHELL_CV='1', MW2_SHELL_SHOT=shot)
        if events is not None:
            e['MW2_CV_EVENTS'] = events
        subprocess.run([shell, g], env=e, capture_output=True, timeout=120)
        vals = {}
        if os.path.exists(cfg):
            for l in open(cfg):
                if '=' in l:
                    k, v = l.strip().split('=', 1)
                    vals[k] = v
        return vals, np.array(Image.open(shot).convert('RGB')).astype(int)

    def snd():
        b = open(os.path.join(g, 'MW2SND.CFG'), 'rb').read()
        return struct.unpack('<i', b[0x20:0x24])[0], struct.unpack('<i', b[0x24:0x28])[0]

    if os.path.exists(cfg):
        os.remove(cfg)
    s0 = snd()
    _, img0 = cv(None)
    v, _ = cv('l 520,338;l 520,338;l 520,358')
    c(v.get('videos') == 'scanlines' and v.get('video_fit') == 'fill', 'two look clicks, one fit click saved', str(v))
    c(snd() == s0, 'the right parts leave OBJECT DENSITY / CHUNKY EXPLOSIONS alone', '%s -> %s' % (s0, snd()))
    _, img1 = cv(None)
    area = (slice(330, 372), slice(495, 634))
    c(np.abs(img1[area] - img0[area]).max() > 0, 'the saved setting read back and shown')
    c(np.array_equal(img1[:, :495], img0[:, :495]), 'the rest of the screen unchanged')
    v, _ = cv('l 520,338;l 520,338;l 520,338;l 520,358;l 520,358')
    c(v.get('videos') == 'original' and v.get('video_fit') == '4:3', 'the cycles wrap (5 looks, 3 fits)', str(v))
    _, img2 = cv(None)
    c(np.array_equal(img2, img0), 'back to the defaults: the screen as at first')
    cv('l 400,338;l 400,358')
    s1 = snd()
    c(s1[0] == (0 if s0[0] else 1) and s1[1] == (0 if s0[1] else 1), 'the left parts toggle the original rows', '%s -> %s' % (s0, s1))



@sequence
def shell_sc55_menu_music(c):
    """agent SC: the Roland SC-55 menu music (Nuked SC-55) without firmware - a stub SC-55mk2 ROM set (zero-filled, the
    right sizes) in MW2_SC55 with MW2_MENU_MUSIC=sc55: the shell chooses the SC-55 (start-up line), plays the screen's
    song from the General MIDI set (MPU401.MDI's +32, table 0x83e14: Instant Action 0x23 -> entry 66) and exits cleanly;
    an empty sc55 folder: not offered - auto's choice (the MT-32 with mt32/, else the GUS) and a note on stderr"""
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    d = os.path.join(OUT, c.name)
    os.makedirs(d, exist_ok=True)
    gd = install_dir(c.name, None)
    with open(os.path.join(d, 'mw2port.cfg'), 'w') as f:
        f.write('game=%s\nedition=enhanced\n' % gd)
    stub, empty = os.path.join(d, 'sc55'), os.path.join(d, 'sc55_empty')
    for x in (stub, empty):
        if os.path.isdir(x):
            shutil.rmtree(x)
        os.makedirs(x)
    for name, size in (('rom1.bin', 0x8000), ('rom2.bin', 0x80000), ('waverom1.bin', 0x200000), ('waverom2.bin', 0x100000),
                       ('rom_sm.bin', 0x1000)):
        with open(os.path.join(stub, name), 'wb') as f:
            f.write(bytes(size))

    def shell_run(sc55):
        e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
        e.update({**HEADLESS, 'MW2_CONFIG': os.path.join(d, 'mw2port.cfg'), 'MW2_SAVE_DIR': gd, 'MW2_SHELL_SCREEN': '7',
                  'MW2_SHELL_CLICKS': '0', 'MW2_SHELL_FRAMES': '60', 'MW2_SHELL_MUSICLOG': '1', 'MW2_SC55': sc55,
                  'MW2_MENU_MUSIC': 'sc55', 'MW2_SHELL_SHOT': os.path.join(d, 'shell.ppm'), 'MW2_SIM': 'echo %s'})
        try:
            # The stub ROM writes emulator diagnostics concurrently with the shell's startup line.
            p = subprocess.run([shell], env=e, cwd=REPO, capture_output=True, timeout=120 * TSCALE)
        except subprocess.TimeoutExpired:
            return None, ''
        return p.returncode, (p.stdout + b'\n' + p.stderr).decode('latin-1')

    rc, out = shell_run(stub)
    with open(os.path.join(d, 'log_stub.txt'), 'w') as f:
        f.write(out)
    c(rc == 0, 'stub ROM set: the shell ran and exited cleanly', 'rc %s' % rc)
    c('menu music Roland SC-55mk2 (ROMs from %s)' % stub in out, 'stub ROM set: the SC-55mk2 chosen',
      '\n'.join(l for l in out.splitlines() if 'menu music' in l))
    ev = re.findall(r'music: start entry (\d+)', out)
    c(ev[:1] == ['66'], 'the General MIDI set: Instant Action 0x23 + 32 - 1 = entry 66', str(ev))
    rc, out = shell_run(empty)
    with open(os.path.join(d, 'log_empty.txt'), 'w') as f:
        f.write(out)
    c(rc == 0 and 'menu music Roland SC-55' not in out and 'menu_music=sc55: its files are not there' in out,
      'no ROMs: the SC-55 not offered', '\n'.join(l for l in out.splitlines() if 'menu' in l))
    shutil.rmtree(stub)
    shutil.rmtree(empty)



@sequence
def shell_menu_music_setting(c):
    """agent SC: Combat Variables' menu music entry (the DIFFICULTY row's right part, x 495 on; TEST ONLY MW2_CV_EVENTS):
    each click the next of AUTO and the devices whose files are here (MT-32 with mt32/, SC-55 with a complete ROM set -
    stub ROMs here, GUS with ultrasnd/), saved as mw2port.cfg menu_music=, and on leaving the screen the device is
    closed and the chosen one opened ("menu music now ..."); without SC-55 ROMs SC-55 is skipped; the row's left part
    still cycles DIFFICULTY (MW2DIF.CFG +5) and the right part leaves it alone"""
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    d = os.path.join(OUT, c.name)
    os.makedirs(d, exist_ok=True)
    gd = install_dir(c.name, None)
    if not os.path.exists(os.path.join(gd, 'mt32')) or not os.path.exists(os.path.join(gd, 'ultrasnd')):
        c.note('no mt32/ and ultrasnd/ in the test game folder: skipped')
        return
    cfg = os.path.join(d, 'mw2port.cfg')
    with open(cfg, 'w') as f:
        f.write('game=%s\nedition=enhanced\n' % gd)
    stub, empty = os.path.join(d, 'sc55'), os.path.join(d, 'sc55_empty')
    for x in (stub, empty):
        if os.path.isdir(x):
            shutil.rmtree(x)
        os.makedirs(x)
    for name, size in (('rom1.bin', 0x8000), ('rom2.bin', 0x80000), ('waverom1.bin', 0x200000), ('waverom2.bin', 0x100000),
                       ('rom_sm.bin', 0x1000)):
        with open(os.path.join(stub, name), 'wb') as f:
            f.write(bytes(size))
    difp = os.path.join(gd, 'MW2DIF.CFG')   # (written by Combat Variables on leaving)

    def dif():
        return open(difp, 'rb').read()[5] if os.path.exists(difp) else None

    def cv(events, sc55):
        e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
        e.update({**HEADLESS, 'MW2_CONFIG': cfg, 'MW2_SAVE_DIR': gd, 'MW2_SHELL_CV': '1', 'MW2_CV_EVENTS': events,
                  'MW2_SC55': sc55, 'MW2_SHELL_SHOT': os.path.join(d, 'cv.ppm')})
        p = subprocess.run([shell, gd], env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120 * TSCALE)
        out = p.stdout.decode('latin-1')
        vals = dict(l.strip().split('=', 1) for l in open(cfg) if '=' in l)
        now = re.findall(r'menu music now (Roland MT-32|Roland SC-55mk2|Gravis UltraSound)', out)
        return vals.get('menu_music'), now[-1] if now else None, p.returncode

    dif0 = None
    for want, dev in (('mt32', 'Roland MT-32'), ('sc55', 'Roland SC-55mk2'), ('gus', 'Gravis UltraSound'), ('auto', 'Roland MT-32')):
        mm, now, rc = cv('l 520,200', stub)
        c(rc == 0 and mm == want and now == dev, 'one click: menu_music=%s, %s opened' % (want, dev), '%s %s rc %s' % (mm, now, rc))
        dif0 = dif() if dif0 is None else dif0
        c(dif() == dif0, 'the right part leaves DIFFICULTY alone', '%s -> %s' % (dif0, dif()))
    mm, now, rc = cv('l 520,200;l 520,200', empty)
    c(mm == 'gus' and now == 'Gravis UltraSound', 'no SC-55 ROMs: AUTO -> MT-32 -> GUS (SC-55 skipped)', '%s %s' % (mm, now))
    mm, now, rc = cv('l 400,200', empty)
    c(mm == 'gus' and now is None and dif() == (dif0 + 1) % 3,
      'the left part still cycles DIFFICULTY; the device unchanged (not reopened)', '%s %s' % (mm, now))
    shutil.rmtree(stub)
    shutil.rmtree(empty)


@sequence
def shell_no_collision_damage(c):
    """The negative label reports the inverse of the original save byte after each click."""
    from PIL import Image

    gd, cfg = _shell_game(c)
    path = os.path.join(gd, 'MW2DIF.CFG')
    with open(path, 'wb') as f:
        f.write(bytes([1, 0, 1, 1, 1, 1, 0, 0]))  # Unlimited Ammo On, Invulnerability Off
    out = os.path.join(OUT, c.name, 'combat.ppm')
    env = _shell_env(os.path.dirname(out), MW2_CONFIG=cfg, MW2_BITMAP_TEXT=1, MW2_SHELL_CV=1,
                     MW2_SHELL_SHOT=out, MW2_CV_EVENTS='l 410,456')
    for value, reference in ((0, 436), (1, 416)):
        run = subprocess.run([os.path.join(REPO, 'mw2shell'), gd], cwd=REPO, env=env, capture_output=True, timeout=30 * TSCALE)
        with open(path, 'rb') as f:
            dif = f.read()
        c(run.returncode == 0 and dif[3] == value, 'the toggle saves collision damage = %d' % value)
        with Image.open(out) as image:
            def text_at(y):
                return image.crop((393, y, 452, y + 16)).tobytes()
            c(text_at(456) == text_at(reference), 'the No Collision Damage text shows %s' % ('Off' if value else 'On'))


@sequence
def shell_volume_previews(c):
    """Combat Variables plays DATABASE 0x66 at the adjusted row's gain for moves of at least ten pixels."""
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    game = install_dir(c.name, None)
    work = os.path.join(OUT, c.name)
    config = os.path.join(game, 'MW2SND.CFG')
    audio = bytearray(60)
    struct.pack_into('<IIII', audio, 4, 65536, 65536, 65536, 0x0d)
    with open(config, 'wb') as f:
        f.write(audio)
    env = _shell_env(work, MW2_SHELL_CV=1, MW2_SHELL_SHOT=os.path.join(work, 'volume.ppm'), MW2_SFX_LOG=1,
                     MW2_CV_EVENTS='l 475,128;m 480,128;m 510,128;u;m 599,128;l 414,152;u;l 382,176;u')
    run = subprocess.run([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30 * TSCALE)
    log = run.stdout.decode('latin-1')
    with open(os.path.join(work, 'audio.log'), 'w') as f:
        f.write(log)
    volumes = re.findall(r'SFXLOG -1.000 pcm 5886 vol (\d+\.\d+)', log)
    c(run.returncode == 0 and volumes == ['0.19', '0.24', '0.09', '0.05'],
      'a qualifying click or drag previews the row at its own gain', str(volumes))
    with open(config, 'rb') as f:
        settings = struct.unpack_from('<IIII', f.read(), 4)
    c(settings == (16384, 8192, 40960, 0x0f), 'the menu saves all gains and sets the voice enable bit', str(settings))
    env['MW2_CV_EVENTS'] = 'l 350,176;u'
    run = subprocess.run([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30 * TSCALE)
    with open(config, 'rb') as f:
        settings = struct.unpack_from('<IIII', f.read(), 4)
    c(run.returncode == 0 and settings == (16384, 0, 40960, 0x0d),
      'setting Voice to zero clears only its enable bit', str(settings))


@sequence
def shell_voice_volume(c):
    """Windows 95 title narration uses Voice volume and a muted cue does not delay the ambience."""
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    with open(os.path.join(GTEST, 'DATABASE.MW2'), 'rb') as f:
        if struct.unpack('<I', f.read(4))[0] < 0x68:
            c.note('Windows 95 title narration absent from this install: skipped')
            return
    for name, effects, voice in (('effects_muted', 0, 16384), ('voice_muted', 65536, 0)):
        sub = c.name + '_' + name
        game = install_dir(sub, None)
        work = os.path.join(OUT, sub)
        audio = bytearray(60)
        struct.pack_into('<III', audio, 4, effects, voice, 65536)
        with open(os.path.join(game, 'MW2SND.CFG'), 'wb') as f:
            f.write(audio)
        env = _shell_env(work, MW2_NO_INTRO=1, MW2_SHELL_NOREG=1, MW2_SHELL_SCREEN=8, MW2_SFX_LOG=1)
        with subprocess.Popen([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as p:
            try:
                out = p.communicate(timeout=2 * TSCALE)[0]
            except subprocess.TimeoutExpired:
                p.terminate()
                out = p.communicate(timeout=5)[0]
        log = out.decode('latin-1')
        with open(os.path.join(work, 'audio.log'), 'w') as f:
            f.write(log)
        if voice:
            c('pcm 28356 vol 0.24 voice' in log, 'narration plays at quarter Voice gain with Effects muted', log[-750:])
        else:
            c('pcm 28356' not in log and 'pcm 38861 vol 0.24' in log,
              'muting Voice skips the narration and starts the ambience immediately', log[-750:])


@sequence
def dos_shell_audio(c):
    """DOS title and Archive loops start at volume 5. The Falcon hall plays both door transitions."""
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.exists(shell):
        c.note('mw2shell not built: skipped')
        return
    disc = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    work = os.path.join(OUT, c.name)
    game = os.path.join(work, 'dos')
    os.makedirs(game, exist_ok=True)
    for name in ('DATABASE.MW2', 'MW2.PRJ', 'ARCHWO.MW2', 'ARCHJF.MW2'):
        target = os.path.join(game, name)
        if not os.path.exists(target):
            os.symlink(os.path.join(disc, name), target)
    audio = bytearray(60)
    struct.pack_into('<III', audio, 4, 65536, 65536, 65536)
    with open(os.path.join(game, 'MW2SND.CFG'), 'wb') as f:
        f.write(audio)

    def play(name, screen, **kwargs):
        env = _shell_env(work, MW2_SHELL_SCREEN=screen, MW2_SHELL_FRAMES=3, MW2_SFX_LOG=1,
                         MW2_SHELL_SHOT=os.path.join(work, name + '.ppm'), **kwargs)
        run = subprocess.run([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30 * TSCALE)
        log = run.stdout.decode('latin-1')
        c(run.returncode == 0, name + ' opens', log[-500:])
        return re.findall(r'SFXLOG -1.000 pcm (\d+) vol (\d+\.\d+)', log)

    title = play('title', 8)
    c(('38861', '0.04') in title, 'DOS title ambience starts at volume 5', str(title))
    for clan in (0, 1):
        model = play('model-%d' % clan, 5, MW2_SHELL_CLAN=clan, MW2_ARCH_PAGE='33,0',
                     MW2_ARCH_FROM='0,0', MW2_ARCH_BACK=1)
        c(model.count(('8960', '0.04')) == 1, 'model starts once before returning to the index', str(model))
        index = play('index-%d' % clan, 5, MW2_SHELL_CLAN=clan, MW2_ARCH_PAGE='0,0')
        c(all(sample != '8960' for sample, _ in index), 'index leaves the model loop silent', str(index))

    smk = os.path.join(game, 'SMK')
    if not os.path.exists(smk):
        if os.path.islink(smk):
            os.unlink(smk)
        source = os.path.join(disc, 'SMK')
        if not os.path.isdir(source):
            source = os.path.join(GAME, 'cd', 'SMK')
        os.symlink(source, smk)
    env = _shell_env(work, MW2_NO_INTRO=1, MW2_SFX_LOG=1, MW2_SHELL_NOREG=1, MW2_SHELL_SCREEN=1,
                     MW2_SHELL_CLAN=1, MW2_SHELL_FROM=12, MW2_SHELL_PUSH='900:110,220')
    env.pop('MW2_SHELL_SHOT', None)
    with subprocess.Popen([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            output, _ = proc.communicate(timeout=4 * TSCALE)
        except subprocess.TimeoutExpired:
            proc.kill()
            output, _ = proc.communicate()
    samples = [int(s) for s in re.findall(rb'SFXLOG -1.000 pcm (\d+) vol', output)]
    door_and_training = [s for s in samples if s in (13296, 50880)]
    c(door_and_training == [13296, 13296, 50880],
      'opening and closing each play once, then Cadet Training ambience starts', str(samples))

    registry = bytearray(1200)
    struct.pack_into('<5i', registry, 600, 1, 1, 1, 0, 0)
    registry[640:645] = b'Test\0'
    with open(os.path.join(game, 'MW2REG.CFG'), 'wb') as f:
        f.write(registry)
    env.pop('MW2_SHELL_FROM')
    env['MW2_SHELL_PUSH'] = '350:560,200;2500:50,220'
    with subprocess.Popen([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            output, _ = proc.communicate(timeout=4 * TSCALE)
        except subprocess.TimeoutExpired:
            proc.terminate()
            output, _ = proc.communicate(timeout=5 * TSCALE)
    samples = [int(s) for s in re.findall(rb'SFXLOG -1.000 pcm (\d+) vol', output)]
    transitions = [s for s in samples if s in (13296, 17728)]
    c(transitions == [13296, 17728, 17728, 13296],
      'Ready Room entry and exit each play between the hall door clips', str(samples))

    for clan, mission in ((0, 'TNW1SCN1'), (1, 'TNJ1SCN1')):
        training = dict(env, MW2_SHELL_SCREEN='14', MW2_SHELL_CLAN=str(clan),
                        MW2_SHELL_PUSH='4800:520,25', MW2_SIM='echo TRAINING_SIM %s',
                        MW2_NO_LOADING='1')
        with subprocess.Popen([shell, game], env=training, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
            try:
                output, _ = proc.communicate(timeout=8 * TSCALE)
            except subprocess.TimeoutExpired:
                proc.kill()
                output, _ = proc.communicate()
        door = output.find(b'SFXLOG -1.000 pcm 24252 vol')
        launch = output.find(('TRAINING_SIM ' + mission).encode())
        c(0 <= door < launch, mission + ' plays the training door sound before starting the simulation',
          output.decode('latin-1')[-750:])


@sequence
def falcon_ready_room_open_frame(c):
    """The Ready Room retains the original chair-down, glass-open pixels."""
    d = os.path.join(OUT, c.name)
    game = os.path.join(d, 'game')
    os.makedirs(game, exist_ok=True)
    disc = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    for name, source in (('DATABASE.MW2', disc), ('MW2.PRJ', disc),
                         ('SMK', os.path.join(GAME, 'cd'))):
        target = os.path.join(game, name)
        if not os.path.lexists(target):
            os.symlink(os.path.join(source, name), target)
    registry = bytearray(1200)
    struct.pack_into('<5i', registry, 600, 1, 1, 1, 0, 0)
    registry[640:645] = b'Test\0'
    with open(os.path.join(game, 'MW2REG.CFG'), 'wb') as f:
        f.write(registry)
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    for origin in (1, 13):
        shot = os.path.join(d, 'ready-%d.ppm' % origin)
        env = _shell_env(d, MW2_SHELL_CLAN=1, MW2_SHELL_SCREEN=11, MW2_SHELL_FROM=origin,
                         MW2_SHELL_FRAMES=5, MW2_SHELL_SHOT=shot)
        subprocess.run([shell, game], env=env, check=True, capture_output=True, timeout=20 * TSCALE)
        width, _, pixels = ppm(shot)
        # Samples from the last frame of the retail AJFV8TRD animation.
        expected = {(41, 188): (65, 65, 69), (41, 218): (40, 40, 48), (36, 318): (52, 81, 65)}
        actual = {p: tuple(pixels[(p[1] * width + p[0]) * 3:][:3]) for p in expected}
        c(actual == expected, 'the glass stays open on room entry and after Star Config', str(actual))


@sequence
def ready_room_mech_lab_animation(c):
    """Both Ready Rooms play the opening grid once and then repeat the second clip."""
    from PIL import Image
    d = os.path.join(OUT, c.name)
    game = os.path.join(d, 'game')
    os.makedirs(game, exist_ok=True)
    disc = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    for name, source in (('DATABASE.MW2', disc), ('MW2.PRJ', disc), ('SMK', DISC)):
        target = os.path.join(game, name)
        if not os.path.lexists(target):
            os.symlink(os.path.join(source, name), target)
    registry = bytearray(1200)
    for base in (0, 600):
        struct.pack_into('<5i', registry, base, 1, 1, 1, 0, 0)
        registry[base + 40:base + 45] = b'Test\0'
    with open(os.path.join(game, 'MW2REG.CFG'), 'wb') as f:
        f.write(registry)
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.isfile(shell):
        c.note('mw2shell not built: skipped')
        return
    for clan, loop_length, box in ((0, 16, (303, 329, 575, 445)), (1, 14, (277, 341, 549, 441))):
        images = []
        for frame in (1, 13, 14, 13 + loop_length):
            path = os.path.join(d, f'grid-{clan}-{frame}.ppm')
            env = _shell_env(d, MW2_SHELL_CLAN=clan, MW2_SHELL_SCREEN=11,
                             MW2_SHELL_FRAMES=frame, MW2_SHELL_SHOT=path)
            subprocess.run([shell, game], env=env, check=True, capture_output=True, timeout=20 * TSCALE)
            with Image.open(path) as image:
                images.append(image.crop(box).tobytes())
        c(images[0] != images[1] and images[1] != images[2] and images[1] == images[3],
          f'clan {clan}: opening transitions to a moving, repeating Mech Lab grid')


@sequence
def lab_creates_numbered_copies_and_moves_weapon_selection(c):
    """Save distinct copies, keep weapon selection usable and serialize edited critical slots."""
    d = os.path.join(OUT, c.name)
    os.makedirs(d, exist_ok=True)
    game = os.path.join(tempfile.mkdtemp(prefix='run-', dir=d), 'game-data-with-a-long-absolute-path', 'install')
    mek_dir = os.path.join(game, 'mek')
    os.makedirs(mek_dir, exist_ok=True)
    disc = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    for name, source in (('DATABASE.MW2', disc), ('MW2.PRJ', disc), ('SMK', DISC)):
        target = os.path.join(game, name)
        if not os.path.lexists(target):
            os.symlink(os.path.join(source, name), target)
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    if not os.path.isfile(shell):
        c.note('mw2shell not built: skipped')
        return

    def edit(source, clicks, shot, page=0):
        env = _shell_env(d, MW2_SHELL_LAB_EDIT=source, MW2_SHELL_FRAMES=5, MW2_LAB_PAGE=page,
                         MW2_LAB_CLICKS=clicks, MW2_SHELL_SHOT=os.path.join(d, shot + '.ppm'))
        subprocess.run([shell, game], env=env, check=True, capture_output=True, timeout=20 * TSCALE)

    previous = {}
    for source, clicks, variant_id in (
            ('mdg00std', '65,429', 'mdg00usr'), ('mdg00std', '65,429', 'mdg01usr'),
            ('mdg00usr', '229,101;230,223;230,223;65,429', 'mdg02usr'),
            ('tbr00std', '65,429', 'tbr00usr')):
        edit(source, clicks, f'lab-{variant_id}', page=7)
        for path, data in previous.items():
            with open(path, 'rb') as f:
                c(f.read() == data, f'{os.path.basename(path)} is preserved when customizing {source}')
        variant = os.path.join(mek_dir, f'{variant_id}.mek')
        if not c(os.path.isfile(variant), f'customizing {source} creates {variant_id}.mek'):
            return
        with open(variant, 'rb') as f:
            previous[variant] = f.read()
    source, copy = (previous[os.path.join(mek_dir, name + '.mek')] for name in ('mdg00usr', 'mdg02usr'))
    c(struct.unpack_from('<I', copy, 16)[0] == struct.unpack_from('<I', source, 16)[0] - 2,
      'a second Delete Weapon click removes the newly selected top weapon')

    clicks = (
        '20,185;229,101;230,223;230,223;'  # free mass by removing both large lasers
        '45,266;321,298;237,193;242,306;453,90;'  # move the torso Endo Steel into the right arm
        '45,155;453,124;45,266;321,298;453,90;'  # place the jump jet in the freed torso slot
        '45,188;453,364;240,210;45,266;242,306;453,90;453,90;65,429'
    )
    edit('tbr00std', clicks, 'lab-critical-slots')
    variant = os.path.join(mek_dir, 'tbr01usr.mek')
    if not c(os.path.isfile(variant), 'save the Timber Wolf after assigning all criticals'):
        return
    with open(variant, 'rb') as f:
        fitted = f.read()
    c(struct.unpack_from('<I', fitted, 8)[0] == 1, 'the saved Timber Wolf has one jump jet')
    torso = struct.unpack_from('<12H', fitted, 24 + 2 * 40 + 12)
    arm = struct.unpack_from('<12H', fitted, 24 + 4 * 40 + 12)
    c(torso[10] == 7001 and arm[4] == 8002, 'the jet replaces the moved Endo Steel in the torso')
    c(arm[7:9] == (301, 10301), 'the LRM 5 and its automatically added ammo use separate arm slots')
    c(struct.unpack_from('<ii', fitted, len(fitted) - 58) == (10301, 301),
      'the additional ammo bin remains linked to the new LRM 5')
    split = bytearray(fitted)

    clicks = (
        '552,100;45,266;'  # switch to a standard engine to free two slots in each side torso
        '275,298;237,127;453,90;361,298;237,105;453,90;'  # put a critical into each torso's first slot
        '45,112;552,100;45,266;242,306;453,90;453,90;100,433'  # refit the XL, reassign the two criticals to the arm
    )
    edit('tbr01usr', clicks, 'lab-xl-conversion')
    variant = os.path.join(mek_dir, 'tbr02usr.mek')
    if c(os.path.isfile(variant), 'save after reinstalling the XL engine'):
        with open(variant, 'rb') as f:
            fitted = f.read()
        for loc in (1, 3):
            c(struct.unpack_from('<2H', fitted, 24 + loc * 40 + 12) == (5850, 5850),
              'the XL occupies the first two slots of torso %d' % loc)
        arm = struct.unpack_from('<12H', fitted, 24 + 4 * 40 + 12)
        c(arm[9:11] == (9004, 8001), 'the left-torso critical is queued before the right-torso critical')

    # Model a pre-existing standard-engine save with one LRM critical split off into the arm.
    for loc, slots in ((1, {0: 2, 1: 0, 6: 0, 7: 0}), (3, {0: 0, 1: 0}), (4, {9: 2})):
        for slot, item in slots.items():
            struct.pack_into('<H', split, 24 + loc * 40 + 12 + slot * 2, item)
    with open(os.path.join(mek_dir, 'tbr03usr.mek'), 'wb') as f:
        f.write(split)
    edit('tbr03usr', '552,100;45,266;275,298;453,90;100,433', 'lab-xl-split-weapon')
    variant = os.path.join(mek_dir, 'tbr04usr.mek')
    if c(os.path.isfile(variant), 'save after the XL engine displaces a split weapon'):
        with open(variant, 'rb') as f:
            fitted = f.read()
        right_torso = struct.unpack_from('<12H', fitted, 24 + 40 + 12)
        arm = struct.unpack_from('<12H', fitted, 24 + 4 * 40 + 12)
        c(right_torso[6:10] == (2, 2, 2, 2) and arm[9] == 0,
          'assigning the displaced weapon moves all four criticals back into the torso')

    edit('tbr01usr', '45,188;453,364;232,91;235,211;45,200;230,223;45,266;242,306;453,90;100,433',
         'lab-weapon-selection')
    variant = os.path.join(mek_dir, 'tbr05usr.mek')
    if c(os.path.isfile(variant), 'save after adding a weapon from the fitted selection'):
        with open(variant, 'rb') as f:
            fitted = f.read()
        c(struct.unpack_from('<IH', fitted, 16) == (10, 5),
          'entering Ammo clears the selection and Delete Weapon leaves the ten weapons intact')
        arm = struct.unpack_from('<12H', fitted, 24 + 4 * 40 + 12)
        c(arm[9] == 2303, 'Add Weapon copies the selected medium laser type instead of the old catalog LRM')

    edit('tbr01usr',
         '45,146;' + '450,134;' * 42 + '45,188;454,364;235,211;45,146;' + '450,146;' * 42 +
         '45,266;242,306;453,90;453,90;100,433', 'lab-critical-pool-capacity')
    variant = os.path.join(mek_dir, 'tbr06usr.mek')
    if c(os.path.isfile(variant), 'save after fitting the weapon added while 42 double sinks were pending'):
        with open(variant, 'rb') as f:
            fitted = f.read()
        c(struct.unpack_from('<IH', fitted, 16) == (10, 6),
          '42 double sinks leave room for another pending weapon and ammo bin')
        arm = struct.unpack_from('<12H', fitted, 24 + 4 * 40 + 12)
        c(arm[9:11] == (302, 10302), 'the second LRM 5 and its ammo can be assigned after removing the extra sinks')


@sequence
def lab_delete_variant_confirms_and_reuses_number(c):
    """No preserves the design. Yes advances to the next variant and the next save fills the gap."""
    from pathlib import Path
    d = Path(OUT) / c.name
    d.mkdir(parents=True, exist_ok=True)
    game = Path(tempfile.mkdtemp(prefix='game-', dir=d))
    mek_dir = game / 'MEK'
    mek_dir.mkdir()
    disc = Path(GAME).parent / 'MECH2'
    for name, source in (('DATABASE.MW2', disc), ('MW2.PRJ', disc), ('SMK', Path(DISC))):
        (game / name).symlink_to(source / name)
    shell = Path(REPO) / 'mw2shell'
    if not shell.is_file():
        c.note('mw2shell not built: skipped')
        return

    for name, clicks in (('primary', '100,433'), ('edited', '45,188;229,101;230,223;230,223;100,433')):
        env = _shell_env(str(d), MW2_SHELL_LAB_EDIT='tbr00std', MW2_SHELL_FRAMES=3,
                         MW2_LAB_CLICKS=clicks, MW2_SHELL_SHOT=d / (name + '.ppm'))
        subprocess.run([shell, game], env=env, check=True, capture_output=True, timeout=20 * TSCALE)
    first = mek_dir / 'tbr00usr.mek'
    second = mek_dir / 'tbr01usr.mek'
    previous = second.read_bytes()
    c(first.read_bytes()[:-50] != previous[:-50], 'the two variants start with different weapons')
    clicks = (
        '250:250,448;450:541,456;650:350,277;700:350,277,up;'  # cancel deletion of #2
        '900:250,448;1100:541,456;1300:290,276;1350:290,276,up;'  # delete #1
        '1550:100,433;1900:100,433'  # customize the next variant and save as #1
    )
    env = _shell_env(str(d), SDL_RENDER_DRIVER='software', MW2_NO_INTRO=1, MW2_SHELL_SCREEN=9,
                     MW2_SHELL_CLAN=0, MW2_SHELL_FROM=11, MW2_SHELL_PUSH=clicks)
    with subprocess.Popen([shell, game], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            output, _ = proc.communicate(timeout=3.5 * TSCALE)
        except subprocess.TimeoutExpired:
            proc.kill()
            output, _ = proc.communicate()
    c(second.is_file() and second.read_bytes() == previous, 'No leaves the second variant intact', output[-400:])
    c(first.is_file() and first.read_bytes()[:-50] == previous[:-50],
      'saving after deletion copies the selected next variant into the freed number', output[-400:])


@sequence
def lab_heat_sinks_round_on_reload(c):
    """The DOS editor saves the count rounded from the signed heat-sink mass."""
    from pathlib import Path
    d = Path(OUT) / c.name
    d.mkdir(parents=True, exist_ok=True)
    game = Path(tempfile.mkdtemp(prefix='game-', dir=d))
    mek_dir = game / 'MEK'
    mek_dir.mkdir()
    disc = Path(GAME).parent / 'MECH2'
    for name, source in (('DATABASE.MW2', disc), ('MW2.PRJ', disc), ('SMK', Path(DISC))):
        (game / name).symlink_to(source / name)
    shell = Path(REPO) / 'mw2shell'
    if not shell.is_file():
        c.note('mw2shell not built: skipped')
        return

    def edit(loadout, clicks):
        env = _shell_env(str(d), MW2_SHELL_LAB_EDIT=loadout, MW2_SHELL_FRAMES=3,
                         MW2_LAB_CLICKS=clicks, MW2_SHELL_SHOT=d / (loadout + '.ppm'))
        subprocess.run([shell, game], env=env, check=True, capture_output=True, timeout=20 * TSCALE)

    edit('tbr00std', '45,145;555,100;45,266;397,306;453,90;100,433')
    first = mek_dir / 'tbr00usr.mek'
    if not c(first.is_file(), 'save the Timber Wolf after converting it to single sinks'):
        return
    original = first.read_bytes()
    c(struct.unpack_from('<I', original, 12)[0] == 16, 'the first save contains 16 dissipation points')
    left_arm = struct.unpack_from('<12H', original, 24 + 5 * 40 + 12)
    c(left_arm.count(6001) == 1, 'the external single sink uses one critical slot')
    edit('tbr00usr', '100,433')
    second = mek_dir / 'tbr01usr.mek'
    if c(second.is_file(), 'resave the reopened Timber Wolf'):
        reopened = second.read_bytes()
        c(struct.unpack_from('<I', reopened, 12)[0] == 18, 'DOS reloads this file as nine double sinks')


@sequence
def lab_armor_add_updates_mass_and_saves(c):
    """Armor Add buys a half-ton and arrows allocate or move existing points."""
    from pathlib import Path
    from PIL import Image
    d = Path(OUT) / c.name
    game = d / 'game'
    mek_dir = game / 'mek'
    mek_dir.mkdir(parents=True, exist_ok=True)
    disc = Path(GAME).parent / 'MECH2'
    for name, source in (('DATABASE.MW2', disc), ('MW2.PRJ', disc), ('SMK', Path(DISC))):
        target = game / name
        if not target.is_symlink():
            target.symlink_to(source / name)
    shell = Path(REPO) / 'mw2shell'
    if not shell.is_file():
        c.note('mw2shell not built: skipped')
        return

    def edit(name, loadout='mdg00std', clicks='', location=4):
        path = d / (name + '.ppm')
        env = _shell_env(str(d), MW2_SHELL_LAB_EDIT=loadout, MW2_LAB_LOC=location, MW2_LAB_PAGE=6,
                         MW2_SHELL_FRAMES=3, MW2_SHELL_SHOT=path, MW2_LAB_CLICKS=clicks)
        subprocess.run([shell, game], env=env, check=True, capture_output=True, timeout=20 * TSCALE)
        with Image.open(path) as frame:
            return frame.crop((544, 108, 620, 119)).tobytes(), frame.crop((98, 229, 145, 240)).tobytes()

    before = edit('before')
    blocked = edit('no-unallocated-points', clicks='551,168')
    c(blocked == before, 'an arm arrow cannot buy armor when all points are allocated')
    added = edit('added', clicks='450,145;551,168')
    c(all(a != b for a, b in zip(before, added)), 'Armor Add updates armor mass and used mass')
    edit('save', clicks='450,145;551,168;20,185;229,86;230,223;65,429')
    variant = mek_dir / 'mdg00usr.mek'
    if c(variant.is_file(), 'save the modified Mad Dog'):
        armor = struct.unpack_from('<I', variant.read_bytes(), 24 + 4 * 40)[0]
        c(armor == 17, 'the extra armor point is saved', str(armor))
        reloaded = edit('reload', 'mdg00usr', clicks='551,168;65,429')
        after_deletion = edit('after-deletion', clicks='20,185;229,86;230,223;45,175')
        c(reloaded == after_deletion, 'reloading restores the original rounded armor and total mass')
        copy = mek_dir / 'mdg01usr.mek'
        if c(copy.is_file(), 'the reloaded design can be saved as a new copy'):
            armor = struct.unpack_from('<I', copy.read_bytes(), 24 + 4 * 40)[0]
            c(armor == 17, 'the reload starts with exactly the fitted points and no unused allowance', str(armor))

    edit('armor-list-click', 'tbr00std', clicks='231,114;551,168;65,429', location=0)
    list_variant = mek_dir / 'tbr00usr.mek'
    if c(list_variant.is_file(), 'save after clicking the Center Torso list row'):
        front, rear = struct.unpack_from('<II', list_variant.read_bytes(), 24 + 2 * 40)
        c((front, rear) == (36, 9), 'the list row leaves the current armor location selected', str((front, rear)))

    edit('torso-transfer', 'tbr00std', clicks='321,298;551,168;65,429', location=0)
    torso_variant = mek_dir / 'tbr01usr.mek'
    if c(torso_variant.is_file(), 'the Timber Wolf saves without buying another half-ton'):
        front, rear = struct.unpack_from('<II', torso_variant.read_bytes(), 24 + 2 * 40)
        c((front, rear) == (37, 8), 'selecting on the diagram allows a point to transfer from the opposite face',
          str((front, rear)))


@sequence
def register_shows_retired_pilot(c):
    """Winning the final trial changes the Register's mission label to RETIRED."""
    d = os.path.join(OUT, c.name)
    disc = os.path.join(os.path.dirname(GAME.rstrip('/')), 'MECH2')
    shell = os.path.join(os.path.dirname(GLVIEW), 'mw2shell')
    for clan in (0, 1):
        game = os.path.join(d, 'clan-%d' % clan)
        os.makedirs(game, exist_ok=True)
        for name in ('DATABASE.MW2', 'MW2.PRJ'):
            target = os.path.join(game, name)
            if not os.path.lexists(target):
                os.symlink(os.path.join(disc, name), target)
        registry = bytearray(1200)
        pilot = 600 * clan
        struct.pack_into('<6i', registry, pilot, 1, 1, clan, 15, 3, 1500)
        registry[pilot + 40:pilot + 45] = b'Test\0'
        result = bytearray(0x9d4)
        struct.pack_into('<10I', result, 0, 0x4d32574d, 1, 0, 18, 2, 1, 1, 0, 8, 1)
        for name, data in (('MW2REG.CFG', registry), ('MW2MSN.CFG', result),
                           ('MW2CAR.CFG', bytes(80)), ('MW2DIF.CFG', bytes((0, 0, 1, 1, 1, 1, 0, 0)))):
            with open(os.path.join(game, name), 'wb') as f:
                f.write(data)

        def screen(number, **extra):
            env = _shell_env(game, MW2_SHELL_CLAN=clan, MW2_SHELL_SCREEN=number,
                             MW2_SHELL_FRAMES=2, MW2_SHELL_SHOT=os.path.join(d, 'register.ppm'), **extra)
            return subprocess.run([shell, game], env=env, check=True, capture_output=True, text=True,
                                  timeout=20 * TSCALE).stdout

        c('register mission TRIAL 4' in screen(12, MW2_SHELL_ROSTER_TRACE=1),
          'the active pilot lists the final trial before winning it')
        screen(3, MW2_SHELL_AFTERMATH=1)
        with open(os.path.join(game, 'MW2REG.CFG'), 'rb') as f:
            saved_rank, = struct.unpack_from('<i', f.read(), pilot + 12)
        c(saved_rank == 16, 'winning the final trial is saved', str(saved_rank))
        c('register mission RETIRED' in screen(12, MW2_SHELL_ROSTER_TRACE=1),
          'the Register displays RETIRED after the final win')


@sequence
def external_orbit_tracks_the_rendered_gait(c):
    """The camera bobs with a running mech and stays anchored to its current pose."""
    run = c.run(secs=16, throttle=1, twist=0, mission='CYANSCN1', dos_look=True,
                keys=[(1, 'c')], dump='/0.04', nostart=True,
                env={'MW2_TEST_FPS': '24', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_ORBIT_POSE': '1'})
    running = [s for s in run.span(7, 16) if s['camode'] == 1 and s['kmh'] > 45 and 'orbit_eye_y' in s]
    if not c(len(running) > 100, 'capture the mech running in the external camera', str(len(running))):
        return
    eyes = [s['orbit_eye_y'] for s in running]
    c(max(eyes) - min(eyes) > 80, 'the running gait still bobs', str((min(eyes), max(eyes))))
    offsets = {s['cam_y'] - s['orbit_eye_y'] for s in running}
    height = float(running[-1]['orb'].split(',')[1])
    # DOS truncates each 127-tick servo step. At 24 Hz an 8-tick step can leave a 15 cm remainder.
    c(len(offsets) == 1 and abs(next(iter(offsets)) - height) <= 15,
      'the camera follows the rendered gait with a steady relative height', str(offsets))


@sequence
def bone_machine_native_turret_targeting(c):
    """The Falcon turrets acquire the enemy reserve during the DOS opening."""
    end = 2184
    ticks = list(range(168, end + 1, 14))
    run = c.run(secs=end / 182 + 0.01, throttle=0, mission='FUCHSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_WATCH_ACTOR': '6', 'SDL_AUDIODRIVER': 'none'})
    states = {tick: s['w_st'] for s in run.states
              if (tick := s['now'] * 182 // 1000) in (182, 196)}
    c(states == {182: 2, 196: 3},
      'the eastern turret acquires a target on tick 182 and enters attack on tick 196', str(states))
    c(run.states and all(s['w_twist'] == 0 for s in run.states),
      'the limited-traverse turret keeps its yaw centered after startup')


@sequence
def bone_machine_native_avoidance_and_reserves(c):
    """The Summoner takes the DOS turn and the Wolf reserves follow their nav order."""
    end = 24825
    ticks = [*range(168, 3108, 14), *range(3108, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=0, mission='FUCHSCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_WATCH_ACTOR': '1', 'MW2_POST_TRACE': '1',
                     'SDL_AUDIODRIVER': 'none'})
    state = next((s for s in run.states if s['now'] * 182 // 1000 == 21120), {})
    x, z, heading = (state.get(k, 0) for k in ('w_x', 'w_z', 'w_hd'))
    c(abs(x + 9693) <= 2 and abs(z - 12206) <= 2 and abs(heading % 360 - 164.3) < 0.2,
      'the Summoner turns right around the firebase obstruction', str((x, z, heading)))
    expected = {24768: (-4205, -5437), 24787: (-4154, -5520), 24806: (-4109, -5606)}
    actual = {tick: (s.get('w_x'), s.get('w_z')) for s in run.states
              if (tick := s['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the Summoner crosses the road at the recorded DOS positions', str(actual))
    c(not re.search(r'^group_assign .* table 3 ', run.out, re.M),
      'the Wolf Nova star receives no sighting on the turret while powering up')


@sequence
def bone_machine_native_turret_impact(c):
    """In DOS VGA the Wolf Summoner hits the northwest turret on tick 21348."""
    end = 21348
    ticks = [*range(168, 3108, 14), *range(3108, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=0, mission='FUCHSCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_WATCH_ACTOR': '5', 'SDL_AUDIODRIVER': 'none'})
    c(run.states and all(s['w_hd'] == 0 for s in run.states),
      'the northwest turret faces the heading of its start marker')
    c('117.3s Wolf Summoner hits Falcon Turret (FUCHJFT1) right arm for 15' in run.out,
      'the Summoner hits the northwest turret gun on the DOS frame')


@sequence
def bone_machine_native_firebase_rebound(c):
    """The DOS wall rebound keeps contact and clears the firebase corner on schedule."""
    end = 12076
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='FUCHSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6689.5 / 182, '7')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6214.5 / 182, 6480.5 / 182, 'left'),
                      (6993.5 / 182, 7677.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {3773: (184, 7347), 3792: (184, 7348),
                12038: (1496, 13187), 12057: (1480, 13211), 12076: (1427, 13258)}
    actual = {tick: (s['x'], s['z']) for s in run.states if (tick := s['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the player follows the recorded wall rebound and corner exit', str(actual))


@sequence
def bone_machine_native_firemoth_wall_damage(c):
    """The Firemoth takes DOS wall damage and kicks its detached arm pieces."""
    end = 43722
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.02, throttle=0, twist=0, mission='FUCHSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))},
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_TEST_WATCH': '210:10',
                     'MW2_WATCH_ACTOR': '10', 'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none',
                     'MW2_DEBRIS_TRACE': '2'})
    expected = {38850: (10.1, 10.8), 39018: (10.1, 3.5), 39032: (10.1, 2.7)}
    actual = {}
    for state in run.states:
        tick = state['now'] * 182 // 1000
        if tick in expected and 'a_armor' in state:
            armor = list(map(float, state['a_armor'].split(',')))
            actual[tick] = (armor[3], armor[5])
    c(actual == expected, 'left torso and arm damage match the DOS collision at each checkpoint', str(actual))
    kicks = [(int(tick), int(body)) for tick, body in re.findall(r'^debris kick (\d+) body (\d+)$', run.out, re.M)]
    expected_kicks = [(39102, 2), (39102, 1)]
    expected_kicks.extend((tick, 2) for tick in range(39116, 39159, 14) for _ in range(2))
    early_kicks = [(tick, body) for tick, body in kicks if 39102 <= tick <= 39172]
    c(early_kicks == expected_kicks, 'the Firemoth kicks and clears the left arm parts in DOS order', str(early_kicks))
    right_kicks = [body for tick, body in kicks if tick == 41692]
    c(right_kicks == [0, 0], 'both collision probes reach the same right arm part', str(right_kicks))
    c('debris bounce 41860 body 0' in run.out.splitlines(), 'the right arm part rebounds on the DOS update')
    flee = {state['now'] * 182 // 1000: state for state in run.states}
    first_turn = flee.get(41706, {})
    c(first_turn.get('w_st') == 4 and abs(first_turn.get('w_twist', math.inf) + 4653090 / 65536) <= 0.001,
      'the Firemoth begins centring its torso on the first flee update')
    for tick, point in ((41860, (-6535, 2811)), (42840, (-8744, 3977)), (43078, (-9989, 4328))):
        state = flee.get(tick, {})
        position = (state.get('w_x'), state.get('w_z'))
        c(position == point, 'the Firemoth follows the DOS retreat at tick %d' % tick, str(position))
    states = [flee.get(tick, {}).get('w_st') for tick in (43260, 43274, 43316)]
    c(states == [4, 3, 4], 'the next scenario order briefly reassigns the unarmed Firemoth', str(states))
    c(re.search(r'^limb detach 43708 unit 5 ', run.out, re.M) is None,
      'the fixed turret keeps its weapon through the movement update')
    c(all(tick != 43722 for tick, _ in kicks), 'the fixed turret leaves nearby debris in place')


@sequence
def cold_crescent_gate_cycle(c):
    """The two doors slide fully open on approach, shut on departure, and open on return."""
    for actor, ends in ((11, (154150, 156150)), (12, (149000, 147000))):
        run = c.run('_%d' % actor, secs=32, throttle=0, mission='CYANSCN1', dos_look=True,
                    env={'MW2_TEST_FPS': '12', 'MW2_TEST_PASSIVE': '1', 'MW2_WATCH_ACTOR': str(actor),
                         'MW2_TEST_PLACE_PLAYER': '5:-231600:151600,13:-190000:151600,23:-231600:151600'})
        got = [run.at(t)['w_z'] for t in (3, 11, 21, 30)]
        c(all(abs(a - b) <= 1 for a, b in zip(got, ends * 2)),
          'door %d reaches both of its authored end stops' % actor, str(got))


@sequence
def cold_crescent_terraformer_blast(c):
    """The delayed blast flashes across the map and damages units and scenery within its radius."""
    # Keep the mission open through the flash and protect the stationary player until relocation.
    keys = [(2 + i / 8, 'ctrl+alt+shift+' + key) for i, key in enumerate('hangaround')]
    keys += [(187.25 + i / 8, 'ctrl+alt+shift+' + key) for i, key in enumerate('blorb')]
    run = c.run(secs=255, throttle=0, mission='CYANSCN1', dos_look=True, size='320x200', dump='/1',
                shots=[(189, 'before'), (190.25, 'flash'), (191.125, 'middle'), (196, 'cleared'), (252, 'after')],
                keys=keys, files={'MW2DIF.CFG': bytes((0, 1, 1, 1, 1, 1, 0, 0))},
                env={'MW2_TEST_FPS': '8', 'MW2_TEST_MISSION_STATE': '1',
                     'MW2_TEST_BLD_KILL': '3:16', 'MW2_TEST_PLACE_PLAYER': '187:-80000:96400',
                     'MW2_FX_TRACE': '1', 'MW2_DAMAGE_LOG': '1'})
    c(run.at(189)['nuke_left'] == 0 and run.at(191)['nuke_left'] > 0,
      'the blast waits for the two script timers after the core is destroyed')
    c(len(re.findall(r'^fx .* type 16 at -310000,0,96400$', run.out, re.M)) == 1,
      'the scripted nuke effect starts once at the Teraformer marker')
    c(run.at(207)['enemies_dead'] > run.at(189)['enemies_dead'] + 1,
      'the expanding blast kills nearby defenders')
    c(run.at(207)['nuke_r'] == 141000 and run.at(253)['nuke_left'] == 0,
      'the blast caps at the model radius times 100 and ends after 60 seconds')
    vulnerable_at = run.msg_time('Invulnerability OFF')
    c(vulnerable_at is not None and vulnerable_at < run.at(189)['now'] and not run.at(253)['dead'] and
      run.at(253)['health'] == run.at(189)['health'] > 0,
      'the player 2.3 km from the blast takes no damage')
    c(re.search(r'^damage structure Teraformer by none ', run.out, re.M),
      'the blast damages nearby scenery')
    white = [count_px(run.shots[when], lambda r, g, b: (r >= 125) & (g >= 125) & (b >= 125))
             for when in ('before', 'flash', 'middle', 'cleared', 'after')]
    c(white[1] > 55000 and white[2] > max(white[0], white[3]) + 10000 and abs(white[3] - white[4]) < 3000,
      'the authored white palette fades back on DOS updates, during the longer blast', str(white))


@sequence
def cockpit_horizontal_glance_slews(c):
    """Keypad 7 and 9 follow the original DOS servo at both display rates."""
    for fps in (30, 120):
        run = c.run('_%d' % fps, secs=1.8, nostart=True, dos_look=True, dump='/0.008',
                    hold=[(0.5, 0.85, 'kp9'), (1.10, 1.45, 'kp7')], env={'MW2_TEST_FPS': fps})
        def offset(state):
            return state['cam_yaw'] - state['heading'] - state['twist']
        for start, end, direction in ((0.5, 0.85, 1), (1.10, 1.45, -1)):
            travel = [direction * offset(s) for s in run.span(start + 0.05, start + 0.2)]
            c(len(set(travel)) >= 3 and 36 < travel[-1] < 65,
              '%d Hz glance progresses through intermediate angles' % fps, str(travel))
            returned = direction * offset(run.at(end + 0.16))
            c(12 < returned < 36 and returned < direction * offset(run.at(end)),
              '%d Hz glance eases towards center on release' % fps, str(returned))

    # The original 14-tick Falcon Trial recording holds KP7 from tick 616 to 756.
    recorded = c.run('_recorded', secs=812 / 182 + 0.1, throttle=0, mech=None, dos_look=True,
                     mission='CINDSCN1', hold=[(616 / 182, 756 / 182, 'kp7')], dump='/0.001',
                     env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, 813, 14)))})
    states = {s['now']: s for s in recorded.states}
    for tick, angle in ((630, -27.2), (686, -64.0), (756, -69.5), (770, -42.5), (812, -9.7)):
        state = states.get((tick * 1000 + 181) // 182)
        c(state is not None and abs(offset(state) - angle) < 0.11,
          'DOS glance matches the original at tick %d' % tick, str(offset(state)) if state else 'no sample')


@sequence
def cockpit_pan_and_tilt_follow_elapsed_time(c):
    """Keyboard look updates every rendered frame and holds its angle on release."""
    angles = []
    for fps in (30, 60, 120):
        run = c.run('_%d' % fps, secs=2.25, nostart=True, dos_look=True, dump='/0.005',
                    hold=[(0.5, 0.8, 'ctrl+right'), (1.5, 1.8, 'ctrl+up')],
                    keys=[(2.1, 'slash')], env={'MW2_TEST_FPS': fps})
        def yaw(s):
            return s['cam_yaw'] - s['heading'] - s['twist']
        pan = [yaw(s) for s in run.span(0.60, 0.77)]
        tilt = [abs(s['campitch']) for s in run.span(1.60, 1.77)]
        for axis, samples in (('pan', pan), ('tilt', tilt)):
            c(len(samples) >= 4 and all(a < b for a, b in zip(samples, samples[1:])),
              '%s advances on each rendered frame at %d fps' % (axis, fps), str(samples))
        angles.append((yaw(run.at(0.95)), abs(run.at(1.95)['campitch'])))
        c(angles[-1] == (yaw(run.at(1.25)), abs(run.at(2.05)['campitch'])),
          'released keys hold the camera at %d fps' % fps)
        c(abs(yaw(run.at(2.2))) < 0.1 and abs(run.at(2.2)['campitch']) < 0.1,
          'reset recenters the camera at %d fps' % fps)
    c(all(0 < min(axis) and max(axis) - min(axis) < 6 for axis in zip(*angles)),
      'hold duration gives similar angles at all three frame rates', str(angles))


@sequence
def wolf_trial_walls_on_satellite_map(c):
    """The two arena walls and their walkable apron cross the map with their origins offscreen."""
    for mission in ('JENNSCN1', 'AMY_SCN1', 'KIM_SCN1', 'IRENSCN1'):
        run = c.run('_' + mission, secs=1.2, nostart=True, dos_look=True, mission=mission, size='640x480',
                    keys=[(0.25, 'f3')], env={'MW2_START': '77000,-72000'})
        rgb = (48, 65, 85) if mission == 'AMY_SCN1' else (32, 48, 65)
        ground_rgb = (60, 44, 44) if mission == 'AMY_SCN1' else (56, 40, 40)
        # Four-sample rendering can resolve the outer wall column at three-quarters coverage.
        edge = tuple((3 * wall + ground + 2) // 4 for wall, ground in zip(rgb, ground_rgb))
        def wall(r, g, b):
            solid = (r == rgb[0]) & (g == rgb[1]) & (b == rgb[2])
            blended = (r == edge[0]) & (g == edge[1]) & (b == edge[2])
            return solid | blended
        vertical = count_px(run.shots['final'], wall, (330/640, 72/480, 373/640, 265/480))
        horizontal = count_px(run.shots['final'], wall, (45/640, 304/480, 320/640, 326/480))
        c(run.last['satmap'] == 1 and vertical > 350 and horizontal > 500,
          mission + ' shows both walls', str((vertical, horizontal)))

        apron_rgb = (8, 8, 12) if mission == 'AMY_SCN1' else (4, 4, 8)
        def apron(r, g, b):
            return (r == apron_rgb[0]) & (g == apron_rgb[1]) & (b == apron_rgb[2])

        east = count_px(run.shots['final'], apron, (331/640, 90/480, 345/640, 260/480))
        south = count_px(run.shots['final'], apron, (60/640, 302/480, 280/640, 308/480))
        outside = count_px(run.shots['final'], apron, (365/640, 95/480, 405/640, 255/480))
        c(east > 2200 and south > 1200 and outside < 100,
          mission + ' draws the apron along the inside of the walls', str((east, south, outside)))


@sequence
def falcon_trial_reverse_from_corner(c):
    """Reverse away after hitting the centre of a steep Falcon Trial wall corner."""
    cases = (
        ('head_on', 'CINDSCN1', '-30500,-1044', 270, 30),
        ('oblique', 'CINDSCN1', '-30600,500', 252, 30),
        ('mary_high_refresh', 'MARYSCN1', '-30500,-1044', 270, 60),
    )
    for name, mission, start, heading, fps in cases:
        run = c.run('_' + name, secs=13, nostart=True, dos_look=True, mission=mission,
                    keys=[(0.1, '0'), (6, 'backspace')], dump='/0.25',
                    env={'MW2_START': start, 'MW2_START_HEADING': heading, 'MW2_TEST_FPS': fps,
                         'MW2_DEBUG_INVULN': '1', 'SDL_AUDIODRIVER': 'none'})
        contact = run.at(6.0)
        c(contact['x'] < -35000, 'the mech reaches the corner at full throttle', str(contact['x']))
        c(run.last['x'] - contact['x'] > 1500 and run.last['kmh'] < -10,
          'reverse backs the mech at least 15 m clear of the corner',
          str((contact['x'], run.last['x'], run.last['kmh'])))


@sequence
def wolf_trial_wall_shading(c):
    """The Wolf trial wall keeps its lighter head-on shade and darkens at a grazing angle."""
    shades = []
    for name, camera in (('face', '0,4100,-78000,180,0'), ('grazing', '-30000,4100,-80000,100,0')):
        final = os.path.join(OUT, c.name + '_' + name, 'final.ppm')
        run = c.run('_' + name, secs=0.5, size='1280x720', dos_look=True, mission='JENNSCN1', nostart=True,
                    env={'MW2_TEST_SCENE_CAMERA': camera, 'MW2_AUTOPILOT': f'0.5,0,0,0,{final},0,0'})
        width, height, data = ppm(run.shots['final'])
        offset = (height // 4 * width + int(width * 0.85)) * 3
        shades.append(sum(data[offset:offset + 3]))
        box = (0.8, 0.2, 0.95, 0.75)
        off_palette = count_px(run.shots['final'], lambda r, g, b: (r > g) | (g > b), box)
        c(0 <= off_palette < 100, 'the wall keeps its DOS palette across the visible face', str(off_palette))
    c(shades[0] > shades[1] + 20, 'the wall is lighter head-on than at a grazing angle', str(shades))


@sequence
def wolf_trial_wall_original_winding(c):
    """The original upper triangle meets the lower quad without a band of haze."""
    tick = 812
    frames = ' '.join(map(str, range(168, tick + 43, 14)))
    run = c.run(secs=5, throttle=0, mech=None, mission='JENNSCN1', dos_look=True, size='640x480',
                shots=[((tick - 21) / 182, 'opening')], env={'MW2_TEST_FRAME_TICKS': frames,
                     'MW2_RENDER': '640x480', 'MW2_CLAN': '0', 'SDL_AUDIODRIVER': 'none'})
    width, _, pixels = ppm(run.shots['opening'])
    for x, y, expected in ((512, 236, (4, 4, 8)), (505, 237, (4, 4, 8)), (364, 239, (0, 0, 0))):
        offset = (y * width + x) * 3
        sample = tuple(pixels[offset:offset + 3])
        c(sample == expected, f'the DOS wall matches the original shade at ({x}, {y})', str(sample))


@sequence
def cold_crescent_monorail_stays_visible(c):
    """The track remains visible when the nearby scrub grid is repositioned."""
    for name, x in (('west', -139000), ('east', -137000)):
        final = os.path.join(OUT, c.name + '_' + name, 'final.ppm')
        run = c.run('_' + name, secs=0.6, size='1280x720', dos_look=True, mission='CYANSCN1', nostart=True,
                    shots=[(0.3, 'track')], env={'MW2_TEST_SCENE_CAMERA': f'{x},5000,181000,0,-22',
                                               'MW2_AUTOPILOT': f'0.6,0,0,0,{final},0,0'})
        for frame in ('track', 'final'):
            box = (0.1, 0.69, 0.9, 0.71)
            track = count_px(run.shots[frame], lambda r, g, b: (r < 52) & (g < 48) & (b < 24), box)
            c(track > 12000, 'the %s track spans the view in the %s frame' % (name, frame), str(track))


@sequence
def dos_turret_aim_from_centres(c):
    """The Golden Spade turret aims from the object centre at the stationary Mad Dog."""
    run = c.run(secs=10, throttle=0, mission='GOLDSCN1', dos_look=True, mech='maddog/mdg00std',
                env={'MW2_AI_TRACE': '7'})
    demands = [float(pitch) for tick, pitch in re.findall(
        r'^ai ([\d.]+)s actor 7 target .*?pitch [-\d.]+->([-\d.]+)', run.out, re.M)
        if 7.5 <= float(tick) <= 9.5]
    c(demands and all(0.45 <= pitch <= 0.6 for pitch in demands),
      'stationary target produces the original 0.53-degree pitch demand', str(demands))


@sequence
def bronze_anvil_aircraft_tracks_convoy(c):
    """The first gunship targets the lead moving helicopter and starts its DOS circling manoeuvre."""
    run = c.run(secs=16, throttle=0, twist=0, mission='BRONSCN1', dos_look=True, mech='maddog/mdg00std',
                env={'MW2_AI_TRACE': '4', 'MW2_DEBUG_NODE_TASKS': '1', 'MW2_TEST_FPS': '12', 'MW2_WATCH_ACTOR': '4'})
    assigned = re.findall(r'node task [\d.]+ table 5 kind 0x\w+ actor 4 .*? at (-?\d+),(-?\d+),(-?\d+)', run.out)
    c(assigned and 4900 <= int(assigned[0][1]) <= 5700,
      'the first target is the high helicopter in the original record order', str(assigned[:2]))
    p = re.findall(r'ai ([\d.]+)s actor 4 target .*?pitch [-\d.]+->([-\d.]+)', run.out)
    early = [float(value) for time, value in p if 0.5 <= float(time) <= 5.0]
    c(early and 0.7 < early[0] < 1.8 and early[-1] > early[0] + 0.5,
      'pitch follows the moving helicopter from the gunship’s flight height', str(early))
    c(re.search(r'ai [\d.]+s actor 4 attack man 12 ', run.out) is not None,
      'the gunship starts circling while the convoy moves')
    c(any(state.get('w_on') == 1 and state.get('w_seq') == 0 for state in run.span(7.0, 16.0)),
      'the gunship plays CHPRANIM, whose keys set the DOS drive servo rate')


def check_dos_aircraft_replay(c, capture_name, mission, aircraft, audio_driver=None, player_spawn=None):
    with open(os.path.join(HERE, capture_name)) as capture:
        rows = [line.split() for line in capture if not line.startswith('#')]
    ticks = [int(row[0]) for row in rows]
    for actor, col, tolerance in aircraft:
        expected = {int(row[0]): tuple(map(int, row[col:col+2])) for row in rows if len(row) > col and row[col] != '-'}
        env = {'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_WATCH_ACTOR': str(actor)}
        if audio_driver:
            env['SDL_AUDIODRIVER'] = audio_driver
        run = c.run('_%d' % actor, secs=ticks[-1]/182 + 0.01, throttle=0, twist=0, mission=mission,
                    dos_look=True, mech='maddog/mdg00std', dump='/0.001', env=env)
        if player_spawn is not None and actor == aircraft[0][0]:
            startup = {(state['x'], state['z']) for state in run.states if state.get('pow') == 1}
            c(startup == {player_spawn}, 'the passing helicopter leaves the player at the DOS spawn during startup',
              str(sorted(startup)))
        seen = {state['now']*182//1000: (state['w_x'], state['w_z'])
                for state in run.states if 'w_x' in state}
        missing = expected.keys() - seen.keys()
        if not c(not missing, 'all original flight samples for actor %d' % actor, str(sorted(missing)[:10])):
            continue
        error = max((seen[t][0] - x)**2 + (seen[t][1] - z)**2 for t, (x, z) in expected.items())
        c(error <= tolerance**2, 'actor %d stays within %d cm of DOS' % (actor, tolerance),
          'maximum %.2f cm' % math.sqrt(error))


@sequence
def silver_staff_native_patrol_aim(c):
    """The patrolling enemy sweeps its torso to the original side before it acquires a target."""
    with open(os.path.join(HERE, 'silv_dos_frame_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=4847 / 182 + 0.01, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '8'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    for tick, angle in ((4744, 2569256), (4835, -1386530)):
        twist = samples.get(tick, {}).get('w_twist', math.inf)
        c(abs(twist - angle / 65536) <= 0.05, 'the patroller keeps the original torso aim at tick %d' % tick, str(twist))


@sequence
def silver_staff_native_wall_and_formation(c):
    """A patroller rebounds from the wall and clears its old route on returning to formation."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 16922, 19)]))
    run = c.run(secs=16921 / 182 + 0.01, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '8'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    positions = {15439: (116661, -19710), 15667: (116655, -19716),
                 16845: (116075, -16021), 16921: (115960, -15782)}
    actual = {tick: (samples[tick].get('w_x'), samples[tick].get('w_z')) for tick in positions if tick in samples}
    c(actual == positions, 'the patroller rebounds and backs away at the recorded positions', str(actual))
    aim = samples.get(16921, {})
    c((aim.get('w_goal_x'), aim.get('w_goal_z'), aim.get('w_hd')) == (124711, -23215, 145.0),
      'the new waypoint brings its legs into the DOS firing cone', str(aim))


@sequence
def silver_staff_sighting_releases_formation_waypoint(c):
    """The Warhammer clears its formation waypoint when assigned the sighted Rifleman."""
    end = 11814
    run = c.run(secs=end / 182 + 0.01, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, end + 1, 9))),
                     'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '1'},
                files={'MW2DIF.CFG': bytes((0, 1, 1, 1, 1, 1, 0, 0))})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    positions = {11292: (122643, -15127), 11598: (121276, -13597), 11616: (121192, -13466)}
    actual = {tick: (samples[tick].get('w_x'), samples[tick].get('w_z')) for tick in positions if tick in samples}
    c(actual == positions, 'the Warhammer turns toward its DOS attack waypoint', str(actual))


@sequence
def silver_staff_native_flee_turn(c):
    """The fleeing mech keeps the original turn direction while walking in reverse."""
    end = 16062
    run = c.run(secs=end / 182 + 0.01, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, end + 1, 9))),
                     'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '3'},
                files={'MW2DIF.CFG': bytes((0, 1, 1, 1, 1, 1, 0, 0))})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    expected = {15909: (14558, 56954, 24.6), 15936: (14491, 56808, 28.1),
                16053: (14259, 56702, 58.4)}
    actual = {tick: tuple(samples.get(tick, {}).get(key) for key in ('w_x', 'w_z', 'w_hd'))
              for tick in expected}
    c(actual == expected, 'the fleeing mech matches the original positions and headings', str(actual))


@sequence
def silver_staff_native_pulse_convergence(c):
    """The industrial wreckage preserves both the Warhammer's aim and the late fragment rebounds."""
    end = 58650
    run = c.run(secs=end / 182 + 0.01, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, end + 1, 9))),
                     'SDL_AUDIODRIVER': 'none', 'MW2_AI_AIM_TRACE': '1', 'MW2_DEBRIS_TRACE': '1'},
                files={'MW2DIF.CFG': bytes((0, 1, 1, 1, 1, 1, 0, 0))})
    shots = re.findall(r'^aiaim (176\.97|177\.02) actor 1 w 26 hit (\d) dist \d+ range (\d+) conv (\d+) eye ',
                       run.out, re.MULTILINE)
    c(shots == [('176.97', '0', '9124', '9054'), ('177.02', '1', '8703', '8967')],
      'both pulses use the original DOS convergence distances', str(shots))
    rebounds = [int(tick) for tick in re.findall(r'^debris bounce (\d+) body 20$', run.out, re.MULTILINE)
                if 32370 <= int(tick) <= 32478]
    c(rebounds == [32397, 32442, 32451], 'the pipe fragment rebounds on the original DOS frames', str(rebounds))
    c('debris bounce 58542 body 10\n' in run.out,
      'the Mad Dog leg uses the original wreck collision mesh when it rebounds')


@sequence
def silver_staff_native_player_wall_jolt(c):
    """The cockpit holds its last position on contact, then settles as the mech keeps pushing."""
    ticks = ' '.join(map(str, range(168, 2521, 14)))
    setup = dict(secs=13.8, mission='SILVSCN1', dos_look=True, mech='maddog/mdg00std',
                 size='640x480', dump='/0.001',
                 env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                      'MW2_START': '-1315,-7000', 'MW2_START_HEADING': 0, 'MW2_RENDER': '640x480'})
    run = c.run(keys=[(1771 / 182, '0')], **setup)
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected = [
        (1170, -2935, 0.0), (1170, -2934, 0.0), (1085, -2886, 1.96),
        (1041, -2895, 1.96), (1077, -2890, 1.26), (1113, -2910, 0.67),
        (1151, -2906, 0.18), (1170, -2922, -0.24), (1191, -2912, -0.60),
        (1214, -2923, -0.90), (1240, -2912, -0.90), (1242, -2922, -0.55),
        (1161, -2904, -0.33), (1081, -2908, -0.20), (997, -2889, 0.0),
    ]
    actual = [tuple(frames.get(t, {}).get(k) for k in ('cam_x', 'cam_y', 'cam_z', 'jolt'))
              for t in range(2240, 2437, 14)]
    c(actual == [(-1315, *frame) for frame in expected],
      'the wall jolt matches the native camera through all three phases and clears on tick 2436', str(actual))
    run = c.run('_orbit', keys=[(1771 / 182, '0'), (2107 / 182, 'c'), (2317 / 182, 'c')], **setup)
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    orbit_contact = frames.get(2254, {})
    c((orbit_contact.get('camode'), orbit_contact.get('z'), orbit_contact.get('jolt')) == (1, -2751, 0.0),
      'the wall contact in orbit leaves the cockpit jolt inactive')
    orbit = [(999, -4384, 0.00), (1088, -4434, 2.85), (1174, -4453, 1.83),
             (1255, -4445, 0.00), (1291, -4408, -2.81), (1344, -4350, -4.35),
             (1395, -4275, -5.52), (1443, -4187, -6.46), (1399, -4082, -8.73),
             (1354, -4130, -10.83), (1306, -4139, -12.03), (1274, -4186, -12.70),
             (1326, -4212, -11.69), (1377, -4258, -11.23), (1428, -4275, -10.94)]
    sampled = [frames.get(t, {}) for t in range(2128, 2325, 14)]
    differences = [
        (abs(s.get('cam_x', math.inf) + 1315), abs(s.get('cam_y', math.inf) - y),
         abs(s.get('cam_z', math.inf) - z), abs(s.get('campitch', math.inf) - pitch))
        for s, (y, z, pitch) in zip(sampled, orbit)
    ]
    c(all(dx <= 1 and dy == 0 and dz <= 1 and dp <= 0.05 for dx, dy, dz, dp in differences),
      'the orbit camera follows the native integer position and pitch servos', str(differences))
    expected = [(1149, -2921, 0.0), (1149, -2910, 0.0), (1183, -2911, 1.96),
                (1209, -2900, 1.96), (1219, -2914, 1.26), (1143, -2898, 0.67),
                (1066, -2904, 0.18), (988, -2889, -0.24), (983, -2900, -0.60),
                (1038, -2898, -0.90), (1093, -2917, -0.90), (1142, -2912, -0.55), (1166, -2923, -0.33)]
    actual = [tuple(frames.get(t, {}).get(k) for k in ('camode', 'cam_y', 'cam_z', 'jolt'))
              for t in range(2338, 2507, 14)]
    c(actual == [(0, *frame) for frame in expected],
      'the first sustained contact after returning to the cockpit starts the jolt on tick 2352', str(actual))


@sequence
def silver_staff_native_orbit_controls(c):
    """The orbit closes to its native limit and pans around the running mech."""
    ticks = ' '.join(map(str, range(168, 2941, 14)))
    run = c.run(secs=16.1, keys=[(1771 / 182, '0'), (2219 / 182, 'c')], mission='SILVSCN1',
                dos_look=True, mech='maddog/mdg00std', size='640x480', dump='/0.001',
                hold=[(2450 / 182, 2520 / 182, 'z'), (2534 / 182, 2660 / 182, 'kp7')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_START': '-1315,-7000', 'MW2_START_HEADING': 0, 'MW2_RENDER': '640x480'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected = {
        2240: (-1315, 1232, -3104, 0.0, 0.00, '1500,375,0.0'),
        2254: (-1315, 1205, -3302, 0.0, -13.65, '1500,375,0.0'),
        2464: (-1315, 1368, -4298, 0.0, -12.77, '1477,375,0.0'),
        2478: (-1315, 1428, -4317, 0.0, -12.07, '1408,375,0.0'),
        2492: (-1315, 1480, -4289, 0.0, -11.77, '1248,375,0.0'),
        2506: (-1315, 1507, -4238, 0.0, -12.16, '971,375,0.0'),
        2520: (-1315, 1534, -4139, 0.0, -12.60, '750,375,0.0'),
        2548: (-1315, 1579, -4004, 0.0, -14.29, '750,375,-0.1'),
        2576: (-1317, 1451, -3895, 0.0, -18.62, '750,375,-1.2'),
        2604: (-1334, 1359, -3816, 0.2, -20.74, '750,375,-6.5'),
        2618: (-1355, 1406, -3805, 0.6, -20.01, '750,375,-12.0'),
        2660: (-1456, 1510, -3726, 4.2, -20.73, '750,375,-28.6'),
        2730: (-1578, 1471, -3638, 15.2, -26.19, '750,375,-28.6'),
        2884: (-1657, 1526, -3575, 25.9, -26.61, '750,375,-28.6'),
    }
    keys = ('cam_x', 'cam_y', 'cam_z', 'cam_yaw', 'campitch', 'orb')
    diffs = {}
    for tick, native in expected.items():
        actual = tuple(frames.get(tick, {}).get(k) for k in keys)
        if actual != native:
            diffs[tick] = (native, actual)
    c(not diffs, 'orbit controls and camera match the capture through zoom, pan and release', str(diffs))


@sequence
def tnj1_native_side_contact_jolt(c):
    """A side-on hit triggers a DOS jolt each time the mech rebounds and closes again."""
    ticks = ' '.join(map(str, range(168, 2451, 14)))
    settings = bytearray(full_effects_cfg()['MW2SND.CFG'])
    struct.pack_into('<I', settings, 4, 0x8000)
    run = c.run(secs=13.5, keys=[(1771 / 182, '0')], mission='TNJ1SCN1', dos_look=True,
                size='640x480', dump='/0.001', files={'MW2SND.CFG': bytes(settings)},
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'dummy',
                     'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1',
                     'MW2_START': '13200,9500', 'MW2_START_HEADING': 90, 'MW2_RENDER': '640x480'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    positions = {2044: 15921, 2058: 15812, 2240: 16498, 2254: 16393, 2436: 17055, 2450: 16950}
    actual = {t: frames.get(t, {}).get('x') for t in positions}
    c(actual == positions, 'the three side contacts use the native movement schedule', str(actual))
    expected_camera = {
        2044: (16085, 821, 0.00), 2058: (15987, 834, 0.21), 2072: (15879, 838, 0.21),
        2086: (15770, 794, 0.13), 2100: (15659, 774, 0.07), 2114: (15539, 818, 0.02),
        2128: (15478, 832, -0.03), 2142: (15515, 839, -0.06), 2156: (15608, 842, -0.10),
        2170: (15745, 793, -0.10), 2184: (15909, 780, -0.06), 2198: (16085, 821, -0.04),
        2212: (16280, 834, -0.02), 2240: (16664, 835, 0.00), 2254: (16570, 801, 0.21),
        2268: (16466, 792, 0.21), 2282: (16349, 835, 0.14), 2296: (16239, 839, 0.07),
        2310: (16139, 841, 0.02), 2324: (16085, 843, -0.03), 2338: (16120, 794, -0.07),
        2352: (16216, 780, -0.10), 2366: (16346, 820, -0.10), 2380: (16509, 833, -0.06),
        2394: (16698, 833, -0.04), 2408: (16897, 834, -0.02), 2436: (17216, 816, 0.00),
        2450: (17114, 860, 0.23),
    }
    diffs = {}
    for tick, (x, y, pitch) in expected_camera.items():
        native = (x, y, 9492, pitch)
        actual = tuple(frames.get(tick, {}).get(k) for k in ('cam_x', 'cam_y', 'cam_z', 'jolt'))
        if actual != native:
            diffs[tick] = (native, actual)
    c(not diffs, 'all three contact jolts match the native camera position and pitch', str(diffs))
    c(all(frames.get(t, {}).get('jolt') == 0.0 for t in (2226, 2422)),
      'the camera resets between side contacts')
    cues = re.findall(r'^SFXLOG (\d+\.\d+) snd 240 vol (\d+\.\d+)', run.out, re.M)
    c(cues == [('11.154', '0.55'), ('12.231', '0.54'), ('13.308', '0.54')],
      'the three collision cues apply the half Effects slider before the native volume cap', str(cues))


@sequence
def aquiline_fire_native_startup_route(c):
    """The second attacker powers up, steers around the obstacle and hits on the original ticks."""
    with open(os.path.join(HERE, 'aqua_dos_frame_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=6804 / 182 + 0.01, throttle=0, twist=0, mission='AQUASCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_WATCH_ACTOR': '1', 'MW2_AI_AIM_TRACE': '1'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    for tick, x, z in ((1531, 106500, -19997), (3821, 113408, 9403), (5326, 118317, 28920)):
        sample = samples.get(tick, {})
        seen = (sample.get('w_x'), sample.get('w_z'))
        c(seen == (x, z), 'the second attacker reaches the recorded position at tick %d' % tick, str(seen))
    impacts = re.findall(r'^plhit (\d+\.\d+) from 1 w 19 group 3 ', run.out, re.M)
    c(impacts == ['34.75'], 'the machine-gun round reaches the player on DOS tick 6325', str(impacts))
    arm_hits = re.findall(r'^plhit (\d+\.\d+) from 0 w 26 group 6 ', run.out, re.M)
    c(arm_hits[-3:] == ['35.27', '35.34', '37.38'],
      'the pulses strike the left arm on DOS ticks 6420, 6432 and 6804', str(arm_hits))
    simultaneous = re.findall(r'^plhit 37\.38 from 0 w 26 group (\d+) right (-?\d+) up (\d+) fwd (-?\d+)', run.out, re.M)
    c(simultaneous == [('3', '-813', '983', '-466'), ('6', '-733', '973', '124')],
      'the posed launchers hit the torso and left arm on the same update', str(simultaneous))


@sequence
def bronze_anvil_vform_starts_under_deck(c):
    """DOS applies the first fall before measuring the floor under a V-Form starmate."""
    star = bytearray(userstar_with_mate('nova', 'nva00std'))
    first = star.index(b'GPS\0')
    second = star.index(b'GPS\0', first + 4)
    size, = struct.unpack_from('<I', star, second + 4)
    third = second + size
    star[third:third] = star[second:third]
    struct.pack_into('<I', star, 4, len(star))
    for offset, model, loadout in ((first, 31, 76), (second, 28, 53), (third, 31, 76)):
        struct.pack_into('<HH', star, offset + 8, loadout, model)
    star[second + 36:second + 54] = b'kitfox\0\0\0ktf00std\0'
    run = c.run(secs=0.7, mission='BRONSCN1', dos_look=True, mech=None, throttle=0,
                files={'USERSTAR.BWD': star}, env={'MW2_OF': 'vform', 'MW2_AI_TRACE': '1'})
    c(re.search(r'^ai 0\.3\ds actor 1 at -92799,-26411 y 0\b', run.out, re.M) is not None,
      'the Nova reaches ground under the deck during the opening drop')


@sequence
def bronze_anvil_native_flight(c):
    """The player stays at spawn and both gunships follow the recorded DOS opening route."""
    check_dos_aircraft_replay(c, 'bron_dos_flight.txt', 'BRONSCN1', ((4, 1, 2), (5, 3, 6)),
                              audio_driver='none', player_spawn=(-104410, -23300))


@sequence
def bronze_anvil_native_jenner_steering(c):
    """The Jenner steers toward the moving helicopter on the recorded DOS frame schedule."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=2315 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '9'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    heading = samples.get(2049, {}).get('w_hd', math.inf)
    c(abs(heading + 50.1477) <= 0.06, 'the Jenner matches the DOS heading at the firing check', str(heading))
    pos = samples.get(2315, {})
    x, z = (pos.get(key, math.inf) for key in ('w_x', 'w_z'))
    c(math.hypot(x + 1082, z + 65510) <= 1, 'the Jenner reaches the recorded position at tick 2315', str((x, z)))


@sequence
def bronze_anvil_native_gauss_debris(c):
    """The opening tank hit launches the original DOS Gauss debris burst."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=2888 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_DEBRIS_TRACE': '2',
                     'MW2_AI_AIM_TRACE': '1'})
    impact = re.search(r'^plhit .*?from 1 w 11 group 3 .*? up (-?\d+) ', run.out, re.M)
    c(impact is not None and abs(int(impact[1]) - 640) <= 5,
      'the tank hits the player at the recorded height', impact[1] if impact else None)
    spawned = [(int(tick), int(body)) for tick, body in re.findall(r'^chunk (\d+) body (\d+)$', run.out, re.M)]
    c(spawned == [(2765, body) for body in range(16)],
      'the first Gauss hit launches all sixteen chunks in the recorded slots', str(spawned))


@sequence
def bronze_anvil_native_tank_wreck_order(c):
    """The Wolf Tank sheds its parts in order and shatters on contact."""
    end = 9074
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(9.65385, '0'), (10.3462, 'a'), (23.1841, 't'), (31.8489, '7')],
                hold=[(24.75, 28.2995, 'space'), (29.761, 31.0137, 'left'), (34.5632, 38.4258, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_DEBRIS_TRACE': '1', 'MW2_WATCH_ACTOR': '3'})
    bounces = re.findall(r'^debris bounce (8770|8789) body ([13])$', run.out, re.M)
    c(bounces == [('8770', '3'), ('8789', '1')],
      'the tread and weapon mount take the original motion slots and bounce in order', str(bounces))
    frames = {state['now'] * 182 // 1000: state for state in run.states}
    shatter = [frames.get(tick, {}).get('w_shattered') for tick in (9036, 9055, 9074)]
    c(shatter == [0, 1, 1], 'the second tank shatters the wreck at the recorded update', str(shatter))


@sequence
def bronze_anvil_native_group_sighting(c):
    """The gunship leader joins the attack ordered by the DOS sighting."""
    end = 9530
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(9.65385, '0'), (10.3462, 'a'), (23.1841, 't'), (31.8489, '7')],
                hold=[(24.75, 28.2995, 'space'), (29.761, 31.0137, 'left'), (34.5632, 38.4258, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_WATCH_ACTOR': '6'})
    frames = {state['now'] * 182 // 1000: state for state in run.states}
    modes = [frames.get(tick, {}).get('w_st') for tick in (9492, 9511, 9530)]
    c(modes == [0, 2, 2], 'the leader targets the player on the same update as its wingman', str(modes))


@sequence
def aquiline_fire_native_detached_gait(c):
    """The Mad Dog wreck pieces still receive the last gait's track deltas."""
    end = 10860
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='AQUASCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(9.65385, '0'), (10.3462, 'a'), (19.6346, 't'), (27.6731, '7')],
                hold=[(21.2005, 24.3324, 'space'), (25.6896, 26.9423, 'right'), (29.8654, 34.1456, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_DEBRIS_TRACE': '1'})
    bounces = re.findall(r'^debris bounce (\d+) body 7$', run.out, re.M)
    c([int(tick) for tick in bounces if int(tick) >= 9891] == [10271, 10328, 10347],
      'the toe lands and rebounds on the recorded updates', str(bounces))
    hips = re.findall(r'^debris bounce (\d+) body 12$', run.out, re.M)
    c(hips == ['10841'], 'the hips finish their gait translation and bounce on the recorded update', str(hips))


@sequence
def dos_reverse_wreck_finishes_gait_cues(c):
    """The wreck clears reverse but uses the last throttle servo value for its cues."""
    end = 6944
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, twist=0, mission='AQUASCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200', dump='/0.001',
                keys=[(1589 / 182, '9'), (3773 / 182, 'backspace'), (5509 / 182, '4')],
                hold=[(1995 / 182, 2289 / 182, 'left'), (2499 / 182, 3059 / 182, 'j'),
                      (3213 / 182, 3367 / 182, 'right'), (3997 / 182, 4431 / 182, 'j'),
                      (4893 / 182, 5131 / 182, 'left'), (6363 / 182, end / 182, 'j')],
                env={'MW2_RENDER': '320x200', 'MW2_TEST_FRAME_TICKS': ticks, 'MW2_SFX_LOG': '1'})
    # The sound log uses the clock at the start of each 14-tick update.
    sounds = [(round(float(seconds) * 182) + 14, int(cue)) for seconds, cue in
              re.findall(r'^SFXLOG ([\d.]+) snd (281|302) ', run.out, re.M)]
    wreck_cues = [item for item in sounds if item[0] >= 6510]
    c(run.last['dead'], 'the Mad Dog is destroyed while reversing')
    c(wreck_cues == [(6524, 281), (6888, 302)], 'the wreck plays both recorded gait cues', str(wreck_cues))


@sequence
def dos_heat_shutdown_clears_reverse_gait(c):
    """A coasting mech clears reverse as its offline controller takes over."""
    end = 8769
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=ticks[-1] / 182 + 0.01, twist=0, mission='CINDSCN1', dos_look=True,
                mech='strmcrow/stm00std', size='320x200', dump='/0.001',
                keys=[(1463 / 182, '5'), (3799 / 182, 'backslash'), (8535 / 182, 'backspace')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3215 / 182, 'space'),
                      (3381 / 182, 3552 / 182, 'left'), (3975 / 182, 5343 / 182, 'space'),
                      (5832 / 182, 6041 / 182, 'right'), (6293 / 182, 8041 / 182, 'space')],
                env={'MW2_CLAN': '1', 'MW2_RENDER': '320x200', 'MW2_SFX_LOG': '1',
                     'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    cues = [round(float(seconds) * 182) + 19 for seconds in
            re.findall(r'^SFXLOG ([\d.]+) snd 335 ', run.out, re.M) if float(seconds) > 8600 / 182]
    c(run.last['shut'] == 1, 'the Stormcrow is shut down')
    c(cues == [8713], 'the coast plays the original stop cue', str(cues))


def _dos_power_replay(c, mission, end, keys=()):
    return c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission=mission, dos_look=True,
                 mech='maddog/mdg00std', size='320x200', dump='/0.001',
                 keys=[(1463 / 182, '5'), (3787 / 182, 'backslash'), (8533 / 182, 'backspace'),
                       (10311 / 182, '5'), (10493 / 182, 'r'), (10773 / 182, 't'), *keys],
                 hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                       (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                       (5817 / 182, 6041 / 182, 'right'), (6293 / 182, 8029 / 182, 'space'),
                       (8925 / 182, 10101 / 182, 'space'), (11123 / 182, 11305 / 182, 'right'),
                       (11473 / 182, 12481 / 182, 'space'), (12593 / 182, 13041 / 182, 'j'),
                       (13307 / 182, 13573 / 182, 'left')],
                 env={'MW2_CLAN': '1', 'MW2_RENDER': '320x200', 'SDL_AUDIODRIVER': 'none',
                      'MW2_TEST_FRAME_TICKS': ' '.join(map(str, range(168, end + 1, 14)))})


@sequence
def dos_accepts_controls_after_restart_sample(c):
    """The ready update completes before held steering reaches movement."""
    run = _dos_power_replay(c, 'PUCESCN1', 13440)
    expected = {13356: (-25.5, 1958, 26208), 13370: (-27.3, 1958, 26208),
                13384: (-30.4, 1957, 26208), 13426: (-44.7, 1954, 26209)}
    route = {tick: (state['heading'], state['x'], state['z']) for state in run.states
             if (tick := round(state['now'] * 182 / 1000)) in expected}
    c(route == expected, 'steering resumes on the recorded update after powering up', str(route))


@sequence
def dos_manual_shutdown_finishes_current_move(c):
    """A moving Mad Dog keeps its queued step on the shutdown update."""
    run = _dos_power_replay(c, 'TNJ1SCN1', 14630, [(13853 / 182, 's'), (14553 / 182, 's')])
    expected = {13860: (20099, 44697, 2), 13874: (20088, 44647, 3),
                13888: (20077, 44598, 3), 14574: (19972, 44207, 1)}
    route = {tick: (state['x'], state['z'], state['pow']) for state in run.states
             if (tick := round(state['now'] * 182 / 1000)) in expected}
    c(route == expected, 'the original movement and power states agree through shutdown and restart', str(route))


@sequence
def dos_damaged_mech_uses_turn_throttle(c):
    """The turn input still supplies the DOS creep throttle after actuator damage."""
    run = _dos_power_replay(c, 'MARYSCN1', 13440)
    expected = {13356: (-382, -21960), 13370: (-381, -21960),
                13384: (-379, -21958), 13412: (-372, -21951)}
    route = {tick: (state['x'], state['z']) for state in run.states
             if (tick := round(state['now'] * 182 / 1000)) in expected}
    c(0 < run.last['gain'] < 1, 'the Mad Dog has actuator damage')
    c(route == expected, 'the original turn progresses despite the actuator damage', str(route))


@sequence
def dos_wall_rebound_survives_zero_step(c):
    """A reverse step that rounds to zero keeps the wall rebound."""
    end = 9114
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='BLONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200', dump='/0.001',
                keys=[(1463 / 182, '5'), (3787 / 182, 'backslash'), (8533 / 182, 'backspace')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                      (5817 / 182, 6041 / 182, 'right'), (6293 / 182, 8029 / 182, 'space'),
                      (8925 / 182, end / 182, 'space')],
                env={'MW2_CLAN': '1', 'MW2_RENDER': '320x200', 'MW2_TEST_FRAME_TICKS': ticks,
                     'SDL_AUDIODRIVER': 'none'},
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 0, 1, 0, 0))})
    expected = {9044: (45571, -29231), 9058: (45571, -29231),
                9072: (45572, -29231), 9086: (45571, -29232)}
    route = {tick: (state['x'], state['z']) for state in run.states
             if (tick := round(state['now'] * 182 / 1000)) in expected}
    c(route == expected, 'the reverse route includes the original one-centimetre rebound', str(route))


@sequence
def dos_terrain_height_uses_fixed_point_normal(c):
    """The fixed-point terrain plane retains the centimetre lost to rounding."""
    end = 4634
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, twist=0, mission='MARYSCN1', dos_look=True,
                mech='firemoth/frm04std', size='320x200', dump='/0.001',
                keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, 3549 / 182, 'left'), (3969 / 182, end / 182, 'space')],
                env={'MW2_CLAN': '1', 'MW2_RENDER': '320x200',
                     'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'})
    expected = {4592: (4737, 4410, -32768), 4606: (4704, 4482, -32673), 4620: (4671, 4553, -32578)}
    route = {tick: (state['x'], state['y'], state['z']) for state in run.states
             if (tick := round(state['now'] * 182 / 1000)) in expected}
    c(route == expected, 'the Firemoth follows the original slope to the centimetre', str(route))


@sequence
def bronze_anvil_native_gunship_laser(c):
    """The trailing gunship fires its lasers past the lead aircraft as in DOS."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=3082 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_AI_AIM_TRACE': '1'})
    lasers = re.findall(r'^aiaim (\d+\.\d+) actor 5 w 23 ', run.out, re.M)
    c('15.87' in lasers and '16.40' in lasers, 'the trailing gunship fires at the recorded times', str(lasers))
    hits = re.findall(r'^.*Wolf-Gunship hits Wolf-Gunship.*$', run.out, re.M)
    c(not hits, 'its laser volley clears the lead aircraft', str(hits))


@sequence
def bronze_anvil_native_satellite_hit(c):
    """The next laser uses the same unit collision shapes as the original satellite pass."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 9398, 19)]))
    run = c.run(secs=9397 / 182 + 0.01, mission='BRONSCN1', dos_look=True,
                mech='timbrwlf/tbr00std', size='640x480', dump='/0.001',
                keys=[(9.65385, '0'), (10.1923, 'a'), (32.3709, 'w'), (38.0082, 'w'),
                      (50.1181, 'f3'), (51.4753, 'f3')],
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_AI_AIM_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    ray = re.search(r'^aiaim 51\.42 actor 0 w 23 hit 1 dist (\d+) .* conv (\d+) ', run.out, re.M)
    impact = re.search(r'^plhit 51\.53 from 0 w 23 group (\d+) right \S+ up (\d+) ', run.out, re.M)
    c(ray and ray.groups() == ('2226', '2226'), 'the tank converges at the original 22.26 m contact',
      str(ray.groups() if ray else None))
    c(impact and impact.groups() == ('8', '629'), 'the laser strikes the left leg at the native height',
      str(impact.groups() if impact else None))


@sequence
def bronze_anvil_native_target_handoff(c):
    """Both DOS star leaders can take the next convoy target after the first helicopter is destroyed."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=6060 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_DEBUG_NODE_TASKS': '1', 'MW2_WATCH_ACTOR': '4'})
    handoffs = [(time, int(actor), int(state), target) for time, actor, state, target in re.findall(
        r'^node task (\d+\.\d+) table [58] kind 0x2 actor (\d+) .* state (\d+) -> 2 target (0x\w+) bronaly1 ',
        run.out, re.M) if float(time) > 25.0]
    c(handoffs == [('26.66', 5, 5, '0x4000d'), ('26.66', 9, 0, '0x4000d'), ('26.80', 4, 0, '0x4000d')],
      'the wingman and the two idle leaders receive the next target in DOS order', str(handoffs))
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    states = [samples.get(tick, {}).get('w_st') for tick in (6035, 6060)]
    c(states == [3, 2], 'the lead gunship switches from attack to target on the DOS tick', str(states))
    final = samples.get(6060, {})
    x, z = (final.get(key, math.inf) for key in ('w_x', 'w_z'))
    c(math.hypot(x + 33041, z + 25072) <= 40, 'the lead gunship stays within 40 cm of the DOS position', str((x, z)))


@sequence
def bronze_anvil_native_circling_waypoint(c):
    """The trailing gunship retains the original waypoint after shared table compaction."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=8173 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '5'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    route = samples.get(8147, {})
    x, z = (route.get(key, math.inf) for key in ('w_goal_x', 'w_goal_z'))
    c(math.hypot(x - 12136, z + 17979) <= 20, 'the rebuilt route keeps the original waypoint', str((x, z)))
    twist = samples.get(8173, {}).get('w_twist', math.inf)
    c(abs(twist - 594127 / 65536) <= 0.25, 'the gunship keeps the recorded torso aim after rebuilding', str(twist))


@sequence
def bronze_anvil_native_tank_avoidance(c):
    """The tank holds its steering between obstacle probes in the DOS recording."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=9459 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '1'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    for tick, x, z, heading in ((9359, -85546, -16348, 16680131), (9384, -85708, -16383, 16533339)):
        sample = samples.get(tick, {})
        seen = tuple(sample.get(k, math.inf) for k in ('w_x', 'w_z', 'w_hd'))
        c(math.hypot(seen[0] - x, seen[1] - z) <= 1 and abs(seen[2] - (heading / 65536 - 360)) <= 0.06,
          'the tank matches the original position and heading at tick %d' % tick, str(seen))


@sequence
def bronze_anvil_native_wreck_bounces(c):
    """Bronze Anvil's wreck pieces and impact chunks bounce in original DOS order."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=5784 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_DEBRIS_TRACE': '2'})
    chunks = [int(body) for body in re.findall(r'^chunk 4827 body (\d+)$', run.out, re.M)]
    c(chunks == list(range(8)), 'the impact chunks take the first eight physics slots', str(chunks))
    bounces = [(int(tick), int(body)) for tick, body in re.findall(r'^debris bounce (\d+) body (\d+)$', run.out, re.M)
               if 4902 <= int(tick) <= 5784]
    expected = [(5538, 2), (5538, 6), (5563, 0), (5661, 11), (5685, 5), (5685, 9), (5710, 6),
                (5710, 7), (5735, 2), (5735, 12), (5759, 6), (5784, 2), (5784, 4), (5784, 6)]
    c(bounces == expected, 'the chunks and wreck fragments bounce on the recorded DOS ticks', str(bounces))


@sequence
def bronze_anvil_native_player_wreck(c):
    """The player wreck's detached toe hits the ground on the destruction update."""
    with open(os.path.join(HERE, 'bron_dos_combat_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=10989 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_DEBRIS_TRACE': '2'})
    c('debris bounce 10989 body 6' in run.out.splitlines(),
      'the player wreck fragment bounces in the native physics slot')


@sequence
def umber_wall_native_takeoff(c):
    """A landing before the player's startup roll shifts both aircraft's timers in stock DOS."""
    check_dos_aircraft_replay(c, 'umber_dos_flight.txt', 'UMBESCN1', ((5, 1, 5), (6, 3, 1)), audio_driver='none')


@sequence
def umber_wall_native_attack_route(c):
    """The two gunships switch from the waypoint to the hangar attack in the native order."""
    check_dos_aircraft_replay(c, 'umber_dos_attack.txt', 'UMBESCN1', ((5, 1, 7), (6, 3, 165)), audio_driver='none')


@sequence
def umber_wall_native_mine_aim(c):
    """The second gunship and a later LRM volley aim at original DOS geometry."""
    end = 61754
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.02, throttle=0, twist=0, mission='UMBESCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '6',
                     'MW2_CLAN': '1', 'SDL_AUDIODRIVER': 'none', 'MW2_DEBRIS_TRACE': '1',
                     'MW2_DAMAGE_LOG': '1'})
    angles = {state['now'] * 182 // 1000: state['w_twist'] for state in run.states if 'w_twist' in state}
    for tick, angle in ((11760, 164524), (11774, 165586), (11802, 167319)):
        twist = angles.get(tick, math.inf)
        c(abs(twist - angle / 65536) <= 0.001, 'the gunship matches the DOS torso aim at tick %d' % tick, str(twist))
    lines = run.out.splitlines()
    c('debris bounce 53452 body 6' in lines,
      'an LRM aimed at the Hovertrain produces the original fragment bounce')
    for location, damage in ((5, '0.113'), (5, '0.012'), (5, '0.132'), (2, '0.277')):
        c('damage unit ai AERO loc %d %s' % (location, damage) in lines,
          'a gunship rebound applies %s damage to DOS location %d' % (damage, location))
    kicks = re.findall(r'^debris kick (55426|55440) body (\d+)$', run.out, re.M)
    c(kicks == [('55426', '0'), ('55426', '1'), ('55440', '1')],
      'gunship collision debris uses the last placed hull and takes its original kicks', str(kicks))
    late_bounces = re.findall(r'^debris bounce (61740|61754) body (\d+)$', run.out, re.M)
    c(late_bounces == [('61754', '13')],
      'the Hovertrain wreck and missile debris take their original physics slots', str(late_bounces))


@sequence
def umber_wall_native_hangar_volley(c):
    """The gunship uses the geometry named by its skeleton and can fire over the roof."""
    tick = 16712
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=0, twist=0, mission='UMBESCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_AI_AIM_TRACE': '1', 'MW2_DEBRIS_TRACE': '1', 'MW2_FX_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    shot = re.search(r'^aiaim 65\.31 actor 5 w 23 hit 1 .*? eye (-?\d+) (\d+) (-?\d+) ', run.out, re.M)
    c(shot is not None and 9700 < int(shot[2]) < 10000,
      'the first gunship fires over the roof at the recorded flight height', str(shot.groups() if shot else None))
    c('debris bounce 16313 body 11' in run.out.splitlines(),
      'the mine assembly launches the shovel fragment in its original physics slot')

    impact = re.search(r'^fx 87\.5s type 1 at (-?\d+),4229,61089$', run.out, re.M)
    c(impact is not None and abs(int(impact[1]) + 16865) <= 1,
      'the angled gunship muzzle places the mine impact at the original coordinates', str(impact[0] if impact else None))
    bounces = re.findall(r'^debris bounce 16712 body (\d+)$', run.out, re.M)
    c(bounces == ['3'], 'only the original fragment bounces on the following update', str(bounces))


@sequence
def rust_heart_native_convoy_sphere(c):
    """A pulse passes the convoy car on the missed shot and hits it on the next recorded update."""
    tick = 20455
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=0, twist=0, mission='WHITSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_FX_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    impacts = [(time, int(x), int(z)) for time, x, z in
               re.findall(r'^fx (112\.[23])s type 1 at (-?\d+),-?\d+,(-?\d+)$', run.out, re.M)]
    car = [(time, x, z) for time, x, z in impacts if abs(x + 41000) < 150 and abs(z + 2400) < 100]
    c(car == [('112.3', -40972, -2403)],
      'only the later pulse clips the convoy car at the recorded location', str(car))


@sequence
def cold_crescent_native_order_dependencies(c):
    """The Terraformer defenders receive their orders on successive DOS updates."""
    tick = 20683
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=0, twist=0, mission='CYANSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_DEBUG_NODE_TASKS': '1', 'SDL_AUDIODRIVER': 'none'})
    orders = re.findall(r'^node task (113\.(?:12|23)) table (\d) kind 0x2 .*? -> 2 target 0x20000 ', run.out, re.M)
    c(orders == [('113.12', '1'), ('113.12', '2'), ('113.12', '4'),
                 ('113.23', '2'), ('113.23', '3'), ('113.23', '4')],
      'the third star receives its attack order one update after the others', str(orders))


@sequence
def golden_spade_native_irregular_steering(c):
    """Movement uses the keyboard ramp from the preceding DOS update."""
    ticks = dos_irregular_frames(4240, startup_end=168, steps=(14, 17, 11, 20, 8, 19, 14))
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=-9, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1765 / 182, '0'), (1882 / 182, 'a'), (3088.5 / 182, 't')],
                hold=[(3265 / 182, 3749.5 / 182, 'space'), (3912.5 / 182, 4161.5 / 182, 'left')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {3938: (20377, -83199, -64.8), 3946: (20318, -83172, -65.1),
                3965: (20181, -83108, -67.6), 3993: (19981, -83019, -73.1),
                4152: (18829, -82907, -121.2), 4171: (18700, -82954, -127.5)}
    actual = {tick: (state['x'], state['z'], state['heading']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the Mad Dog follows the recorded DOS turn through release', str(actual))


@sequence
def golden_spade_native_footstep_range(c):
    """A distant Warhawk's footstep stays outside the original audio range."""
    end = 11069
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (3017 / 182, 't'), (4200.5 / 182, '5')],
                hold=[(3193.5 / 182, 3687.5 / 182, 'space'), (3858.5 / 182, 4105.5 / 182, 'left'),
                      (4561.5 / 182, 5074.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    expected = {10005: (7703, -98188, 0), 10537: (6751, -99364, 0), 10765: (6343, -99868, 0),
                10993: (6105, -100162, 1)}
    positions = {tick: (state['x'], state['z'], state['dead']) for state in run.states
                 if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'the Mad Dog reaches the original checkpoints before it is destroyed', str(positions))
    last_step = next(state for state in run.states if state['now'] * 182 // 1000 == 10993)
    c(last_step['pkey'] == 5.0, 'the wreck finishes its last step on the original update', str(last_step['pkey']))


@sequence
def silver_staff_native_navigation_bearing(c):
    """The Wolf Timber Wolf follows the native navigation bearing in VGA mode."""
    end = 15629
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200', dump='/0.001',
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_WATCH_ACTOR': '2'})
    expected = {5844: (146238, -4672), 11639: (113222, -7765), 15629: (100769, -26738)}
    positions = {tick: (state['w_x'], state['w_z']) for state in run.states
                 if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'the Timber Wolf reaches the recorded DOS positions', str(positions))


@sequence
def golden_spade_native_chunk_spawns(c):
    """The opening debris and the second attacker's firing approach match the DOS capture."""
    with open(os.path.join(HERE, 'gold_dos_chunk_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=3572 / 182 + 0.01, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_DEBRIS_TRACE': '2', 'MW2_WATCH_ACTOR': '1'})
    spawned = [(int(tick), int(body)) for tick, body in re.findall(r'^chunk (\d+) body (\d+)$', run.out, re.M)]
    expected = [(tick, body) for tick, bodies in ((2847, range(4)), (2919, range(4, 8)), (3119, range(8, 12)),
                (3184, range(12, 16)), (3422, (1, 2, 16, 17, 18, 19, 20, 21))) for body in bodies]
    c(spawned == expected, 'opening debris uses the recorded spawn ticks and physics slots', str(spawned))
    sample = next((state for state in run.states if state['now'] * 182 // 1000 == 3572), {})
    x, z, heading = (sample.get(key, math.inf) for key in ('w_x', 'w_z', 'w_hd'))
    c(math.hypot(x - 13016, z + 26468) <= 2 and abs(heading - 165.5554) <= 0.1,
      'the second attacker is in the original firing position at tick 3572', str((x, z, heading)))


@sequence
def golden_spade_native_ai_missile_volley(c):
    """The Warhawk's warning and two overlapping LRM volleys follow the DOS opening."""
    end = 2744
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))},
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_MISSILE_TRACE': '1'})
    warnings = re.findall(r'^mwarn ai (\d+) unit 0 weapon 2 target (-?\d+)$', run.out, re.M)
    c(warnings == [('2282', '-1')], 'the first LRM volley warns the player on the original updated tick', str(warnings))
    releases = [tuple(map(int, row)) for row in
                re.findall(r'^mshot ai (\d+) unit 0 weapon 2 target (-?\d+)$', run.out, re.M)]
    expected = (2282, 2324, 2324, 2366, 2366, 2408, 2408, 2450, 2464, 2506,
                2506, 2548, 2548, 2590, 2590, 2632, 2632, 2674, 2688, 2730)
    c(releases == [(tick, -1) for tick in expected], 'both LRM slots keep the player lock for all twenty releases',
      str(releases))


@sequence
def golden_spade_native_starmate_missile_lock(c):
    """Overlapping LRM volleys keep separate lock states against the starmate."""
    star = bytearray(userstar_with_mate('maddog', 'mdg00std'))
    player = star.index(b'GPS\0')
    mate = star.index(b'GPS\0', player + 4)
    for gps in (player, mate):
        struct.pack_into('<HH', star, gps + 8, 62, 29)  # DOS Mad Dog MEK and skeleton IDs
    end = 2996
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='GOLDSCN1', dos_look=True,
                mech=None, size='640x480', keys=[(1757 / 182, '5')],
                files={'USERSTAR.BWD': star, 'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))},
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_MISSILE_TRACE': '1'})
    warnings = re.findall(r'^mwarn ai (\d+) unit 1 weapon 2 target (-?\d+)$', run.out, re.M)
    c(warnings == [('2254', '0'), ('2436', '0')], 'both warnings use the original starmate and tick', str(warnings))
    releases = [tuple(map(int, row)) for row in
                re.findall(r'^mshot ai (\d+) unit 1 weapon 2 target (-?\d+)$', run.out, re.M)]
    locked = (2296, 2338, 2380, 2422, 2478, 2520, 2562, 2604, 2646, 2702)
    unguided = (2478, 2520, 2562, 2604, 2660, 2702, 2744, 2786, 2828, 2884)
    expected = sorted([(tick, 0) for tick in locked] + [(tick, -2) for tick in unguided], key=lambda shot: shot[0])
    c(releases == expected, 'each volley preserves its own lock and original launch order', str(releases))

    run = c.run('_retaliation', secs=end / 182 + 0.01, throttle=-9, twist=-999,
                mission='GOLDSCN1', dos_look=True, mech=None, size='640x480', keys=[(1757 / 182, '5')],
                hold=[(1673 / 182, 1897 / 182, 'comma'), (2247 / 182, 2281 / 182, 'space')],
                files={'USERSTAR.BWD': star, 'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))},
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_MISSILE_TRACE': '1'})
    c('player hits Falcon Warhawk (GOLDENS1)' in run.out, 'the player provokes the Warhawk with live fire')
    warnings = [tuple(map(int, row)) for row in
                re.findall(r'^mwarn ai (\d+) unit 1 weapon (\d+) target (-?\d+)$', run.out, re.M)]
    c(warnings == [(2226, 21, 0), (2422, 2, 0), (2800, 21, -1), (2870, 21, -1)],
      'the Warhawk redirects its warning to the player when it retaliates', str(warnings))
    releases = [tuple(map(int, row)) for row in
                re.findall(r'^mshot ai (\d+) unit 1 weapon 2 target (-?\d+)$', run.out, re.M)]
    locked = (2464, 2506, 2548, 2590, 2646, 2688, 2730, 2772, 2814, 2870)
    c(releases == [(tick, 0) for tick in locked],
      'the remaining missiles keep tracking the starmate after the warning switches', str(releases))


@sequence
def golden_spade_native_torso_pitch(c):
    """The DOS pitch servo follows the demand stored by the preceding update."""
    end = 1834
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='GOLDSCN1',
                dos_look=True, mech='maddog/mdg00std', size='640x480',
                hold=[(1673 / 182, end / 182, 'up')],
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))},
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_SINK_TRACE': '1'})
    # The native trace reports 16.16 degrees, positive down, at the end of the update.
    expected = {
        1694: (40320, 0), 1708: (120960, 15680), 1722: (241920, 56622),
        1736: (403200, 128682), 1750: (604800, 235439), 1764: (846720, 379079),
    }
    samples = {round(float(t) * 182) + 14: (float(demand), float(pitch)) for t, pitch, demand in
               re.findall(r'^SINK t=([\d.]+).* pitch=([-\d.]+).* dpi=([-\d.]+)', run.out, re.M)}
    for tick, raw in expected.items():
        actual = samples.get(tick)
        c(actual is not None and all(abs(angle + value / 65536) <= 0.0051 for angle, value in zip(actual, raw)),
          f'pitch demand and pose match DOS on tick {tick}', str(actual))


@sequence
def golden_spade_native_ppc_impact(c):
    """The PPC impact, cockpit damage and debris bounces match DOS."""
    with open(os.path.join(HERE, 'gold_dos_ppc_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=4639 / 182 + 0.01, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_AI_AIM_TRACE': '1', 'MW2_DEBRIS_TRACE': '2'})
    impact = re.search(r'^plhit 15\.13 from 0 w 21 group 3 right (-?\d+) up (-?\d+) fwd (-?\d+)', run.out, re.M)
    c(impact is not None, 'the Warhawk PPC hits the center torso at DOS tick 2754',
      next((line for line in run.out.splitlines() if line.startswith('plhit ')), None))
    if impact:
        x, y, z = map(int, impact.groups())
        c(abs(x + 881) <= 2 and abs(y - 931) <= 4 and abs(z - 213) <= 2,
          'the PPC hits at the recorded height and position', str((x, y, z)))
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    initial, damaged = (samples.get(tick, {}) for tick in (3277, 3337))
    c(initial.get('lvl') == '0,0,0' and damaged.get('lvl') == '1,1,2',
      'the three silent arm criticals damage the DOS cockpit instruments on tick 3337',
      str((initial.get('lvl'), damaged.get('lvl'))))
    bounces = [int(tick) for tick in re.findall(r'^debris bounce (\d+) body 4$', run.out, re.M)
               if 3337 <= int(tick) <= 4075]
    c(bounces == [3911, 3997, 4050, 4075], 'the cockpit arm bounces on the recorded DOS ticks', str(bounces))
    slots = list(map(int, re.findall(r'^chunk 4075 body (\d+)$', run.out, re.M)))
    c(slots == [1, 2, 3, 5], 'a slug hitting a Golden Spade structure launches the original four fragments', str(slots))
    missile_bounces = [int(tick) for tick in re.findall(r'^debris bounce (\d+) body 8$', run.out, re.M)
                       if 4600 <= int(tick) <= 4639]
    c(missile_bounces == [4633], 'the LRM impact fragment bounces on the original tick', str(missile_bounces))


@sequence
def golden_spade_native_pulse_repeat(c):
    """The Warhawk repeats a volley after switching away and back between pulses."""
    with open(os.path.join(HERE, 'gold_dos_ppc_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=5071 / 182 + 0.01, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none', 'MW2_AI_AIM_TRACE': '1'})
    pulses = [t for t in re.findall(r'^aiaim (\d+\.\d+) actor 0 w 27 ', run.out, re.M)
              if 27.4 <= float(t) <= 27.9]
    c(pulses == ['27.43', '27.52', '27.77', '27.86'], 'both pulse volleys fire on the recorded ticks', str(pulses))


@sequence
def golden_spade_native_wreck_update(c):
    """The Warhawk stands down on the original update when the player is destroyed."""
    with open(os.path.join(HERE, 'gold_dos_ppc_ticks.txt')) as capture:
        ticks = capture.read()
    run = c.run(secs=6104 / 182 + 0.01, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none',
                     'MW2_WATCH_ACTOR': '1', 'MW2_FX_TRACE': '1', 'MW2_DEBRIS_TRACE': '2'})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    intact, wreck = (samples.get(tick, {}) for tick in (5189, 5215))
    c(intact.get('dead') == 0 and wreck.get('dead') == 1,
      'the Mad Dog is destroyed on tick 5215', str((intact.get('dead'), wreck.get('dead'))))
    c(wreck.get('w_st') == 0, 'the Warhawk drops its destroyed target on the same update', str(wreck.get('w_st')))
    impacts = re.findall(r'^fx 28\.8s type 2 at (.+)$', run.out, re.M)
    c(len(impacts) == 2, 'the next two pulse rounds hit the detached wreckage on tick 5246', str(impacts))
    c('debris bounce 5246 body 7' in run.out.splitlines(),
      'the detached foot bounces after the shots on that update')
    coast = samples.get(5841, {})
    pos = (coast.get('w_x'), coast.get('w_z'))
    c(pos == (17962, -39914), 'the idling Warhawk coasts to the recorded position', str(pos))
    c('debris bounce 6104 body 3' in run.out.splitlines(),
      'an expired effect slot can be reused in time for the recorded wreck fragment rebound')


@sequence
def dos_native_opening_landings(c):
    """The opening landings match the capture when units start above the floor."""
    ticks = ' '.join(map(str, range(168, 1709, 14)))
    env = {'MW2_TEST_FRAME_TICKS': ticks, 'SDL_AUDIODRIVER': 'none'}
    run = c.run('_iron_piston', secs=1386 / 182 + 0.01, throttle=0, twist=0, mission='BLONSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001', env=env)
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    power = tuple(samples.get(tick, {}).get('pow') for tick in (1358, 1372))
    c(power == (1, 2), 'the landing sounds consume the DOS draws before the player starts up', str(power))
    run = c.run('_flame_tongue', secs=882 / 182 + 0.01, throttle=0, twist=0, mission='ORANSCN1', dos_look=True,
                mech='maddog/mdg00std', dump='/0.001', env=env)
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    touch, impact = (samples.get(tick, {}) for tick in (854, 868))
    c(touch.get('y') == 0 and touch.get('vy', 0) < -15 and touch.get('lvy') == 0 and impact.get('lvy', 0) < -15,
      'reaching ground height keeps downward velocity until the recorded impact update',
      str((touch.get('y'), touch.get('vy'), touch.get('lvy'), impact.get('lvy'))))
    run = c.run('_silver_staff', secs=5.1, throttle=0, twist=0, mission='SILVSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001', env=env)
    cameras = {round(s['now'] * 182 / 1000): (s['cam_y'], s['jolt']) for s in run.states}
    expected = {
        728: (931, 0.0), 742: (922, 11.67), 756: (922, 11.67),
        826: (933, -3.55), 854: (934, -5.33), 896: (933, -1.22), 910: (931, 0.0),
    }
    actual = {tick: cameras.get(tick) for tick in expected}
    c(actual == expected, 'the Silver Staff landing jolt counts the original landing frame', str(actual))


@sequence
def scorching_sand_native_bridge_touchdown(c):
    """The integer bridge height preserves the original fall and touchdown."""
    end = 2702
    ticks = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='JENNSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ticks})
    samples = {state['now'] * 182 // 1000: state for state in run.states}
    bridge = samples.get(2128, {})
    touch, impact = (samples.get(tick, {}) for tick in (2674, 2688))
    c(bridge.get('y') == 2625 and bridge.get('gnd') == 2625, 'the tilted bridge has the DOS floor height', str(bridge.get('gnd')))
    c(touch.get('y') == 0 and touch.get('vy', 0) < -12 and touch.get('lvy') == 0 and impact.get('lvy', 0) < -12,
      'reaching the floor keeps downward velocity until the original touchdown update',
      str((touch.get('y'), touch.get('vy'), touch.get('lvy'), impact.get('lvy'))))


@sequence
def scorching_sand_native_missile_convergence(c):
    """The first aim ray uses the spawn position and preserves the DOS missile trajectory."""
    end = 7440
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='JENNSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6689.5 / 182, '7')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6214.5 / 182, 6480.5 / 182, 'left'),
                      (6993.5 / 182, 7677.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_MUZZLE_TRACE': '1', 'MW2_FX_TRACE': '1'})
    c(re.search(r'^muzzle w 7 .* eye 71950 943 -34671 to 31880 943 -4765 tick 7288$', run.out, re.M),
      'the player missile converges at the DOS point')
    c('fx 40.7s type c at 65503,929,-30866' in run.out.splitlines(),
      'the missile bursts at the recorded ground contact')


@sequence
def falcon_trial_native_rebound_debris(c):
    """The player's move and its rebound both kick the same detached part."""
    end = 11734
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='MARYSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 1, 1, 0, 0))},
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6689.5 / 182, '7')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6214.5 / 182, 6480.5 / 182, 'left'),
                      (6993.5 / 182, 7677.5 / 182, 'space')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1', 'MW2_DEBRIS_TRACE': '2'})
    detached = ('limb detach 10974 unit -1 node 30 at -31180 4903 36815 rotation '
                '491667705 -19912818 -214681222 0 534540619 -49581469 215617110 45406831 489533617')
    c(detached in run.out.splitlines(), 'the Firemoth arm detaches with its DOS pre-move transform')
    clocks = [f'{math.ceil((tick - 19) * 1000 / 182) / 1000:.3f}' for tick in (10993, 11012, 11031)]
    kicks = re.findall(r'^SFXLOG (\d+\.\d+) snd 181 ', run.out, re.M)
    counts = [kicks.count(clock) for clock in clocks]
    c(counts == [2, 2, 2], 'each recorded rebound plays two debris cues', str((clocks, kicks)))

    c('debris bounce 11715 body 0' in run.out.splitlines(),
      'the detached part lands on the same update as DOS after the final kick')


@sequence
def falcon_trial_native_touchdown_sounds(c):
    """A walkable-face landing uses the incoming velocity for the DOS touchdown cue."""
    ticks = ' '.join(map(str, range(168, 323, 14)))
    run = c.run(secs=322 / 182 + 0.01, throttle=0, twist=0, mission='MARYSCN1', dos_look=True,
                size='640x480', env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_SFX_LOG': '1'})
    landings = re.findall(r'^SFXLOG 0\.924 snd 230 (.*)$', run.out, re.M)
    c(len(landings) == 2 and 'delay' in landings[1],
      'the fourth Falcon Trial plays the player and nearby opponent touchdown cues', str(landings))


@sequence
def arkham_bridge_native_structure_order(c):
    """Enemy orders and the Stormcrow's pursuit and reverse gait follow the DOS trace."""
    tick = 14584
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=0, twist=0, mission='GREESCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_DEBUG_NODE_TASKS': '1', 'MW2_WATCH_ACTOR': '0',
                     'MW2_DEBRIS_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    goal = re.search(r'^node task .* table 4 .* actor 4 .* greemtn1 at (-?[0-9]+),(-?[0-9]+),(-?[0-9]+) ', run.out, re.M)
    c(goal is not None and tuple(map(int, goal.groups())) == (-202870, 3477, 47653),
      'the same rural structure is assigned as in the DOS capture', str(goal.groups() if goal else None))
    sample = next((state for state in run.states if state['now'] * 182 // 1000 == 1806), {})
    pos = (sample.get('w_x'), sample.get('w_z'))
    c(pos == (-63788, 73550), 'the Stormcrow pursues the moving target after powering up', str(pos))
    sample = next((state for state in run.states if state['now'] * 182 // 1000 == 4362), {})
    pos = (sample.get('w_x'), sample.get('w_z'))
    c(pos == (-63690, 68032), 'the Stormcrow reverses using the gait from the previous controller update', str(pos))
    sample = next((state for state in run.states if state['now'] * 182 // 1000 == 5407), {})
    pos = (sample.get('w_x'), sample.get('w_z'))
    c(pos == (-66435, 64397), 'the Stormcrow takes the recorded route past the offscreen structure', str(pos))
    bounces = re.findall(r'^debris bounce (\d+) body 22$', run.out, re.M)
    c('7459' in bounces and '7402' not in bounces,
      'the detached wreck panel clears the wall and lands on the recorded update', str(bounces))
    bounces = re.findall(r'^debris bounce 7706 body (\d+)$', run.out, re.M)
    c(bounces == ['1'], 'the destroyed structure no longer catches debris on the same update', str(bounces))
    bounces = re.findall(r'^debris bounce (\d+) body 7$', run.out, re.M)
    c('7877' in bounces and '7820' not in bounces,
      'the pavement height preserves the pursuer’s shot and the resulting debris bounce', str(bounces))

    bounces = re.findall(r'^debris bounce 14071 body (\d+)$', run.out, re.M)
    c(bounces == ['2', '6'],
      'the rounded structure centre puts the Kit Fox shot and both bounces on the DOS update', str(bounces))

    bounces = re.findall(r'^debris bounce 14565 body (\d+)$', run.out, re.M)
    c(bounces == ['6'],
      'the autocannon shot beyond the offscreen wreck produces the original bounce', str(bounces))


@sequence
def plum_wine_native_flank_jets(c):
    """The executioner uses its flank point to request jets and releases them when on target."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 8239, 19)]))
    run = c.run(secs=8238 / 182 + 0.01, throttle=0, twist=0, mission='PLUMSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_ANIM_TRACE': '6', 'SDL_AUDIODRIVER': 'none'})
    # The gait reads the jet input on the update after the controller sets it.
    samples = re.findall(r'^anim (38\.69|42\.86|44\.64|45\.16|45\.26)s actor 6 held ([01]) .*', run.out, re.M)
    c(samples == [('38.69', '0'), ('42.86', '0'), ('44.64', '1'), ('45.16', '1'), ('45.26', '0')],
      'jet input follows the recorded flank and facing updates', str(samples))


@sequence
def bronze_anvil_native_detached_mount(c):
    """A detached Gauss mount still takes its carrier's pitch input before its body spins."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 10994, 19)]))
    run = c.run(secs=10993 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_DEBRIS_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    c('debris bounce 10993 body 0' in run.out.splitlines(),
      'the detached Gauss mount lands on the recorded update')


@sequence
def taupe_native_repair_vehicle_rebound(c):
    """The repair vehicle matches the terrain rebounds, avoidance probe and late missile impacts."""
    tick = 16085
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=0, twist=0, mission='TAUPSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '1', 'MW2_FX_TRACE': '1', 'MW2_DEBRIS_TRACE': '1',
                     'SDL_AUDIODRIVER': 'none'})
    expected = {6547: (10308, 26908), 6585: (10495, 26884), 7079: (10224, 25391), 8561: (6414, 19774), 11867: (3155, 20228)}
    actual = {tick: (state.get('w_x'), state.get('w_z')) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the repair vehicle follows the same route past the slope', str(actual))

    effects = re.findall(r'^fx 57\.0s type c at ([^\n]+)$', run.out, re.M)
    c(effects == ['-564,307,17524', '-3342,443,17324'],
      'the mounted launchers send both missiles to the native impact points on the same update', str(effects))

    ground_impacts = re.findall(r'^fx (?:58\.4|58\.8|59\.0)s type c at ([^\n]+)$', run.out, re.M)
    c(ground_impacts == ['7882,0,13713', '10512,0,12547', '8874,0,12622'],
      'three missiles burst where their paths cross ground level', str(ground_impacts))
    bounces = [line for line in run.out.splitlines() if line.startswith('debris bounce 11069 ')]
    c(bounces == ['debris bounce 11069 body 5', 'debris bounce 11069 body 8'],
      'the two recorded debris bodies bounce on the same update as DOS', str(bounces))
    c('debris bounce 13273 body 1' in run.out.splitlines(),
      'the late Gauss impact places its debris at the recorded ground crossing')

    c('fx 88.4s type c at 4493,0,19839' in run.out.splitlines(),
      'the settled repair vehicle changes the grazing missile’s convergence at the original tick')


@sequence
def instant_action_native_weave_avoidance(c):
    """The attack weave respects the obstacle retained by the first avoidance check."""
    scenarios = (
        ('JILLSCN1', {9834: (12231, -46251, 79.1), 10309: (15320, -46026, 87.8)}),
        ('MARYSCN1', {9074: (4374, -31326, 94.6), 9568: (5590, -32832, 161.1)}),
    )
    for mission, expected in scenarios:
        last = max(expected)
        ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, last + 1, 19)]))
        run = c.run(secs=last / 182 + 0.01, throttle=0, twist=0, mission=mission,
                    dos_look=True, mech='maddog/mdg00std', size='640x480', dump='/0.001',
                    env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_WATCH_ACTOR': '0', 'SDL_AUDIODRIVER': 'none'})
        actual = {tick: (state.get('w_x'), state.get('w_z'), state.get('w_hd')) for state in run.states
                  if (tick := state['now'] * 182 // 1000) in expected}
        c(actual == expected, f'{mission} follows the recorded approach after avoiding an obstacle', str(actual))


@sequence
def wolf_trial_native_ground_sparks(c):
    """The ground sparks in the second Wolf Trial match the DOS sound chance rolls."""
    ticks = ' '.join(map(str, range(168, 2101, 14)))
    run = c.run(secs=2100 / 182 + 0.01, throttle=0, twist=0, mission='AMY_SCN1', dos_look=True,
                size='640x480', env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_SFX_LOG': '1', 'MW2_FX_TRACE': '1'})
    sparks = re.findall(r'^fx (\d+\.\d+)s type 9 at ', run.out, re.M)
    sounds = re.findall(r'^SFXLOG (\d+\.\d+) snd 239 ', run.out, re.M)
    c(sparks == ['11.3', '11.5'] and not sounds, 'both ground impacts spark and the original rolls suppress their sounds',
      str((sparks, sounds)))


@sequence
def wolf_trial_native_enemy_jet_sound(c):
    """The opposing mech plays its jump-jet cue and resumes stepping on the DOS updates."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 10348, 19)]))
    run = c.run(secs=10347 / 182 + 0.01, throttle=0, twist=0, mission='AMY_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_SFX_LOG': '1'})
    sounds = re.findall(r'^SFXLOG (\d+\.\d+) snd 223 ', run.out, re.M)
    # SFXLOG uses the clock at the beginning of each recorded update.
    expected = [f'{math.ceil((tick - 19) * 1000 / 182) / 1000:.3f}' for tick in (5027, 5046, 5065)]
    c(sounds[:3] == expected, 'enemy jet sounds start on the recorded update', str(sounds[:3]))
    footsteps = re.findall(r'^SFXLOG 33\.363 snd 259 .*$', run.out, re.M)
    c(len(footsteps) == 2, 'both opposing footstep cues play on tick 6091', str(footsteps))
    collision = [line for line in run.out.splitlines() if line.startswith('SFXLOG 34.407 snd ')]
    c(any(' snd 255 ' in line for line in collision) and not any(' snd 200 ' in line for line in collision),
      'the projectile impact plays without a collision cue for the two NPC Jenners', str(collision))
    c('54.973' in sounds and '55.077' not in sounds,
      'the last jet cue plays on tick 10024 and stops when the next update empties the fuel tank', str(sounds[-5:]))
    landing = re.findall(r'^SFXLOG 56\.748 snd 230 .*$', run.out, re.M)
    c(len(landing) == 1, 'the Jenner lands on the recorded update after fuel exhaustion', str(landing))


def dos_irregular_frames(end_tick, startup_end=322, steps=(13, 21, 9, 26, 14, 17, 22, 11)):
    ticks = list(range(168, startup_end + 1, 14))
    for step in cycle(steps):
        ticks.append(ticks[-1] + step)
        if ticks[-1] >= end_tick:
            return ticks


@sequence
def sable_flame_irregular_slope_contact(c):
    """The Mad Dog hits the hill, reverses and starts its next attack on the recorded updates."""
    ticks = dos_irregular_frames(15511, startup_end=3108)
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=-9, twist=0, mission='SABLSCN1', dos_look=True,
                size='640x480', dump='/0.001', mech='timbrwlf/tbr00std', keys=[(1757 / 182, '0'), (1855 / 182, 'a')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_WATCH_ACTOR': '1', 'SDL_AUDIODRIVER': 'none',
                     'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    expected = {13050: (-42941, 15421, 3), 13072: (-42644, 15386, 3), 13083: (-42697, 15357, 3),
                13096: (-42713, 15336, 3), 14559: (-46413, 12644, 3), 14580: (-46523, 12550, 3),
                14692: (-47085, 12025, 3), 15280: (-48739, 9726, 2), 15466: (-47857, 11105, 2),
                15477: (-47801, 11194, 3), 15511: (-47609, 11504, 3)}
    states = {tick: (state['w_x'], state['w_z'], state['w_st']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(states == expected, 'the Mad Dog follows the original slope contact, reverse and attack path', str(states))


@sequence
def taupe_native_jet_sound_origin(c):
    """The distant Kit Fox uses the original jet cue and keeps its footing at a terrain seam."""
    ticks = dos_irregular_frames(12930)
    run = c.run(secs=ticks[-1] / 182, throttle=0, twist=0, mission='TAUPSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SFX_LOG': '1',
                     'MW2_SFX_SIMCLOCK': '1', 'MW2_WATCH_ACTOR': '5'})
    first = re.findall(r'^SFXLOG (59\.\d+) snd 223 vol [\d.]+ delay ([\d.]+) pan ([\d.]+)', run.out, re.M)
    c(first[:2] == [('59.572', '1.500', '0.30'), ('59.687', '1.500', '0.30')],
      'the first audible jet cues use the recorded nozzle position', str(first[:2]))

    expected = {11696: (-34653, 69), 11710: (-34652, 68), 12907: (-26429, 3904)}
    actual = {tick: (state['w_x'], state['w_z']) for state in run.states
              if (tick := state['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the Kit Fox follows its DOS route across the terrain seam', str(actual))


@sequence
def bronze_anvil_native_scenery_audio_order(c):
    """Scenery and detached parts use the DOS audio order."""
    ticks = [*range(168, 3109, 14), *range(3127, 8961, 19)]
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SFX_LOG': '1',
                     'MW2_SFX_SIMCLOCK': '1', 'MW2_DEBRIS_TRACE': '1'})
    loops = re.findall(r'^LOOPLOG 0\.000 task \d+ (\w+) run 1 vol \d+ rate (\d+)$', run.out, re.M)
    c(loops == [('helicptr', '11686'), ('jettaxi', '11466')],
      'the helicopter and dropship consume the first two scenery audio draws in DOS order', str(loops))
    c('debris bounce 2506 body 4' in run.out.splitlines(),
      'the ground vehicle muzzle puts the Gauss impact debris on the recorded bounce update')

    sounds = re.findall(r'^SFXLOG 48\.709 snd (181|251) ', run.out, re.M)
    c(sounds == ['181', '251'], 'the tank kicks its detached turret before the laser impact cue', str(sounds))


@sequence
def nova_native_player_jet_cadence(c):
    """The Nova asks for the authored jet cue on each powered update."""
    ticks = range(168, 2815, 14)
    run = c.run(secs=2814 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='nova/nva00std', size='640x480', dump='/0.001', hold=[(1869 / 182, 2093 / 182, 'j')],
                files=full_effects_cfg(),
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SFX_LOG': '1'})
    cues = re.findall(r'^SFXLOG ([\d.]+) snd 223 vol 0\.40 pan -[\d.]+$', run.out, re.M)
    c(len(cues) == 16 and cues[:2] == ['10.308', '10.385'] and cues[-1:] == ['11.462'],
      'all 16 updates request the cockpit jet cue from the left nozzle', str(cues))
    expected = {1876: 0, 1890: 6, 1904: 25, 2100: 843, 2240: 1282, 2800: 0}
    actual = {tick: state['y'] for state in run.states if (tick := state['now'] * 182 // 1000) in expected}
    c(actual == expected, 'the rise, coast and landing match the original height checkpoints', str(actual))

    # DOS queues Up on ticks 2450 and 2604. Sample the held key on those updates
    # so the controller records the demand on ticks 2464 through 2604.
    run = c.run('_aim', secs=2800 / 182 + 0.01, throttle=0, twist=0, mission='BRONSCN1', dos_look=True,
                mech='nova/nva00std', size='640x480', dump='/0.001',
                hold=[(1869 / 182, 2093 / 182, 'j'), (2443 / 182, 2597 / 182, 'up')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'SDL_AUDIODRIVER': 'none'})
    frames = {round(s['now'] * 182 / 1000): s for s in run.states}
    expected_camera = {
        2576: (-104183, 647, -23166, -7.95), 2590: (-104184, 628, -23166, -21.91),
        2604: (-104186, 616, -23167, -24.51), 2618: (-104188, 606, -23169, -23.26),
        2632: (-104190, 600, -23170, -21.53), 2646: (-104192, 597, -23170, -19.66),
        2660: (-104192, 596, -23171, -17.82), 2674: (-104193, 596, -23171, -16.12),
        2688: (-104193, 596, -23171, -14.58), 2702: (-104193, 596, -23171, -14.73),
        2716: (-104193, 594, -23171, -16.90), 2730: (-104193, 594, -23172, -18.22),
        2744: (-104193, 594, -23172, -19.03),
    }
    diffs = {}
    for tick, native in expected_camera.items():
        actual = tuple(frames.get(tick, {}).get(k) for k in ('cam_x', 'cam_y', 'cam_z', 'campitch'))
        if actual != native:
            diffs[tick] = (native, actual)
    c(not diffs, 'the Nova combines torso tilt and landing jolt at the native camera positions', str(diffs))


@sequence
def amethyst_native_detached_arm_contact(c):
    """An upward rebound into the floor retires the detached arm's collider."""
    ticks = dos_irregular_frames(7900)
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=0, twist=0, mission='AMY_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_AI_AIM_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    pulses = re.findall(r'^aiaim (4[23]\.\d+) actor 0 w 25 ', run.out, re.M)
    c(pulses[:2] == ['43.07', '43.36'],
      'the enemy releases its first two pulses at the original times after the arm lands', str(pulses))


@sequence
def golden_spade_native_lethal_impact(c):
    """A lethal missile retains the DOS player-torso impact flags."""
    ticks = dos_irregular_frames(6150)
    run = c.run(secs=ticks[-1] / 182, throttle=0, twist=0, mission='GOLDSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.01',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_FX_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    impacts = re.findall(r'^plfx 33\.57 group \d+ type (\d+)$', run.out, re.M)
    c(run.last['dead'] == 1 and impacts == ['16', '16', '17'],
      'two laser hits and the lethal missile use the original player impact types', str(impacts))


@sequence
def scorching_sand_native_descent_brake(c):
    """The lead Jenner uses its jets to arrest a fast descent below the DOS altitude limit."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 5674, 19)]))
    run = c.run(secs=5673 / 182 + 0.01, throttle=0, twist=0, mission='BROWSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_ANIM_TRACE': '4'})
    sample = re.search(r'^anim 20\.21s actor 4 held (\d) vy (\S+) fuel \d+ jet (\d) y (\d+) ', run.out, re.M)
    held, speed, jet, height = sample.groups() if sample else (0, 0, 0, 0)
    c((int(held), int(jet)) == (1, 1) and -13.2 < float(speed) < -12.8 and 7750 < int(height) < 8000,
      'the Jenner is airborne with its held descent jet at the recorded checkpoint', str(sample.groups() if sample else None))
    running = re.findall(r'^anim 31\.(?:07|17)s actor 4 held 0 .*? y 0 ground 0 throttle 1\.00 key (\S+) \(seq 1\)$',
                         run.out, re.M)
    c(running == ['13.83', '14.00'], 'the grounded Jenner advances to the recorded running key', str(running))


@sequence
def scorching_sand_native_jump_fire(c):
    """The airborne Jenner picks its weapon before deciding how to finish the jump."""
    tick = 15629
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, tick + 1, 19)]))
    run = c.run(secs=tick / 182 + 0.01, throttle=0, twist=0, mission='BROWSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_AI_AIM_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    shots = re.findall(r'^aiaim (85\.\d+) actor 4 w (\d+) hit \d+ dist .*$', run.out, re.M)
    c(('85.77', '25') in shots, 'the Jenner releases the selected missile during its jump', str(shots))


@sequence
def aquiline_fire_native_structure_edge(c):
    """An AI pulse volley strikes the recorded edge of the industrial structure."""
    ticks = ' '.join(map(str, [*range(168, 3109, 14), *range(3127, 9360, 19)]))
    run = c.run(secs=9359 / 182 + 0.01, throttle=0, twist=0, mission='AQUASCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480',
                env={'MW2_TEST_FRAME_TICKS': ticks, 'MW2_FX_TRACE': '1', 'MW2_DEBRIS_TRACE': '1',
                     'SDL_AUDIODRIVER': 'none', 'MW2_ANIM_TRACE': '1'})
    hits = re.findall(r'^fx 33\.[89]s type 1 at (\d+),(\d+),(\d+)$', run.out, re.M)
    expected = ((125500, 910, 57694), (125661, 912, 57817))
    c(len(hits) == 2 and all(abs(int(a) - b) <= 3 for hit, point in zip(hits, expected) for a, b in zip(hit, point)),
      'both pulses strike the structure at the recorded contacts', str(hits))
    c('debris bounce 7022 body 0' in run.out.splitlines(),
      'the cockpit arm keeps its skeleton rotation and lands on the DOS update')
    bounces = re.findall(r'^debris bounce 8751 body (\d+)$', run.out, re.M)
    c(bounces == ['2', '6', '9'], 'an expired chunk retains its moving body and makes the first bounce', str(bounces))
    gait = re.findall(r'^anim 51\.(?:32|42)s actor 1 .*? key (\S+) \(seq 0\)$', run.out, re.M)
    c(gait == ['6.78', '7.00'], 'the follower finishes the step on the recorded update', str(gait))


@sequence
def irens_native_ammo_critical(c):
    """An ammo blast starts before the resulting location loss and instrument damage."""
    tick = 9245
    ticks = [*range(168, 3109, 14), *range(3127, tick + 20, 19)]
    run = c.run(secs=ticks[-1] / 182 + 0.01, throttle=0, twist=0, mission='IRENSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SFX_LOG': '1'})
    clock = f'{math.ceil((tick - 19) * 1000 / 182) / 1000:.3f}'
    cues = [line for line in run.out.splitlines() if line.startswith(f'SFXLOG {clock} snd 188 ')]
    c(len(cues) == 2, 'the direct ammo cue and the explosion cue play during the impact update', str(cues))
    states = {round(state['now'] * 182 / 1000): state for state in run.states}
    before, after = states.get(tick - 19, {}), states.get(tick, {})
    c(before.get('gone') == 0 and after.get('gone') == 0x12 and after.get('dhits') == '3,0',
      'the blast strips the right torso and arm and damages three instrument groups',
      str((before.get('gone'), after.get('gone'), after.get('dhits'))))


@sequence
def dos_heat_cookoff_detaches_limb_on_current_update(c):
    """The cook-off's detached limb starts moving before the controller frame ends."""
    tick = 7518
    frames = ' '.join(map(str, range(168, tick + 1, 14)))
    run = c.run(secs=tick / 182 + 0.01, twist=0, mission='JENNSCN1', dos_look=True,
                mech='strmcrow/stm01std', size='320x200',
                keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                      (5817 / 182, 6041 / 182, 'right'), (6293 / 182, tick / 182, 'space')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '320x200',
                     'MW2_DEBRIS_TRACE': '1', 'SDL_AUDIODRIVER': 'none'})
    bounces = [int(t) for t in re.findall(r'^debris bounce (\d+) body 0$', run.out, re.M) if int(t) >= 7154]
    c(bounces == [7448, 7490], 'the detached limb reaches the floor on the original two bounces', str(bounces))


@sequence
def dos_second_shot_pool_keeps_debris_geometry(c):
    """Bouk Obelisk reuses the authored chunk mesh for each physics body."""
    end = 10108
    frames = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, twist=0, mission='RUSTSCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200',
                keys=[(1463 / 182, '5'), (3787 / 182, 'backslash'), (8533 / 182, 'backspace')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                      (5817 / 182, 6041 / 182, 'right'), (6293 / 182, 8029 / 182, 'space'),
                      (8925 / 182, end / 182, 'space')],
                env={'MW2_CLAN': '1', 'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '320x200',
                     'MW2_DEBRIS_TRACE': '1', 'SDL_AUDIODRIVER': 'none'},
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 0, 1, 0, 0))})
    bounces = [(int(tick), int(body)) for tick, body in re.findall(r'^debris bounce (\d+) body (13|14)$', run.out, re.M)
               if 10024 <= int(tick) <= 10066]
    c(bounces == [(10038, 14), (10052, 13)], 'both chunks bounce on the recorded updates', str(bounces))


@sequence
def dos_convergence_uses_current_actor_gait(c):
    """The convergence ray sees the Jenner's arm in its current animation pose."""
    end = 6916
    frames = ' '.join(map(str, range(168, end + 1, 14)))
    run = c.run(secs=end / 182 + 0.01, twist=0, mission='AMY_SCN1', dos_look=True,
                mech='maddog/mdg00std', size='320x200',
                keys=[(1463 / 182, '5'), (3787 / 182, 'backslash')],
                hold=[(1771 / 182, 1897 / 182, 'right'), (2275 / 182, 3213 / 182, 'space'),
                      (3367 / 182, 3549 / 182, 'left'), (3969 / 182, 5327 / 182, 'space'),
                      (5817 / 182, 6041 / 182, 'right'), (6293 / 182, end / 182, 'space')],
                env={'MW2_TEST_FRAME_TICKS': frames, 'MW2_RENDER': '320x200',
                     'MW2_MUZZLE_TRACE': '1', 'SDL_AUDIODRIVER': 'none'},
                files={'MW2DIF.CFG': bytes((0, 0, 1, 1, 0, 1, 0, 0))})
    aim = re.findall(r'^muzzle w 26 .* to (-?\d+) (-?\d+) (-?\d+) tick 6874$', run.out, re.M)
    c(aim == [('75981', '991', '-62665')] * 2, 'both shots use the original convergence point', str(aim))


@sequence
def irens_native_retreat_landing(c):
    """A mech keeps retreating after its rebound touches a walkable face."""
    end = 12285
    ticks = [*range(168, 3109, 14), *range(3127, end + 1, 19)]
    run = c.run(secs=end / 182 + 0.01, throttle=-9, twist=0, mission='IRENSCN1', dos_look=True,
                mech='maddog/mdg00std', size='640x480', dump='/0.001',
                keys=[(1757 / 182, '0'), (1883 / 182, 'a'), (4922.5 / 182, 't'), (6651.5 / 182, '5')],
                hold=[(5207.5 / 182, 5948.5 / 182, 'space'), (6233.5 / 182, 6499.5 / 182, 'right'),
                      (7088.5 / 182, 7791.5 / 182, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)),
                     'MW2_WATCH_ACTOR': '0'})
    expected = {12209: (51899, -28479), 12228: (51941, -28502), 12247: (52011, -28542)}
    positions = {tick: (state['w_x'], state['w_z']) for state in run.states
                 if (tick := state['now'] * 182 // 1000) in expected}
    c(positions == expected, 'the enemy continues along its recorded retreat after the rebound', str(positions))


@sequence
def firemoth_native_masc_drive(c):
    """The Firemoth applies MASC on the move after its controller samples the stride."""
    ticks = [*range(168, 3109, 14), *range(3127, 5199, 19)]
    run = c.run(secs=5198 / 182 + 0.01, twist=0, mission='YELLSCN1', dos_look=True,
                mech='firemoth/frm00std', size='640x480', dump='/0.001',
                keys=[(9.66, '0'), (10.36, 'v')],
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks)), 'MW2_SFX_LOG': '1'})
    expected = {
        1904: (360418, 0, 346293),
        1918: (360498, 0, 346094),
        5179: (385967, 1, 282711),
        5198: (386119, 0, 282333),
    }
    positions = {round(state['now'] * 182 / 1000): (state['x'], state['y'], state['z']) for state in run.states}
    actual = {tick: positions.get(tick) for tick in expected}
    c(actual == expected, 'the Firemoth reaches the recorded positions at engagement and landing', str(actual))
    loops = re.findall(r'^LOOPLOG (\d+\.\d+) task \d+ jettaxi run \d+ vol (\d+) rate (\d+)$', run.out, re.M)
    c(loops[-2:] == [('9.154', '9', '11907'), ('9.231', '3', '10143')],
      'the dropship loop stays in range through the last original update', str(loops[-2:]))


@sequence
def firemoth_dos_masc_can_malfunction(c):
    run = c.run(secs=65, twist=0, mission='YELLSCN1', dos_look=True, mech='firemoth/frm00std',
                size='320x200', dump='/0.5', keys=[(9.66, '0'), (10.36, 'v')],
                env={'MW2_SFX_LOG': '1', 'MW2_SFX_SIMCLOCK': '1'})
    failure = run.msg_time('MASC malfunction')
    if c(failure is not None and 48000 <= failure <= 65000, 'sustained MASC use can fail', str(failure)):
        prior = run.before(failure / 1000)
        later = run.at(failure / 1000 + 3)
        c(later['kmh'] < prior['kmh'] - 15 and later['throttle'] > 0.95,
          'failure drops the speed boost while the throttle stays up', str((prior['kmh'], later['kmh'])))
    c(re.search(r'^SFXLOG .* snd 201 ', run.out, re.M) is not None, 'the failure plays its sound')


@sequence
def dos_native_driven_path(c):
    """Check the original walking, steering and stopping path with the same controller inputs."""
    ticks = [*range(168, 3109, 14), *range(3127, 4401, 19)]

    def command_at(tick):
        return (tick + ticks[ticks.index(tick) - 1]) / (2 * 182)

    checkpoints = (2338, 2618, 3355, 4400)
    paths = {
        'TNJ1SCN1': ((16723, 8745), (16459, 9147), (12173, 19026), (7590, 30058)),
        'AMY_SCN1': ((78093, -80343), (76473, -78743), (72059, -74668), (67622, -70675)),
        'YELLSCN1': ((361662, 343159), (362962, 341080), (369494, 340483), (376102, 340279)),
    }
    for mission, expected in paths.items():
        run = c.run('_' + mission, secs=4400 / 182 + 0.01, mission=mission, dos_look=True, mech='maddog/mdg00std',
                    size='640x480', dump='/0.001', keys=[(command_at(1764), '0'), (command_at(3944), '1')],
                    hold=[(command_at(2338), command_at(2618), 'left'), (command_at(2884), command_at(3355), 'space')],
                    env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
        positions = {round(state['now'] * 182 / 1000): (state['x'], state['z']) for state in run.states}
        actual = tuple(positions.get(tick) for tick in checkpoints)
        c(actual == expected, f'{mission} reaches the original horizontal positions', str(actual))


@sequence
def dos_training_instructor_finishes_patrol(c):
    """Both lesson 2 instructors finish their patrol without acquiring the player."""
    ticks = [*range(168, 3109, 14), *range(3127, 10424, 19)]
    keys = [(3514 / 364, '0'), (3766 / 364, 'a'), (9845 / 364, 't'), (13303 / 364, '5')]
    hold = [(10415 / 364, 11897 / 364, 'space'), (12467 / 364, 12999 / 364, 'right'),
            (14177 / 364, 15583 / 364, 'space')]
    expected = {10024: (-62130, -21712, 0), 10062: (-62337, -21850, 0),
                10176: (-62749, -22127, 0), 10290: (-62878, -22214, 0), 10404: (-62912, -22237, 0)}
    for mission in ('TNJ2SCN1', 'TNW2SCN1'):
        run = c.run('_' + mission, secs=ticks[-1] / 182 + 0.01, mission=mission, dos_look=True,
                    mech='maddog/mdg00std', size='640x480', throttle=-9, twist=0, dump='/0.001',
                    keys=keys, hold=hold, env={'SDL_AUDIODRIVER': 'none', 'MW2_WATCH_ACTOR': '0',
                                             'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
        positions = {round(state['now'] * 182 / 1000): (state['w_x'], state['w_z'], state['w_st'])
                     for state in run.states if 'w_x' in state}
        actual = {tick: positions.get(tick) for tick in expected}
        c(actual == expected, f'{mission} instructor coasts to the original stopping position', str(actual))


@sequence
def dos_training_turret_mount_and_selection(c):
    """The lesson 5 turret can revisit a mounted gun and drops a volley aimed from a missing mount."""
    ticks = [*range(168, 3109, 14), *range(3127, 10557, 19)]
    keys = [(3514 / 364, '0'), (3766 / 364, 'a'), (9845 / 364, 't'), (13379 / 364, '7')]
    hold = [(10415 / 364, 11897 / 364, 'space'), (12429 / 364, 12961 / 364, 'left'),
            (13987 / 364, 15355 / 364, 'space')]
    for mission, expected in (('TNJ5SCN1', None), ('TNW5SCN1', '56.44')):
        run = c.run('_' + mission, secs=ticks[-1] / 182 + 0.01, mission=mission, dos_look=True,
                    mech='maddog/mdg00std', size='640x480', throttle=-9, twist=0, keys=keys, hold=hold,
                    env={'SDL_AUDIODRIVER': 'none', 'MW2_AI_AIM_TRACE': '1',
                         'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
        first = re.search(r'^aiaim (\d+\.\d+) actor 5 w 23 ', run.out, re.M)
        actual = first[1] if first else None
        c(actual == expected, f'{mission} uses the same first projectile update as DOS', str(actual))


@sequence
def dos_native_training_result(c):
    """Fly the same successful Cadet Training route in DOS and check the debrief record."""
    ticks = [*range(168, 3109, 14), *range(3127, 29700, 19)]
    run = c.run(secs=160, mission='TNJ1SCN1', dos_look=True, mech='maddog/mdg00std', dump='/1',
                keys=[((1750 + 1764) / 364, '4'), ((1848 + 1862) / 364, 'a')], files=voice_off_cfg(),
                env={'MW2_SFX_SIMCLOCK': '1', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    c(run.tag('over') is not None, 'training hands off to the debrief')
    with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as f:
        report = f.read()
    c(struct.unpack_from('<4s4i', report) == (b'MW2M', 4, 0, 137, 2), 'DOS records success at 137 seconds')
    expected = ((1, 0, 60, b'Nav Alpha '), (1, 60, 86, b'Nav Beta '),
                (1, 86, 107, b'Nav Gamma '), (8, 123, 137, b'Nav Delta - Bay 5 '))
    for i, (priority, start, end, label) in enumerate(expected):
        row = struct.unpack_from('<5i32s', report, 20 + i * 52)
        c(row[:5] == (1, priority, start, end, 1) and row[5].rstrip(b'\0') == label,
          f'objective {i + 1} matches the DOS report', str(row))
    for _, _, _, label in expected:
        caption = label.decode().strip() + ' successful.'
        c(run.msg_time(caption) is None, f'{caption} stays off the training HUD')
    expected_stats = bytearray(80)
    struct.pack_into('<6H', expected_stats, 0x38, 1, 2, 0, 0, 126, 0)
    c(career(run) == expected_stats, 'normal exit status and deployment totals match the DOS career record')

    idle = c.run('_instructor', secs=9473 / 182 + 0.01, mission='TNJ1SCN1', dos_look=True,
                 mech='maddog/mdg00std', throttle=0, twist=0,
                 env={'SDL_AUDIODRIVER': 'none', 'MW2_ANIM_TRACE': '1',
                      'MW2_TEST_FRAME_TICKS': ' '.join(str(tick) for tick in ticks if tick <= 9473)})
    frame = re.search(r'^anim 52\.05s actor 1 .* key (\d+\.\d+) \(seq 1\)$', idle.out, re.M)
    c(frame is not None and frame[1] == '15.00', 'the instructor reaches the stopping footstep on the DOS update')


@sequence
def dos_training_skips_alpha_without_completing_lesson(c):
    """The selector can visit Beta and Gamma before Alpha without advancing the lesson."""
    ticks = [*range(168, 3109, 14), *range(3127, 13400, 19)]
    keys = [(1757 / 182, '0'), (1911 / 182, 'n'), (2065 / 182, 'n'),
            (2219 / 182, 'a'), (24019 / 364, 'ctrl+q')]
    run = c.run(secs=74, mission='TNJ1SCN1', dos_look=True, throttle=-9, twist=0,
                keys=keys, dump='/0.25', files=voice_off_cfg(),
                env={'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    for when, visited, position in ((33.75, 4, (4044, 62741)), (58.0, 12, (18970, 45857))):
        state = run.at(when)
        observed = (state.get('navseen'), state.get('x'), state.get('z'), state.get('outcome'))
        c(observed == (visited, *position, 0), 'the later waypoint is visited while the mission stays active', str(observed))
    with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as f:
        report = f.read()
    expected = struct.pack('<4s4i', b'MW2M', 3, 0, -1, 0)
    for start, label in ((0, b'Nav Alpha '), (-1, b'Nav Beta '), (-1, b'Nav Gamma ')):
        expected += struct.pack('<5i32s', 0, 1, start, -1, 1, label)
    c(report == expected.ljust(2516, b'\0'), 'the original abort report leaves all three primary objectives unfinished')


@sequence
def dos_native_combat_result(c):
    """Fire the original Wolf Trial input sequence and compare both debrief files."""
    ticks = [*range(168, 3109, 14), *range(3127, 13180, 19)]
    run = c.run(secs=72, mission='AMY_SCN1', dos_look=True, mech='maddog/mdg00std',
                throttle=0, twist=0, size='640x480', dump='/0.5',
                hold=[((1778 + 1792) / 364, (3830 + 3849) / 364, 'space')],
                keys=[((7611 + 7630) / 364, 'ctrl+alt+e')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as f:
        report = f.read()
    expected = struct.pack('<4s4i5i32s', b'MW2M', 1, 0, 47, 3, 0, 1, 0, -1, 1, b'Destroy First Mech Star')
    c(report == expected.ljust(2516, b'\0'), 'the mission report records the original 47-second failure')
    stats = bytearray(80)
    for offset, value in {18: 6144, 26: 7424, 28: 512, 34: 1, 42: 24, 50: 29,
                          54: 1, 56: 1, 60: 4, 64: 26}.items():
        struct.pack_into('<H', stats, offset, value)
    c(career(run) == stats, 'deployment, shot, hit and ejection counts match the DOS career report')


@sequence
def aquiline_fire_native_career_result(c):
    """Keep DOS hit credit across location loss in the stationary Mad Dog replay."""
    ticks = [*range(168, 3109, 14), *range(3127, 11640, 19)]
    run = c.run(secs=ticks[-1] / 182 + 0.01, mission='AQUASCN1', dos_look=True,
                mech='maddog/mdg00std', throttle=0, twist=0, size='640x480',
                env={'SDL_AUDIODRIVER': 'none', 'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as f:
        report = f.read()
    expected = struct.pack('<4s4i', b'MW2M', 3, 0, 43, 3)
    expected += struct.pack('<5i32s', 0, 1, -1, -1, 1, b'Inspect Dropship Wreckage To    ')
    expected += struct.pack('<5i32s', 0, 1, -1, -1, 1, b'Destroy Dropship Wreckage After ')
    expected += struct.pack('<5i32s', 0, 2, -1, -1, 0, b'Destroy All Enemy Units In The  ')
    expected += b'Area'  # The final DOS caption continues past the fixed record.
    c(report == expected.ljust(2516, b'\0'), 'the mission report matches the original 43-second failure')
    stats = bytearray(80)
    for offset, value in {27: 56, 34: 1, 50: 56, 52: 1, 56: 1, 60: 6, 62: 5, 64: 95}.items():
        stats[offset] = value
    c(career(run) == stats, 'the career record includes all 56 original hits')


@sequence
def dos_native_training_wreck_result(c):
    """The instructor's second pulse still hits the wreck and counts in the DOS debrief."""
    ticks = [*range(168, 3109, 14), *range(3127, 7900, 19)]
    run = c.run(secs=43, mission='TNJ4SCN1', dos_look=True, mech='maddog/mdg00std',
                throttle=0, twist=0, size='640x480',
                hold=[((1778 + 1792) / 364, (3830 + 3849) / 364, 'space')],
                env={'SDL_AUDIODRIVER': 'none', 'MW2_FX_TRACE': '1',
                     'MW2_TEST_FRAME_TICKS': ' '.join(map(str, ticks))})
    c('fx 19.2s type 1 at -18282,1022,5078' in run.out, 'the last pulse hits the detached part at its DOS position')
    with open(os.path.join(OUT, run.name, 'game', 'MW2MSN.CFG'), 'rb') as f:
        report = f.read()
    expected = struct.pack('<4s4i', b'MW2M', 2, 0, 19, 3)
    expected += struct.pack('<5i32s', 0, 0, -1, -1, 0, b'Meet Instructor at Nav Gamma ')
    expected += struct.pack('<5i32s', 0, 1, 0, -1, 1, b'Destroy Drone Mech ')
    c(report == expected.ljust(2516, b'\0'), 'the mission report records the original 19-second failure')
    stats = bytearray(80)
    for offset, value in {18: 2560, 22: 2304, 26: 6912, 34: 1, 42: 10, 46: 9,
                          50: 27, 52: 1, 56: 1, 58: 1, 60: 1, 64: 126}.items():
        struct.pack_into('<H', stats, offset, value)
    c(career(run) == stats, 'hits and deployment totals match the DOS career report')


def main():
    global GLVIEW, VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument('-j', type=int, default=max(1, min(4, (os.cpu_count() or 2))))
    ap.add_argument('--glview', default=os.environ.get('GLVIEW', GLVIEW))
    ap.add_argument('--only', default='')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('-v', action='store_true')
    a = ap.parse_args()
    GLVIEW, VERBOSE = os.path.abspath(a.glview), a.v
    if a.list:
        for f in SEQUENCES:
            print('%-36s %s' % (f.__name__, (f.__doc__ or '').split('\n')[0]))
        return 0
    for p in (GLVIEW, os.path.join(GAME, '3d', 'models.prj'), os.path.join(GTEST, 'USERSTAR.BWD')):
        if not os.path.exists(p):
            print('setup missing: %s (MW2_GAME_DIR / MW2_GTEST / --glview)' % p)
            return 2
    sel = [f for f in SEQUENCES if not a.only or f.__name__ in a.only.split(',')]
    os.makedirs(OUT, exist_ok=True)

    def one(f):
        c = Check(f.__name__)
        t0 = time.time()
        try:
            f(c)
        except Abort:
            pass
        except Exception as x:   # a broken check is a failure, not a crash of the suite
            import traceback
            c.fails.append('exception: %r %s' % (x, traceback.format_exc().splitlines()[-3:]))
        return c, time.time() - t0

    t0, nfail = time.time(), 0
    with cf.ThreadPoolExecutor(max_workers=a.j) as ex:
        for c, dt in ex.map(one, sel):
            ok = not c.fails
            nfail += not ok
            print('%s  %-36s %5.1fs' % ('PASS' if ok else 'FAIL', c.name, dt), flush=True)
            for m in c.fails:
                print('      - ' + m)
            for m in c.notes:
                print('      note: ' + m)
            if VERBOSE:
                for r in c.results:
                    print('      log: %s' % os.path.join(OUT, r.name, 'log.txt'))
    print('%d sequences, %d failed, %.0f s' % (len(sel), nfail, time.time() - t0))
    return 1 if nfail else 0


if __name__ == '__main__':
    sys.exit(main())



