"""Fix Artists (patch/fixartist.c, docs/modules/fixartists.md): the compiled payload under Unicorn, its SQL run by a real SQLite with stock's table, the program's answers made by the test.
The program itself is tested by test/tagfix.py."""
import random, sqlite3
from harness import *   # noqa: F401,F403

SK = sibling('soulseek')

DIR, CARD = '/run/m1plus-tagfix', '/mnt/mmc/.m1plus'
IN, OUT, RESULT, UNDO, KILL = DIR + '/in', DIR + '/out', CARD + '/tagfix-result', CARD + '/tagfix-undo', '/mnt/mmc/m1plus-off'
COLS = 'filename,fileurl,album,songer,style,name,composer,albumsonger,year,track,cd_num,time,time_end,time_create,Initial,bitdepth,samprate'
M = '/mnt/mmc/Music/'
SONGS = [   # path, album, artist, album artist, title
    ('Old/One/1.flac', 'One', 'Old', '', 'a'), ('A/Hits/1.flac', 'Hits', 'A', 'A', 'x'), ('B/Hits/1.flac', 'hits', 'B', 'B', 'y'), ('A/Two/CD1/1.flac', 'Two', 'A', 'A', 'z'), ('A/Two/CD 2/1.flac', 'Two', 'A feat. Q', 'A', 'w'),
    ('mp3/1.mp3', 'Lossy', 'M', 'M', 'm'), ('no/1.flac', '', 'N', '', 'n'), ("Cz/It's/1.flac", "It's", "Cz & O'F", "Cz & O'F", 'one'), ("Cz/It's/2.flac", "It's", 'Cz feat. K', "Cz & O'F", "t'wo"), ("Cz/It's/3.flac", "It's", 'Cz feat. L', "Cz & O'F", 'three')]


class Page(SK.Page):
    def __init__(self, songs=SONGS):
        super().__init__(running=False)
        for n in list(self.widgets):
            if n.startswith('sk_'): self.widgets['fa_' + n[3:]] = self.widgets[n]
        self.db = sqlite3.connect(':memory:', isolation_level=None)
        for t in ('songtable', 'myfav', 'recentplay', 'oftenplay'): self.db.execute(f'create table {t}(id INTEGER PRIMARY KEY AUTOINCREMENT,{COLS})')   # (no playlist yet)
        for p, al, ar, aa, ti in songs: self.add('songtable', M + p, al, ar, aa, ti)
        self.dirs |= {CARD, CARD + '/covers'}; self.sql = []
    def add(self, table, path, al, ar, aa, ti, cue=0):
        self.db.execute(f'insert into {table}({COLS}) values(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)', (path.rsplit('/')[-1], path, al, ar, '', ti, '', aa, 2020, 1, 1, cue, cue, 0, 65, 16, 44100))
    def _hook(self, u, address, size, _):
        if self.handlers.get(address) != 'toolsQueryDbTable': return super()._hook(u, address, size, _)
        u.reg_write(UC_MIPS_REG_V0, self.query(self.read_cstr(u.reg_read(UC_MIPS_REG_A1)).encode('latin-1').decode('utf-8', 'surrogateescape')) & 0xffffffff)
        u.reg_write(UC_MIPS_REG_PC, u.reg_read(UC_MIPS_REG_RA))
    def query(self, sql):
        """As stock: the statements run, each row becomes a record in *tools_pdeq_directory; -1 when SQLite refuses."""
        self.sql.append(sql); rows = []
        try:
            if sql.startswith('select'): rows = self.db.execute(sql).fetchall()
            else: self.db.executescript(sql)
        except sqlite3.Error:
            if self.db.in_transaction: self.db.execute('rollback')
            return -1
        tmp = pod.DATA['PDEQ_TOOLS_TMP'][0]
        if not self.word(tmp): self.setword(tmp, self.new_deque())
        out = []
        for i, name, path, al, ar, _style, ti, _co, aa, _y, track, _cd, t0, t1, *_rest in rows:
            r = self.record(album=al, artist=ar, path=path, title=ti, name=name, rid=i); self.setword(r + O['REC_TRACK'], track)
            self.setword(r + O['REC_CUE_START'], t0); self.setword(r + O['REC_CUE_END'], t1); out.append(r)
        self.deques[self.word(tmp)] = out
        return len(out)
    def open(self): return self.run(PSYMS['fixart_open']) & 0xffffffff
    def tick(self, n=1):
        for _ in range(n): self.run(PSYMS['fa_tick'], a0=0)
    def answer(self, text, path=OUT, running=False):
        """The program has written its report."""
        self.fs[path] = text.encode()
        if running: self.fs.update({DIR + '/pid': b'77\n', '/proc/77/comm': b'm1plus-tagfix\n'})
        else: self.fs.pop(DIR + '/pid', None)
        self.tick()
    def text(self, n): return super().text(n.replace('sk_', 'fa_'))
    def names(self): return self.db.execute('select fileurl,songer,albumsonger,name from songtable order by id').fetchall()
    def typed(self, f, text): self.run(PSYMS[f], a0=self.cstr(text))


def list_tests(ctx):
    expect = ctx.expect
    m = Page(); expect(m.open() == 0, 'opens')
    r = m.rows()
    expect(r == [("It's", '3 artists · Cz feat. L'), ('Two', 'A feat. Q'), ('hits', 'B'), ('Hits', 'A'), ('One', 'Old')] or [x[0] for x in r] == ["It's", 'Two', 'hits', 'Hits', 'One'], f'the FLAC albums, the newest first, discs as one, two of a name as two ({r})')
    expect(r[0][1].startswith('3 artists'), 'an album with several artists says so')
    m.typed('fa_searched', 'HIT'); expect([x[0] for x in m.rows()] == ['hits', 'Hits'] and m.text('fa_field') == 'HIT', 'the search')
    m.typed('fa_searched', 'zzz'); expect(m.text('fa_status') == 'Nothing found', 'nothing found')
    m.press('btn_return'); expect(len(m.rows()) == 5, 'Back: all albums'); m.log = []
    m.press('btn_return'); expect(any(c[0] == 'navigator_back' for c in m.log), 'Back: out')
    m = Page([]); m.open(); expect(m.text('fa_status') == 'No FLAC albums', 'an empty library')
    m = Page(); m.fs[KILL] = b''; expect(m.open() == 0xffffffff, 'the kill switch')


def merge_tests(ctx):
    expect = ctx.expect
    m = Page(); m.add('myfav', M + "Cz/It's/2.flac", "It's", 'Cz feat. K', '', "t'wo"); m.open(); m.systems()
    m.tap(0)
    want = ''.join(M + f"Cz/It's/{i}.flac\n" for i in (1, 2, 3))
    s = m.systems()
    expect(len(s) == 1 and s[0].startswith(f'/usr/bin/m1plus-tagfix list {IN} {OUT} ') and s[0].endswith('&') and m.fs[IN].decode() == '\n0\n' + want, f'the album\'s songs go to the program ({s}, {m.fs[IN]})')
    expect(m.text('fa_head') == "It's" and m.text('fa_status') == 'Reading tags…', 'it waits')
    m.answer("N\t1\tCz & O'F\nN\t1\tCz feat. K\nB\t3\t3\nD\n")
    expect(m.rows() == [("Cz & O'F", '1 song'), ('Cz feat. K', '1 song'), ('Another name…', 'Type it yourself')], f'the names ({m.rows()})')
    m.tap(0); s = m.systems()
    expect(' plan ' in s[0] and m.fs[IN].decode() == "Cz & O'F\n1\n" + want, 'a name: the preview, guests into the titles')
    m.answer("T\tt'wo\tt'wo (feat. K)\nB\t3\t3\nD\n")
    expect(m.rows() == [("Cz & O'F", 'Artist of all 3 songs'), ("t'wo (feat. K)", "t'wo")] and m.pills() == ['Merge Artists', 'Keep Titles'], f'the preview ({m.rows()}, {m.pills()})')
    before = m.names()
    m.press('fa_pill1'); expect(' plan ' in m.systems()[0] and m.fs[IN].startswith(b"Cz & O'F\n0\n"), 'titles kept'); m.answer('B\t3\t2\nD\n')
    expect(m.pills() == ['Merge Artists', 'Add Guests'] and ('1 left as they are', 'Not readable as FLAC') in m.rows(), 'and back; a song that is no FLAC is named')
    m.press('fa_pill1'); m.answer("T\tt'wo\tt'wo (feat. K)\nB\t3\t3\nD\n"); m.systems()
    cover = lambda artist: f"{CARD}/covers/r{m.call(PSYMS['cc_key_of'], a0=m.cstr(artist), a1=m.cstr(chr(73) + 't' + chr(39) + 's')) & 0xffffffff:08x}-168.jpg"
    was, now_ = cover('Cz feat. K'), cover("Cz & O'F"); m.fs[was] = b'jpeg'; m.files[was] = 4
    m.press('fa_pill0'); s = m.systems()
    expect(f' fix {IN} {RESULT} {UNDO} ' in s[0] and m.text('fa_status') == 'Merging…' and m.names() == before, 'the merge starts; the database waits')
    m.answer('P\t1\t3\n', RESULT, running=True); expect(m.text('fa_hint') == '1 of 3 songs', 'progress')
    m.log = []; m.press('btn_return'); expect(m.text('fa_status') == 'Merging…' and not any(c[0] == 'navigator_back' for c in m.log), 'Back waits for the end')
    f = lambda i, t: f"F\t{M}Cz/It's/{i}.flac\tCz & O'F\tCz & O'F\t{t}\n"
    m.fs[UNDO] = b'x'
    m.answer('P\t3\t3\n' + f(1, 'one') + f(2, "t'wo (feat. K)") + f"E\t{M}Cz/It's/3.flac\tthe card is full\nD\n", RESULT)
    now = m.names()
    expect([x[1:] for x in now[-3:]] == [("Cz & O'F", "Cz & O'F", 'one'), ("Cz & O'F", "Cz & O'F", "t'wo (feat. K)"), ('Cz feat. L', "Cz & O'F", 'three')] and now[:-3] == before[:-3], f'the database has the new names of the changed songs only ({now[-3:]})')
    expect(m.db.execute('select songer,name from myfav').fetchall() == [("Cz & O'F", "t'wo (feat. K)")], 'the favourites too')
    expect(m.fs.get(now_) == b'jpeg' and was not in m.fs, 'the cached cover follows the name')
    expect(RESULT not in m.fs and m.rows() == [('2 songs changed', 'Undo is at the top of the album list'), ('3.flac', 'the card is full')] and m.pills() == ['Done'], f'the result ({m.rows()})')
    m.press('fa_pill0'); expect(m.rows()[0] == ('Undo last merge', 'Puts the old tags back'), 'Undo is offered')
    m.tap(0); s = m.systems(); expect(' undo ' in s[0] and m.text('fa_head') == 'Undo last merge', 'undo starts')
    del m.fs[UNDO]; m.answer(f"P\t1\t1\nF\t{M}Cz/It's/2.flac\tCz feat. K\t\tt'wo\nD\n", RESULT)
    expect(m.names()[-2][1:] == ('Cz feat. K', '', "t'wo") and m.rows()[0] == ('1 song changed', 'The old tags are back'), f'and the database follows ({m.names()[-2]})')


def late_tests(ctx):
    expect = ctx.expect
    line = f'P\t1\t1\nF\t{M}Old/One/1.flac\tNew\tNew\ta\n'
    m = Page(); m.fs[RESULT] = (line + 'D\n').encode(); m.open()
    expect(m.names()[0][1:] == ('New', 'New', 'a') and RESULT not in m.fs and m.rows()[-1][1] == 'New', 'a merge whose end nobody saw: done when the page opens')
    m = Page(); m.fs[RESULT] = line.encode(); m.open(); expect(m.names()[0][1] == 'New', 'one cut short: the songs it changed')
    # the page closes during the work: the status bar's tick does the rest
    m = Page(); m.open(); m.tap(4); m.answer('N\t1\tOld\nB\t1\t1\nD\n'); m.tap(0); m.answer('B\t1\t1\nD\n'); m.press('fa_pill0'); m.answer('P\t0\t1\n', RESULT, running=True)
    fn, c = m.bound[(m.window, O['EVT_DESTROY'])]; m.run(fn, a0=c, a1=0)
    tick = lambda n: [m.run(PSYMS['fixart_tick']) for _ in range(n)]
    m.log = []; tick(6); expect(m.names()[0][1] == 'Old' and len([x for x in m.log if x[0] == 'reset_poweroptions_timer']) == 6, 'still at work: no standby')
    m.fs[RESULT] = (line + 'D\n').encode(); del m.fs[DIR + '/pid']; tick(4); m.log = []; tick(9)
    expect(m.names()[0][1] == 'New' and RESULT not in m.fs and not m.log, 'finished: the database is written once, then the tick rests')
    m = Page(); m.log = []; tick(9); expect(not m.log, 'never used: the tick does nothing')


def refuse_tests(ctx):
    expect = ctx.expect
    m = Page(); m.add('songtable', M + 'cue/a.flac', 'Cue', 'C', '', 't', cue=5); m.open(); m.systems(); m.tap(0)
    expect(not m.systems() and 'CUE' in m.text('fa_hint'), 'a CUE album is refused')
    m = Page(); m.open(); m.systems()
    m.play([m.record(path=M + "Cz/It's/2.flac")], 0); m.tap(0)
    expect(not m.systems() and 'playing' in m.text('fa_hint'), 'the playing album is refused'); m.press('btn_return'); m.tap(1)
    expect(len(m.systems()) == 1, 'another one is not')
    m = Page(); m.open(); m.tap(0); m.tick(12); expect(m.text('fa_status') == 'Not now', 'the program does not start: said')
    long, m = 'Å' * 100, Page(); m.open(); m.tap(0); m.answer(f'N\t3\t{long}\nN\t1\t{long * 2}\nB\t3\t3\nD\n'); m.systems()
    m.tap(1); expect(not m.systems(), 'a name too long to keep whole is not taken')
    m.tap(0); expect(m.fs[IN].decode().split('\n')[0] == long, 'a name longer than its row is written whole')
    r = random.Random(3); m = Page(); m.open(); m.tap(0)
    base = b"N\t1\tCz\nT\ta\tb\nB\t3\t3\nP\t1\t2\nF\ta\tb\tc\td\nE\tx/y\tz\nD\n"
    for _ in range(60):
        b = bytearray(base * r.choice((1, 1, 200)))
        for _ in range(r.randrange(5)): b[r.randrange(len(b))] = r.choice(b"\t\n'0ZFT\xff")
        m.answer(bytes(b[:r.randrange(len(b))]).decode('latin-1') + 'D\n'); m.paint(); m.tap(r.randrange(6))
        if r.random() < .4: m.press('btn_return')
    expect(True, 'damaged answers: no crash')


SECTIONS = [list_tests, merge_tests, late_tests, refuse_tests]


def run(ctx):
    for f in SECTIONS: f(ctx)
