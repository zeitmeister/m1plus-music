"""The Soulseek page (patch/soulseek.c, docs/modules/soulseek.md "The page"), the compiled payload under Unicorn with the program's files made by the test: the asset, the way through the modes,
every command written, every state of a download, the program started and kept awake, bad files, the page's end. The program itself is tested by test/soulseek.py."""
import os, random
from harness import *   # noqa: F401,F403
import awtk_ui, pod_ui
import pod_search as PS

DIR, KILL, WIN = '/run/m1plus-slsk', '/mnt/mmc/m1plus-off', 0x24200000
PID, COMM = {DIR + '/pid': b'77\n'}, {'/proc/77/comm': b'm1plus-slsk\n'}
UI = os.path.join('rootfs', 'release', 'assets', 'default', 'raw', 'ui', 'm1plus_soulseek.bin')
NAMES = ('btn_return', 'btn_backtoplayer', 'sk_field', 'sk_pill0', 'sk_pill1', 'sk_head', 'sk_sub', 'sk_listview', 'sk_view', 'sk_status', 'sk_hint', 'label_row_title', 'label_row_sub')
DOWN, UP, ABORT, PAINT, DESTROY = (O[k] for k in ('EVT_POINTER_DOWN', 'EVT_POINTER_UP', 'EVT_POINTER_ABORT', 'EVT_AFTER_PAINT', 'EVT_DESTROY'))
LIST_Y, LIST_H, ROW_H = PS.SE_LIST_Y, PS.SE_LIST_H, PS.SE_ROW_H
RUN = '/usr/bin/m1plus-slsk >/dev/null 2>&1 </dev/null &'
RESULTS = ''.join(f'R\t5\t{n}\t{kb}\t{kbps}\t{hz}\t{bits}\t{slot}\t900\t{q}\t3\t{ext}\t{title}\tanna\n' for n, kb, kbps, hz, bits, slot, q, ext, title in (
    (11, 372736, 0, 48000, 24, 1, 0, 'flac', 'Plastic Bouquet [24-48]'), (12, 80000, 320, 0, 0, 0, 4, 'mp3', 'Plastic Bouquet'), (1, 9000, 0, 44100, 16, 0, 0, 'flac', 'One')))
FILES = 'O\t5\t0\nF\t225\t23347\t01. Isn\'t It.flac\nF\t0\t900\t02. Two.flac\n'


def S(link=1, searching=0, gen=4, n=0, answers=0, why=''): return f'S\t{link}\t{searching}\t{gen}\t{n}\t{answers}\t{why}\n'
def J(i=1, state=2, done=3, songs=11, have=102400, all_=204800, rate=99, place=0, others=2, title='Plastic Bouquet', user='anna', text=''):
    return f'J\t{i}\t{state}\t{done}\t{songs}\t{have}\t{all_}\t{rate}\t{place}\t{others}\t{title}\t{user}\t{text}\n'


class Page(ListMachine):
    def __init__(self, state=None, running=True, **fs):
        super().__init__()
        self.window = WIN
        for n in NAMES: Machine.widget(self, n)
        win = self.alloc(0x80)
        self.sv = self.widgets['sk_scrollview'] = self.alloc(0x100)
        self.view = self.widgets['sk_view']
        for off, v in ((0, 0), (4, 0), (8, 320), (0xc, 450), (0x44, 0)): self.setword(win + off, v)
        for w, y, hh, parent in ((self.widgets['sk_listview'], LIST_Y, LIST_H, win), (self.sv, 0, LIST_H, self.widgets['sk_listview']), (self.view, 0, LIST_H, self.sv)):
            for off, v in ((0, 0), (4, y), (8, 320), (0xc, hh), (0x44, parent)): self.setword(w + off, v)
        self.live_scroll = frozenset({self.sv})
        self.canvas = self.alloc(0x80)
        if running: self.fs.update({**PID, **COMM, DIR + '/cmd': b''})
        if state is not None: self.put('state', state)
        self.log = []

    def put(self, name, text): self.fs[f'{DIR}/{name}'] = text.encode()
    def run(self, f, **kw):
        self.calls = []
        r = self.call(f, count=60000000, **kw)
        self.log += self.calls
        return r
    def open(self): return self.run(PSYMS['soulseek_open']) & 0xffffffff
    def tick(self, n=1):
        for _ in range(n): self.run(PSYMS['sk_tick'], a0=0)
    def new(self, state): self.put('state', state); self.tick()
    def told(self):
        """The commands since the last look, without the heartbeat."""
        out = [x for x in self.fs.get(DIR + '/cmd', b'').decode().split('\n') if x and x != 'here']
        self.fs[DIR + '/cmd'] = b''
        return out
    def text(self, n): return self.wtext.get(self.widgets[n], '').encode('latin-1').decode('utf-8', 'replace')
    def shown(self, n): return bool(self.props.get((self.widgets[n], 'visible'), 1))
    def live(self, n): return self.shown(n) and bool(self.props.get((self.widgets[n], 'sensitive'), 1))
    def pills(self): return [self.text(n) for n in ('sk_pill0', 'sk_pill1') if self.live(n)]
    def press(self, n):
        fn, ctx = self.bound[(self.widgets[n], O['EVT_CLICK'])]
        self.run(fn, a0=ctx, a1=0)
    def paint(self):
        ev = self.alloc(0x40); self.u.mem_write(ev, bytes(0x40)); self.setword(ev + O['EVENT_PAINT_CANVAS'], self.canvas)
        self.fills, self.texts = [], []
        fn, ctx = self.bound[(self.view, PAINT)]
        self.run(fn, a0=ctx, a1=ev)
        return [t for t, _ in self.texts]
    def rows(self):
        t = self.paint(); n = len(t) // 2
        return list(zip(t[:n], t[n:]))
    def pointer(self, kind, x, y):
        e = self.alloc(0x40); self.u.mem_write(e, bytes(0x40)); self.setword(e, kind)
        self.setword(e + O['PE_X'], x); self.setword(e + O['PE_Y'], y + LIST_Y)
        fn, ctx = self.bound[(self.view, kind)]
        self.run(fn, a0=ctx, a1=e)
    def tap(self, r): self.pointer(DOWN, 100, r * ROW_H + 30); self.pointer(UP, 102, r * ROW_H + 33)
    def search(self, text):
        self.run(PSYMS['sk_searched'], a0=self.cstr(text))
    def systems(self): out = [c[1] for c in self.log if c[0] == 'system']; self.log = []; return out


def asset_tests(ctx):
    expect = ctx.expect
    page = next(p for p in pod_pages.PAGES if p.key == 'm1plus_soulseek')
    root = pod_ui.build_soulseek_page(page)
    built = awtk_ui.parse(open(os.path.join(ctx.workdir, UI), 'rb').read()) if hasattr(ctx, 'workdir') else root
    names = {}
    def walk(w, y):
        if w.get('name'): names[w.get('name')] = (w, y + w.y)
        for c in w.children: walk(c, y + w.y)
    walk(built, 0)
    expect(all(n in names for n in NAMES + ('sk_scrollview',)), 'every widget the payload looks up is there')
    expect(all(names[n][0].h >= 36 and names[n][1] + names[n][0].h <= 450 for n in ('sk_field', 'sk_pill0', 'sk_pill1')), 'the buttons are big enough and inside the window')
    expect([r.label for r in pod_pages.ITEMS][-1] == 'Soulseek' and pod_pages.ITEMS[-1].action == pod_pages.ACT_SOULSEEK, 'the menu item')


def open_tests(ctx):
    expect = ctx.expect
    m = Page(running=False)
    expect(m.open() == 0 and m.systems() == [RUN] and m.text('sk_status') == 'Connecting…', 'opened: the program is started, the page waits')
    m.tick(22); expect(m.text('sk_hint') == 'Is Wi-Fi on?', 'after a while without a connection: the hint')
    m = Page(S()); m.open()
    expect(m.systems() == [] and b'here\n' in m.fs[DIR + '/cmd'] and m.text('sk_status') == 'No downloads', 'it runs already: not started again, told that the page is open')
    m.fs[DIR + '/cmd'] = b''; m.tick(16)
    expect(m.fs[DIR + '/cmd'].count(b'here') == 2, 'told again every eight ticks')
    for n in list(m.fs): del m.fs[n]
    m.tick(8); expect(m.systems() == [RUN] and m.text('sk_status') == 'Connecting…', 'it died: started again')
    m = Page(); m.fs[KILL] = b''
    expect(m.open() == 0xffffffff and not m.systems(), 'the kill switch: no page, no program')
    m = Page(S()); del m.widgets['sk_view']
    expect(m.open() == 0xffffffff, 'an asset that is not ours: no page')
    for why, title, hint in (('NOLOGIN', 'No login yet', 'soulseek.txt'), ('INVALIDPASS', "Can't log in", 'Wrong password'), ('this account logged in somewhere else', "Can't log in", 'somewhere else')):
        m = Page(S(2, why=why)); m.open(); m.log = []
        expect(m.text('sk_status') == title and hint in m.text('sk_hint'), f'{why}: said plainly')
        m.press('sk_field'); expect(not any(c[0] == 'window_open' for c in m.log), 'no search without a login')


def search_tests(ctx):
    expect = ctx.expect
    m = Page(S()); m.open(); m.told()
    m.search('plastic bouquet'); m.tick()
    expect(m.told() == ['search plastic bouquet'] and m.text('sk_field') == 'plastic bouquet' and m.text('sk_status') == 'Searching…', 'the search is sent')
    m.new(S(searching=3, gen=5)); m.tick(4)
    expect(m.told()[:1] == ['search plastic bouquet'], 'too soon for the server: sent again')
    m.new(S(searching=1, gen=6, answers=12)); m.tick(6)
    expect(m.told() == [] and m.text('sk_hint') == '12 users answered', 'it runs: not sent again, the answers counted')
    m.put('results', RESULTS); m.new(S(searching=2, gen=5, n=3))
    r = m.rows()
    expect(r == [('Plastic Bouquet [24-48]', 'FLAC 24/48 · free · 11 songs · 364…'), ('Plastic Bouquet', 'MP3 320 · queue · 12 songs · 78 MB'), ('One', 'FLAC · 1 song · 8.7 MB')], f'a row for each result ({r})')
    m.pointer(DOWN, 100, 30); m.pointer(UP, 100, 90); m.pointer(DOWN, 100, 30); m.pointer(ABORT, 0, 0); m.pointer(UP, 100, 30); m.tap(3)
    expect(m.told() == [], 'a drag, a taken gesture and the empty space open nothing')
    m.tap(0)
    expect(m.told() == ['open 5 0'] and m.text('sk_head') == 'Plastic Bouquet [24-48]' and not m.live('sk_field') and m.pills() == [], 'a tap asks for the songs')
    m.put('files', FILES); m.tick()
    expect(m.rows() == [("01. Isn't It.flac", '3:45 · 22 MB'), ('02. Two.flac', '0.8 MB')] and m.pills() == ['Download Album'], f'the songs and the pill ({m.rows()})')
    m.tap(1); expect(m.told() == ['get 5 0 1'], 'a tap on a song: that one')
    expect(m.rows()[0] == ('Last search', 'plastic bouquet · 3 found'), 'then the downloads, with a way back')
    m.tap(0); m.tap(0); m.told(); m.press('sk_pill0'); expect(m.told() == ['get 5 0'], 'the pill: all of it')
    m.tap(0); m.tap(2); m.press('btn_return'); expect(len(m.rows()) == 3, 'Back: the results'); m.press('btn_return'); expect(m.rows()[0][0] == 'Last search', 'Back: the downloads')
    m.log = []; m.press('btn_return'); expect(any(c[0] == 'navigator_back' for c in m.log), 'Back: out')
    m.tap(0); m.new(S(0)); expect(m.text('sk_status') == 'Connection lost', 'the results are gone with the connection')
    m = Page(S(searching=2, gen=5)); m.open(); m.search('x'); m.new(S(searching=2, gen=6)); m.tick(2)
    expect(m.text('sk_status') == 'Nothing found', 'nothing found')


def job_tests(ctx):
    expect = ctx.expect
    line = lambda **k: (lambda m: (m.open(), m.rows()[0][1])[1])(Page(S() + J(**k)))
    for k, want in (({'state': 0}, 'Connecting to anna'), ({'state': 1, 'place': 33}, 'Number 33 in the queue'), ({'state': 1}, 'In the queue'), ({}, '3 of 11 · 99 KB/s · 200 MB'), ({'state': 3}, 'Done'),
                    ({'state': 3, 'text': '9 of 11 songs'}, '9 of 11 songs'), ({'state': 4, 'text': 'refused: Banned'}, 'Failed: refused: Banned'), ({'state': 5}, 'Which artist? Tap to choose')):
        got = line(**k); expect(got == want, f'{k}: {got}')
    m = Page(S() + J() + J(i=2, title='New', state=1)); m.open(); m.told()
    expect([r[0] for r in m.rows()] == ['New', 'Plastic Bouquet'] and any(f[3] == 144 for f in m.fills), f'the newest first, with half a progress line ({m.fills})')
    m.tap(1)
    expect(m.text('sk_head') == 'Plastic Bouquet' and m.text('sk_sub') == 'anna' and m.pills() == ['Cancel', 'Other User'] and ('99 KB/s', 'Speed') in m.rows(), 'a download: its figures and the pills')
    m.press('sk_pill1'); expect(m.told() == ['other 1'], 'another user')
    m.new(S() + J(others=0)); expect(m.pills() == ['Cancel'], 'nobody else: no pill for it')
    m.press('sk_pill0'); expect(m.told() == ['cancel 1'] and m.live('sk_field'), 'cancelled: back to the list')
    m.new(S() + J(state=4, text='x')); m.tap(0); m.press('sk_pill1'); expect(m.pills() == ['Remove', 'Try Again'] and m.told() == ['again 1'], 'failed: again')
    m.new(S()); expect(m.live('sk_field') and m.pills() == [], 'the job went away under the page: the list')
    m = Page(S() + J(state=5) + 'C\t1\tA\nC\t2\tno\nC\t1\tVarious Artists\n'); m.open(); m.told(); m.tap(0)
    expect([r[0] for r in m.rows()] == ['A', 'Various Artists'] and m.text('sk_sub') == 'Which artist?', 'the artists of this album')
    m.tap(1); expect(m.told() == ['artist 1 1'] and m.live('sk_field'), 'the choice is sent')


def rough_tests(ctx):
    expect, r = ctx.expect, random.Random(4)
    good = S(searching=2, gen=5, n=3) + J() + J(i=2, state=5) + 'C\t2\tA\n'
    m = Page(good); m.put('results', RESULTS); m.put('files', FILES); m.open()
    for i in range(60):   # files cut or damaged anywhere, too long, without an end
        for name, text in (('state', good), ('results', RESULTS), ('files', FILES)):
            b = bytearray(text.encode())
            for _ in range(r.randrange(4)): b[r.randrange(len(b))] = r.choice(b'\t\n0-9Z\xff')
            m.fs[f'{DIR}/{name}'] = bytes(b[:r.randrange(len(b) + 1)]) * r.choice((1, 1, 30))
        m.tick(); m.paint(); m.tap(r.randrange(6))
        if r.random() < .5: m.press('btn_return')
    expect(True, 'damaged files: no crash')
    m = Page(S() + ''.join(J(i=i, title='T' * 400, user='U' * 200, text='X' * 400) for i in range(1, 13))); m.open()
    expect(len(m.rows()) == 6, 'long names and twelve downloads')
    fn, c = m.bound[(m.window, DESTROY)]; m.run(fn, a0=c, a1=0)
    expect(any(x[0] == 'timer_remove' for x in m.log), 'the end: the timer is gone')
    m.log = []; m.tick(); expect(not m.log, 'a stray tick does nothing')


def tick_tests(ctx):
    expect = ctx.expect
    awake = lambda m: [c[1:] for c in m.calls if c[0] == 'reset_poweroptions_timer']
    def ticks(m, n):
        out = []
        for _ in range(n): m.calls = []; m.call(PSYMS['slsk_tick']); out += awake(m)
        return out
    m = Page(S())
    expect(not ticks(m, 20), 'never opened: the tick does nothing')
    m.open()
    expect(ticks(m, 12) == [(1, 1, 0)] * 12, 'running: standby and auto power-off set again every tick, the screen not')
    m.setword(pod.DATA['SYSTEM_BAR'][0], m.alloc(0x80)); m.calls = []; m.call(PSYMS['bp_capacity'], count=400000)
    expect(awake(m) == [(1, 1, 0)], 'the status bar tick (bp_capacity) runs it')
    del m.fs['/proc/77/comm']
    expect(len(ticks(m, 5)) < 5 and not ticks(m, 20), 'it ended: standby as usual within five ticks')


SECTIONS = [asset_tests, open_tests, search_tests, job_tests, rough_tests, tick_tests]


def run(ctx):
    for f in SECTIONS: f(ctx)
