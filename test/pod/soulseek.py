"""Settings > Developer > Soulseek Test (patch/soulseek.c, docs/modules/soulseek.md "On the player"): the switch, the process it shows, and the tick that keeps standby away."""
from harness import *

PID, COMM, KILL = '/run/m1plus-slsk.pid', '/proc/77/comm', '/mnt/mmc/m1plus-off'
RUNNING = {PID: b'77\n', COMM: b'm1plus-slsk\n'}


def systems(m): return [c[1] for c in m.calls if c[0] == 'system']
def awake(m): return [c[1:] for c in m.calls if c[0] == 'reset_poweroptions_timer']


def ticks(m, n):   # how often standby was put off (the machine's call log starts again with every call)
    out = []
    for _ in range(n): m.call(PSYMS['slsk_tick']); out += awake(m)
    return out


def switch_tests(ctx):
    expect, P = ctx.expect, pod_pages
    S = P.DEVELOPER_PAGE
    i = next(k for k, r in enumerate(S.rows) if r.action == P.ACT_SLSK)
    expect(P.row_kind(S.rows[i]) == 'switch' and i == len(S.rows) - 1, 'a switch row, the last of the Developer page')

    def page(files):
        m = Machine()
        names = ['btn_return', 'btn_backtoplayer'] + [f'pod_row{k}' for k in range(len(S.rows))] + [f'pod_switch{k}' for k, r in enumerate(S.rows) if P.row_kind(r) == 'switch']
        m.widgets = {n: 0x30000000 + 0x100 * k for k, n in enumerate(names)}
        m.fs.update(files)
        dev = next(k for k, r in enumerate(P.SETTINGS_PAGE.rows) if r.arg == P.DEVELOPER_PAGE_INDEX and r.action == P.ACT_PAGE)
        m.call(PSYMS['on_row'], a0=PSYMS[f'pod_rows_{P.SETTINGS_PAGE_INDEX}'] + 12 * dev, count=3000000)
        return m

    def shown(m): return [c[2] for c in m.calls if c[0] == 'image_base_set_image' and c[1] == m.widgets[f'pod_switch{i}']]
    m = page({})
    expect(shown(m) == ['sset_off'] and not systems(m), 'opening the page starts nothing; the switch is off')
    m.calls = []; m.click(f'pod_row{i}')
    expect(shown(m) == ['sset_on'] and systems(m) == ['/usr/bin/m1plus-slsk >/dev/null 2>&1 </dev/null &'], f'a tap starts the program in the background ({systems(m)})')
    m.fs.update(RUNNING); m.calls = []; m.click(f'pod_row{i}')
    expect(shown(m) == ['sset_off'] and systems(m) == ['killall m1plus-slsk'], 'a second tap ends it')
    expect(shown(page(RUNNING)) == ['sset_on'], 'the page opened while it runs: on')
    expect(shown(page({PID: b'77\n', COMM: b'sh\n'})) == ['sset_off'], 'a pid file left behind, the number another process now: off')


def tick_tests(ctx):
    expect = ctx.expect
    m = Machine()
    expect(not ticks(m, 20) and not m.calls, 'never started: the tick does nothing')
    m.call(PSYMS['slsk_toggle']); m.fs.update(RUNNING)
    expect(ticks(m, 12) == [(1, 1, 0)] * 12, 'running: standby and auto power-off set again every tick, the screen not')
    del m.fs[COMM]
    expect(len(ticks(m, 5)) < 5 and not ticks(m, 20), 'it ended: standby as usual within five ticks')
    m = Machine(); m.setword(pod.DATA['SYSTEM_BAR'][0], m.alloc(0x80)); m.call(PSYMS['slsk_toggle']); m.calls = []
    m.call(PSYMS['bp_capacity'], count=400000)
    expect(awake(m) == [(1, 1, 0)], 'the status bar tick (bp_capacity) runs it')
    m.fs[KILL] = b''; m.calls = []
    m.call(PSYMS['bp_capacity'], count=400000)
    expect(not awake(m), 'with /mnt/mmc/m1plus-off: not')


SECTIONS = [switch_tests, tick_tests]


def run(ctx):
    for f in SECTIONS: f(ctx)
