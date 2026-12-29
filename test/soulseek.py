"""The Soulseek test client (soulseek/) against a fake server and fake users on loopback; run by `make soulseek-test`.

Nothing here touches the real network. Usage: soulseek.py CLIENT DEVICE_PROGRAM INFLATE_DRIVER SORT_DRIVER
RUNNER (environment): a command in front of each, such as an emulator.
"""
import concurrent.futures as cf, hashlib, os, random, re, shutil, socket, struct, subprocess, sys, tempfile, threading, time, zlib

CLIENT, DEVICE, INFLATE, SORT = (os.path.abspath(p) for p in sys.argv[1:5])
RUNNER = os.environ.get('RUNNER', '').split()
passed = failed = 0
count_lock = threading.Lock()


def check(name, ok, detail=''):
    global passed, failed
    with count_lock:
        if ok: passed += 1
        else:
            failed += 1
            print(f'FAIL {name} {detail}')


def u32(v): return struct.pack('<I', v)
def u64(v): return struct.pack('<Q', v)
def st(s): s = s if isinstance(s, bytes) else s.encode(); return u32(len(s)) + s
def msg(code, body=b''): return u32(len(body) + 4) + u32(code) + body
def init(code, body): return u32(len(body) + 1) + bytes([code]) + body


class Rd:
    def __init__(self, b): self.b, self.i = b, 0
    def u8(self): self.i += 1; return self.b[self.i - 1]
    def u32(self): self.i += 4; return struct.unpack_from('<I', self.b, self.i - 4)[0]
    def u64(self): self.i += 8; return struct.unpack_from('<Q', self.b, self.i - 8)[0]
    def str(self): n = self.u32(); self.i += n; return self.b[self.i - n:self.i]


def exact(s, n):
    b = b''
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c: raise EOFError
        b += c
    return b
def recv_msg(s): return exact(s, struct.unpack('<I', exact(s, 4))[0])
def listener():
    s = socket.socket()
    s.bind(('127.0.0.1', 0)); s.listen(16)
    return s, s.getsockname()[1]
def free_port():
    s, p = listener(); s.close()
    return p


LOOP = 0x7f000001


class World:
    """The server, and users whose behaviour each test sets."""
    def __init__(self, login=True):
        self.sock, self.port = listener()
        self.login, self.users, self.seen, self.on_search = login, {}, [], []
        self.client_port, self.tokens, self.lock = None, {}, threading.Lock()
        threading.Thread(target=self.serve, daemon=True).start()

    def send(self, b):
        with self.lock: self.conn.sendall(b)

    def again(self): self.conn.shutdown(socket.SHUT_RDWR)   # the server restarts
    def serve(self):
        while True: self.session(self.sock.accept()[0])

    def session(self, conn):
        self.conn = conn
        try:
            while True:
                r = Rd(recv_msg(self.conn)); code = r.u32()
                self.seen.append((code, r.b[4:]))
                if code == 1:
                    if self.login:
                        self.send(msg(64, b'x' * 300000))  # a room list over the cap: skipped, the rest still read
                        self.send(msg(1, b'\1' + st('hi') + u32(1) + st('0' * 32) + b'\0'))
                    else: self.send(msg(1, b'\0' + st('INVALIDPASS')))
                elif code == 2: self.client_port = r.u32()
                elif code == 26:
                    token = r.u32()
                    for f in self.on_search: threading.Thread(target=f, args=(token,), daemon=True).start()
                elif code == 3:
                    name = r.str().decode(); u = self.users.get(name)
                    self.send(msg(3, st(name) + (u32(LOOP) + u32(u.port) if u else u32(0) + u32(0)) + u32(0) + b'\0\0'))
                elif code == 18:
                    token, name = r.u32(), r.str().decode(); u = self.users.get(name)
                    if u and u.pierce: threading.Thread(target=u.pierce_in, args=(token,), daemon=True).start()
                    elif u: self.send(msg(1001, u32(token)))
        except (EOFError, OSError): pass


class User:
    """reach: how the user's answers and files get to us: 'direct' (they connect to our port) or 'ask' (through the server, they accept)."""
    def __init__(self, w, name, files, reach='ask', listen=True, pierce=False, **kw):
        self.w, self.name, self.files, self.reach, self.pierce, self.kw = w, name, files, reach, pierce, kw
        self.sock, self.port = listener()
        if not listen: self.sock.close()  # nobody there: connections are refused
        self.tokens, self.pending, self.offsets, self.replies = {}, {}, [], []
        w.users[name] = self
        w.on_search.append(self.answer)
        if listen: threading.Thread(target=self.accept, daemon=True).start()

    def payload(self, token):
        kw = self.kw
        b = st(self.name) + u32(token) + u32(len(self.files))
        for path, data, attrs in self.files:
            b += b'\1' + st(path) + u64(len(data)) + st('') + u32(len(attrs)) + b''.join(u32(k) + u32(v) for k, v in attrs)
        return b + bytes([kw.get('free', 1)]) + u32(kw.get('speed', 1000)) + u32(kw.get('queued', 0)) + u32(0) + u32(0)

    def answer(self, token):
        try:
            body = self.kw['raw'](token) if 'raw' in self.kw else zlib.compress(self.payload(token))
            s = self.connect('P')
            s.sendall(msg(9, body))
            self.peer(s)
        except (EOFError, OSError): pass

    def silent(self, token):
        try: self.connect('P').recv(1)
        except (EOFError, OSError): pass

    def connect(self, kind):
        if self.reach == 'direct':
            s = socket.create_connection(('127.0.0.1', self.w.client_port))
            s.sendall(init(1, st(self.name) + st(kind) + u32(0)))
            return s
        token = random.getrandbits(31)
        self.tokens[token] = ev = [threading.Event(), None]
        self.w.send(msg(18, st(self.name) + st(kind) + u32(LOOP) + u32(self.port) + u32(token) + b'\0' + u32(0) + u32(0)))
        if not ev[0].wait(20): raise EOFError
        return ev[1]

    def accept(self):
        while True:
            s, _ = self.sock.accept()
            threading.Thread(target=self.incoming, args=(s,), daemon=True).start()

    def incoming(self, s):
        try:
            r = Rd(recv_msg(s))
            if r.u8() == 0:
                ev = self.tokens[r.u32()]; ev[1] = s; ev[0].set()
            else: self.peer(s)
        except (EOFError, OSError): pass

    def pierce_in(self, token):
        try:
            s = socket.create_connection(('127.0.0.1', self.w.client_port))
            s.sendall(init(0, u32(token)))
            self.peer(s)
        except (EOFError, OSError): pass

    def peer(self, s):
        while True:
            r = Rd(recv_msg(s)); code = r.u32()
            if code == 43:
                path = r.str()
                if 'silent' in self.kw: continue
                if 'deny' in self.kw: s.sendall(msg(50, st(path) + st(self.kw['deny'])))
                else:
                    s.sendall(msg(44, st(path) + u32(7)))
                    token = random.getrandbits(31)
                    data = next(d for p, d, _ in self.files + self.kw.get('extra', []) if (p if isinstance(p, bytes) else p.encode()) == path)
                    self.pending[token] = data
                    s.sendall(msg(40, u32(1) + u32(token) + st(path) + u64(len(data))))
            elif code == 41:
                token = r.u32()
                if r.u8(): threading.Thread(target=self.upload, args=(self.pending.pop(token), token), daemon=True).start()
            elif code == 36:
                token, folder = r.u32(), r.str()
                if 'mute' in self.kw: continue
                if 'list' in self.kw: s.sendall(msg(37, self.kw['list'](token, folder))); continue
                here = {}
                for p, data, _ in self.files + self.kw.get('extra', []):
                    a, _, b = (p if isinstance(p, bytes) else p.encode()).rpartition(b'\\')
                    if a.startswith(folder): here.setdefault(a, []).append((b, data))   # subfolders too, as clients do
                body = u32(token) + st(folder) + u32(len(here)) + b''.join(st(a) + u32(len(l)) + b''.join(b'\1' + st(b) + u64(len(x)) + st('') + u32(0) for b, x in l) for a, l in here.items())
                s.sendall(msg(37, zlib.compress(body)))
            else: self.replies.append((code, r.b[4:]))

    def upload(self, data, token):
        try:
            s = self.connect('F')
            s.sendall(u32(token))
            off = struct.unpack('<Q', exact(s, 8))[0]
            self.offsets.append(off)
            cut = self.kw.pop('cut', None)
            if self.kw.pop('slow', None):
                for i in range(off, len(data), 50_000): s.sendall(data[i:i + 50_000]); time.sleep(.1)
            else: s.sendall(data[off:cut])
            if cut: s.close()
            else: s.settimeout(10), s.recv(1)  # the downloader closes
        except (EOFError, OSError): pass


def run(w, script, out, wait=2, timeout=40, during=None, extra=()):
    port = free_port()
    p = subprocess.Popen([*RUNNER, CLIENT, '-T', '-s', '127.0.0.1', '-p', str(w.port), '-l', str(port), '-w', str(wait), '-o', out, *extra],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if during: threading.Thread(target=during, args=(port,), daemon=True).start()
    try: o, e = p.communicate(('me\nsecret\n' + script).encode(), timeout)
    except subprocess.TimeoutExpired:
        p.kill(); o, e = p.communicate()
        o += b'\nTIMEOUT'
    check('no sanitizer report', b'Sanitizer' not in e and b'runtime error' not in e, e.decode(errors='replace')[:3000])
    return p.returncode, o.decode(errors='replace')
def tree(d): return sorted(os.path.relpath(os.path.join(r, f), d) for r, _, fs in os.walk(d) for f in fs)
def read(*p):
    if not os.path.exists(os.path.join(*p)): return None
    with open(os.path.join(*p), 'rb') as f: return f.read()


FLAC, MP3 = [(1, 200), (4, 44100), (5, 16)], [(0, 320), (1, 180), (2, 0)]
rnd = random.Random(1)
SONG = rnd.randbytes(700_001)
SONG2 = rnd.randbytes(90_000)


def login_tests(d):
    w = World()
    rc, o = run(w, 'quit\n', d)
    r = Rd(next(b for c, b in w.seen if c == 1))
    check('login fields', (r.str(), r.str(), r.u32(), r.str()) == (b'me', b'secret', 177, hashlib.md5(b'mesecret').hexdigest().encode()))
    check('login ok', rc == 0 and 'Logged in' in o, o)
    check('says it shares nothing', (35, u32(0) + u32(0)) in w.seen)
    check('password not shown', 'secret' not in o)
    rc, o = run(World(login=False), '', d)
    check('login refused', rc == 1 and 'INVALIDPASS' in o, o)


def download_tests(d):
    for reach in ('ask', 'direct'):
        w = World(); out = os.path.join(d, reach)
        a = User(w, 'anna', [('m\\Art\\Alb\\01 a.flac', SONG, FLAC), ('m\\Art\\Alb\\02 b.flac', SONG2, FLAC), ('m\\Art\\Alb\\x.jpg', b'j', [])], reach)
        rc, o = run(w, 'search art alb\nget 1\n', out)
        check(f'{reach}: list', '1 folders' in o and 'Art\\Alb' in o and '2 files' in o and 'flac 16/44.1' in o, o)
        check(f'{reach}: files', tree(out) == ['Alb/01 a.flac', 'Alb/02 b.flac'], str(tree(out)) + o)
        check(f'{reach}: bytes', read(out, 'Alb/01 a.flac') == SONG and read(out, 'Alb/02 b.flac') == SONG2)
        check(f'{reach}: from zero', a.offsets == [0, 0], str(a.offsets))
        check(f'{reach}: port seen open', ('no sign of it' in o) == (reach == 'ask'), o)
        check(f'{reach}: stats', '2 done' in o, o)
    out = os.path.join(d, 'one')
    w = World(); User(w, 'anna', [('A\\1.mp3', SONG, MP3), ('A\\2.mp3', SONG2, MP3)])
    rc, o = run(w, 'search a\nshow 1\nget 1.2\nget 9\nget x\nget 1.3\n', out)
    check('one file', tree(out) == ['A/2.mp3'] and o.count('No such number') == 3 and '3:00' in o, o)


def resume_tests(d):
    w = World(); out = os.path.join(d, 'resume')
    a = User(w, 'anna', [('A\\1.mp3', SONG, MP3)], cut=300_000)
    rc, o = run(w, 'search a\nget 1\n', out)
    check('resumed', a.offsets == [0, 300_000] and 'continuing' in o, str(a.offsets) + o)
    check('resumed bytes', tree(out) == ['A/1.mp3'] and read(out, 'A/1.mp3') == SONG)
    w = World(); User(w, 'bob', [('B\\A\\1.mp3', SONG2, MP3)])
    rc, o = run(w, 'search a\nget 1\n', out)
    check('same name kept apart', tree(out) == ['A/1 (2).mp3', 'A/1.mp3'] and read(out, 'A/1.mp3') == SONG and read(out, 'A/1 (2).mp3') == SONG2, str(tree(out)))


def failure_tests(d):
    out = os.path.join(d, 'fail')
    w = World(); User(w, 'gone', [('A\\1.mp3', SONG2, MP3)], listen=False)
    rc, o = run(w, 'search a\n', out)
    check('unreachable answer lost', '0 folders' in o and '0 of 1 (100% lost)' in o, o)
    check('told the server', any(c == 1001 for c, _ in w.seen))
    w = World(); User(w, 'no', [('A\\1.mp3', SONG2, MP3)], deny='Banned\x1b[31m')
    rc, o = run(w, 'search a\nget 1\n', out)
    check('refused', 'refused: Banned?[31m' in o and '\x1b' not in o, o)

    # The user answers the search from behind a firewall, hangs up, and cannot be reached for the download.
    def hangup(u):
        def answer(token):
            s = u.connect('P'); s.sendall(msg(9, zlib.compress(u.payload(token)))); time.sleep(.3); s.close(); u.port = free_port()
        return answer
    for pierce in (False, True):
        w = World(); u = User(w, 'wall', [('A\\1.mp3', SONG2, MP3)], 'direct', pierce=pierce)
        w.on_search[:] = [hangup(u)]
        o2 = os.path.join(d, f'wall{pierce}')
        rc, o = run(w, 'search a\nget 1\n', o2)
        if pierce: check('they connect to us instead', tree(o2) == ['A/1.mp3'], o)
        else: check('cannot reach', 'cannot reach the user' in o and '1 user not reachable' in o, o)


def crowd_tests(d):
    w = World()  # more silent users than places: the one who asks last is still heard
    mutes = [User(w, f'mute{i}', []) for i in range(70)]
    u = User(w, 'late', [('A\\1.mp3', SONG2, MP3)])
    w.on_search[:] = [m.silent for m in mutes] + [lambda t: (time.sleep(1), u.answer(t))]
    rc, o = run(w, 'search a\n', os.path.join(d, 'crowd'), wait=9)
    check('silent users do not block', 'from late' in o and '71 of 71' in o, o)


def hostile_tests(d):
    out = os.path.join(d, 'h', 'music')
    w = World()
    User(w, 'evil', [('..\\..\\..\\up.mp3', SONG2, MP3), ('x\\..\\..mp3', SONG2, MP3), ('C:\\a/../../b\\/etc/c.mp3', SONG2, MP3), (b'L\\\xff\x1b]0;t\x07.mp3', SONG2, MP3)])
    rc, o = run(w, 'search a\nget 1\nget 2\nget 3\nget 4\n', out)
    check('stays in the folder', tree(d + '/h') == sorted('music/' + p for p in tree(out)) and len(tree(out)) >= 3, str(tree(d + '/h')))
    check('no hidden or odd names', all(not c.startswith('.') and not re.search(r'[<>:"\\|?*\x00-\x1f]', c) for p in tree(out) for c in p.split('/')), str(tree(out)))
    check('no terminal codes', '\x1b' not in o and '\x07' not in o)

    good = [('A\\1.mp3', SONG2, MP3)]
    bodies = {
        'bomb': lambda t: zlib.compress(b'\0' * 50_000_000),
        'not zlib': lambda t: b'hello',
        'cut zlib': lambda t: zlib.compress(b'abc' * 100)[:-6],
        'huge count': lambda t: zlib.compress(st('z') + u32(t) + u32(0xffffffff)),
        'huge string': lambda t: zlib.compress(st('z') + u32(t) + u32(1) + b'\1' + u32(0xfffffff0) + b'a'),
        'long user': lambda t: zlib.compress(st('z' * 5000) + u32(t) + u32(0)),
        'huge attrs': lambda t: zlib.compress(st('z') + u32(t) + u32(1) + b'\1' + st('a.mp3') + u64(5) + st('') + u32(0xffffffff)),
        'many files': lambda t: zlib.compress(st('z') + u32(t) + u32(9000) + (b'\1' + st('q\\a.mp3') + u64(5) + st('') + u32(0)) * 9000 + b'\0' + u32(1) + u32(99)),
    }
    w = World()
    for i, f in enumerate(bodies.values()): User(w, f'z{i}', good, raw=f)
    User(w, 'fine', good)
    rc, o = run(w, 'search a\n', out)
    check('bad answers survived', rc == 0 and 'from fine' in o and '500 files' in o, o)
    fuzz_world = World(); User(fuzz_world, 'fine', good, 'direct')

    def fuzz(port):
        r = random.Random(7)
        while not fuzz_world.client_port: time.sleep(.05)
        for i in range(300):
            try:
                s = socket.create_connection(('127.0.0.1', port), 2)
                if i % 3: s.sendall(init(1, st('fine') + st('PF'[i % 2]) + u32(0)))
                body = r.randbytes(r.randrange(60))
                s.sendall(body if i % 3 == 0 else msg(r.choice([4, 9, 15, 40, 41, 43, 44, 46, 50, 51, 99]), body))
                s.close()
            except OSError: pass
    rc, o = run(fuzz_world, 'search a\nget 1\n', os.path.join(d, 'fuzz'), wait=5, during=fuzz)
    check('random bytes survived', rc == 0 and tree(os.path.join(d, 'fuzz')) == ['A/1.mp3'], o)


class Program:
    """The player's program, driven as the page does it: commands into the FIFO, answers from the files."""
    def __init__(self, d, name, w, conf='user=me\npassword=secret\nformat=MP3\n', **kw):
        self.base = os.path.join(d, name); os.makedirs(self.base, exist_ok=True)
        self.name, self.lib, self.out, self.dir = name, *(os.path.join(self.base, x) for x in ('lib', 'in', 'run'))
        opts = {'window': 2, 'stall': 5, 'away': 3, **kw}
        if conf is not None: write(os.path.join(self.base, 'conf'), (conf + f'server=127.0.0.1\r\nport={w.port}\nlisten={free_port()}\nlocal=1\nlibrary={self.lib}\n' + ''.join(f'{k}={v}\n' for k, v in opts.items())).encode())
        self.p = subprocess.Popen([*RUNNER, DEVICE, *(os.path.join(self.base, x) for x in ('conf', 'log')), self.out, self.dir], stderr=subprocess.PIPE)
        self.here = True
        threading.Thread(target=self.beat, daemon=True).start()
    def beat(self):   # the open page
        while self.here and self.p.poll() is None:
            time.sleep(1)
            if self.here and os.path.exists(os.path.join(self.dir, 'state')): self.tell('here')
    def rows(self, kind, name='state'): return [x.split('\t')[1:] for x in (read(self.dir, name) or b'').decode(errors='replace').splitlines() if x.startswith(kind + '\t')]
    def wait(self, what, ok, secs=25):
        end = time.time() + secs
        while time.time() < end and self.p.poll() is None:
            if ok(): return True
            time.sleep(.05)
        got = bool(ok())
        check(f'player {self.name}: {what}', got, (read(self.dir, 'state') or b'').decode(errors='replace') + self.log())
        return got
    def link(self, n): return self.wait(f'link {n}', lambda: self.rows('S') and self.rows('S')[0][0] == str(n))
    def tell(self, line):
        try: fd = os.open(os.path.join(self.dir, 'cmd'), os.O_WRONLY | os.O_NONBLOCK)
        except OSError: return   # it has left
        os.write(fd, line.encode() + b'\n'); os.close(fd)
    def search(self, words='a'):
        self.tell('search ' + words)
        self.wait('search ends', lambda: self.rows('S')[0][1] == '2')
        self.gen = self.rows('S')[0][2]
        return self.rows('R', 'results')
    def job(self, i=0): return (self.rows('J') or [[]] * 9)[i]
    def state(self, n, i=0): return self.wait(f'job state {n}', lambda: len(self.rows('J')) > i and self.job(i)[1] == str(n))
    def log(self): return (read(self.base, 'log') or b'').decode(errors='replace')
    def end(self, tell='quit'):
        self.here = False
        if tell and self.p.poll() is None: self.tell(tell)
        try: e = self.p.communicate(timeout=20)[1]
        except subprocess.TimeoutExpired: self.p.kill(); e = self.p.communicate()[1] + b'TIMEOUT'
        check(f'player {self.name}: clean end', e == b'' and self.p.returncode == 0, e.decode(errors='replace')[:3000])
        check(f'player {self.name}: nothing left in the run folder', os.listdir(self.dir) == [], str(os.listdir(self.dir)))
        check(f'player {self.name}: password not in the log', 'secret' not in self.log())


def song(i, artist='Moby', album='Play', size=20000): return id3([('artist', artist), ('album', album), ('title', f'Song {i}')]) + random.Random(i).randbytes(size)
def attrs(secs, kbps=320): return [(0, kbps), (1, secs), (2, 0)]


def program_session(d):
    w = World()
    album = lambda pre, tag='': [(f'{pre}\\{i:02} {tag}Song {i}.mp3', song(i), attrs(100 + i * 7)) for i in (2, 1, 3)]
    User(w, 'anna', album('M\\Moby\\Play'), speed=5000, extra=[('M\\Moby\\Play\\cover.jpg', bytes(5000), [])])
    User(w, 'bob', album('X\\play (1999)', 'Moby - '), speed=4000)
    User(w, 'eve', [('Other\\1.flac', b'x' * 9000, FLAC)], speed=9_000_000)
    p = Program(d, 'session', w)
    p.link(1)
    r = p.search()
    check('player: one row for one album, the wanted format first', len(r) == 2 and r[0][1] == '3' and r[0][9:] == ['2', 'mp3', 'Play', 'anna'] and r[1][10] == 'flac', str(r))
    p.tell(f'open {p.gen} 0')
    p.wait('songs listed by name', lambda: [x[2] for x in p.rows('F', 'files')] == ['01 Song 1.mp3', '02 Song 2.mp3', '03 Song 3.mp3'])
    p.tell('get 999 0'); p.tell(f'get {p.gen} 77'); p.tell('nonsense'); p.tell('cancel 55'); p.tell('open')
    p.tell(f'get {p.gen} 0')
    p.state(3)
    check('player: album and cover in the library', tree(p.lib) == ['Moby/Play/01 Song 1.mp3', 'Moby/Play/02 Song 2.mp3', 'Moby/Play/03 Song 3.mp3', 'Moby/Play/cover.jpg'], str(tree(p.lib)) + p.log())
    check('player: the job says so', p.job()[2:4] == ['3', '3'] and p.job()[4] == p.job()[5] and p.job()[-1] == '', str(p.job()))
    check('player: only one runs', subprocess.run([*RUNNER, DEVICE, 'x', 'y', 'z', p.dir], timeout=20).returncode == 1)
    p.tell('cancel ' + p.job()[0]); p.wait('off the list', lambda: not p.rows('J'))
    p.end(None)   # the page is gone: it leaves by itself


def program_other(d):
    w = World()
    a = [(f'A\\{i}.mp3', song(i), attrs(50 * i)) for i in (1, 2)]
    User(w, 'no', a, deny='Banned', speed=9_000_000)
    User(w, 'mute', a, silent=1, speed=8_000_000)
    User(w, 'ok', a, speed=7_000_000)
    p = Program(d, 'other', w); p.link(1); p.search(); p.tell(f'get {p.gen} 0')
    p.wait('refused: the next user at once', lambda: p.job() and p.job()[-2] == 'mute')
    p.state(3)
    check('player: silent: the next after a while', p.job()[-2] == 'ok' and len(tree(p.lib)) == 2 and 'nothing arrived' in p.log(), p.log())
    p.tell(f'get {p.gen} 0 1'); p.wait('one song', lambda: len(p.rows('J')) == 2 and p.job(1)[3] == '1')
    p.wait('asks for the next user', lambda: p.job(1)[-2] == 'mute'); p.tell('other ' + p.job(1)[0])
    p.wait('the next when told', lambda: p.job(1)[-2] == 'ok')
    p.end()
    w = World(); User(w, 'no', a, deny='Banned')
    p = Program(d, 'refused', w); p.link(1); p.search(); p.tell(f'get {p.gen} 0'); p.state(4)
    check('player: nobody left: why', 'refused: Banned' in p.job()[-1], str(p.job()))
    p.tell('again ' + p.job()[0]); p.wait('again', lambda: p.log().count('failed, refused') >= 6)
    p.end()


def program_artist(d):
    w = World()
    User(w, 'u', [('Mix\\1.mp3', song(1, 'A', 'Mix'), MP3), ('Mix\\2.mp3', song(2, 'B', 'Mix'), MP3)])
    p = Program(d, 'artist', w); p.link(1); p.search(); p.tell(f'get {p.gen} 0'); p.state(5)
    check('player: which artist', [x[1] for x in p.rows('C')] == ['A', 'B', 'Various Artists'], str(p.rows('C')))
    p.end()
    p = Program(d, 'artist', World()); p.link(1); p.state(5)   # asked again after a restart
    i = p.job()[0]; p.tell(f'artist {i} 9'); p.tell(f'artist {i} 2'); p.state(3)
    check('player: the answer is taken', tree(p.lib) == ['Various Artists/Mix/1.mp3', 'Various Artists/Mix/2.mp3'] and tree(p.out) == [], str(tree(p.lib)))
    p.end()


def program_link(d):
    p = Program(d, 'no file', World(), None); p.link(2)
    check('player: no login', p.rows('S')[0][-1] == 'NOLOGIN', str(p.rows('S'))); p.end()
    p = Program(d, 'bad login', World(login=False)); p.link(2)
    check('player: login refused', 'INVALIDPASS' in p.rows('S')[0][-1], str(p.rows('S'))); p.end()
    w = World(); slow = [('S\\1.mp3', song(1, size=3_000_000), MP3)]
    User(w, 'u', slow, slow=1)
    p = Program(d, 'again', w); p.link(1); p.search(); p.tell(f'get {p.gen} 0'); p.state(2)
    p.wait('bytes come', lambda: int(p.job()[4]) > 100)
    w.again(); p.wait('the server went away', lambda: 'disconnected' in p.log())
    p.link(1); p.state(3)
    check('player: finished after the server came back', len(tree(p.lib)) == 1 and read(p.lib, tree(p.lib)[0]) == slow[0][1], p.log())
    p.end()
    w = World(); User(w, 'u', slow, slow=1); usb = os.path.join(d, 'gadget')
    p = Program(d, 'usb', w, usb=usb); p.link(1); p.search(); p.tell(f'get {p.gen} 0'); p.state(2)
    p.wait('bytes come', lambda: int(p.job()[4]) > 100)
    os.mkdir(usb); t = time.time()
    try: p.p.wait(5)
    except subprocess.TimeoutExpired: pass
    check('player: USB storage begins in a download: it lets go of the card at once', p.p.poll() == 0 and time.time() - t < 2 and 'card is needed' in p.log(), p.log()); p.end(None)
    p = Program(d, 'usb on', World(), usb=usb)
    try: p.p.wait(5)
    except subprocess.TimeoutExpired: pass
    check('player: USB storage is on: it does not start', p.p.poll() == 0, p.log()); p.end(None)
    p = Program(d, 'stop', World()); p.link(1); p.p.terminate(); p.end(None)


def inflate_tests(d):
    r = random.Random(3)
    text = b''.join(r.choice([b'Music\\', b'Artist ', b'.flac', b'01 - ', bytes([r.randrange(256)])]) for _ in range(20000))
    datas = [b'', b'a', b'\0' * 100_000, text, r.randbytes(70_000), text[:300] * 50, bytes(range(256)) * 9]
    cases = []   # cap, data, what zlib says
    for data in datas:
        for level in (0, 1, 6, 9):
            for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FIXED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE):
                c = zlib.compressobj(level, zlib.DEFLATED, 15, 8, strategy)
                z = c.compress(data) + c.flush()
                cases += [(1 << 20, z, data), (len(data), z, data)] + ([(len(data) - 1, z, None)] if data else [])
                for _ in range(12):   # damaged: the answer must be zlib's
                    b = bytearray(z)
                    if r.random() < .3: del b[r.randrange(len(b)):]
                    else: b[r.randrange(min(len(b), r.choice([8, 100, 1 << 30])))] ^= 1 << r.randrange(8)
                    o = zlib.decompressobj()
                    try: want = o.decompress(bytes(b), 1 << 20); want = want if o.eof else None
                    except zlib.error: want = None
                    cases.append((1 << 20, bytes(b), want))
    p = subprocess.run([*RUNNER, INFLATE], input=b''.join(u32(cap) + u32(len(z)) + z for cap, z, _ in cases), capture_output=True, timeout=60)
    check('inflate: no sanitizer report', p.returncode == 0 and not p.stderr, p.stderr.decode()[:3000])
    at = bad = 0
    for _, z, want in cases:
        n, = struct.unpack_from('<I', p.stdout, at); at += 4
        got = None if n == 0xffffffff else p.stdout[at:at + n]
        at += len(got or b'')
        bad += got != want
    check(f'inflate: {len(cases)} cases as zlib', not bad, f'{bad} differ')


# Files with tags, made by hand: nothing here plays.
def vorbis(tags): return u32(3) + b'abc' + u32(len(tags)) + b''.join(st(f'{k}={v}') for k, v in tags)
def flac(tags, pic=b''):
    def block(kind, b): return bytes([kind]) + len(b).to_bytes(3, 'big') + b
    return b'fLaC' + block(0, bytes(34)) + (block(6, pic) if pic else b'') + block(0x84, vorbis(tags)) + bytes(200)
def syncsafe(n): return bytes([n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127])
def id3(tags, v=3, enc=1, unsync=False, pic=b''):
    ids = {'artist': ('TP1', 'TPE1'), 'albumartist': ('TP2', 'TPE2'), 'album': ('TAL', 'TALB'), 'title': ('TT2', 'TIT2'), 'compilation': ('TCP', 'TCMP'), 'x': ('COM', 'COMM')}
    def frame(name, b):
        if unsync and v == 4: b = b.replace(b'\xff', b'\xff\0')
        size = len(b).to_bytes(3, 'big') if v == 2 else len(b).to_bytes(4, 'big') if v == 3 else syncsafe(len(b))
        return name.encode() + size + (b'' if v == 2 else bytes([0, 2 if unsync and v == 4 else 0])) + b
    b = frame('PIC' if v == 2 else 'APIC', pic) if pic else b''
    for k, x in tags: b += frame(ids[k][v > 2], bytes([enc]) + x.encode(('latin-1', 'utf-16', 'utf-16-be', 'utf-8')[enc]) + (b'\0\0' if enc in (1, 2) else b'\0'))
    if unsync and v < 4: b = b.replace(b'\xff', b'\xff\0')
    b += bytes(50)
    return b'ID3' + bytes([v, 0, 0x80 if unsync else 0]) + syncsafe(len(b)) + b
def atom(name, b): return (len(b) + 8).to_bytes(4, 'big') + name + b
def mp4(tags):
    ids = {'artist': b'\xa9ART', 'albumartist': b'aART', 'album': b'\xa9alb', 'title': b'\xa9nam', 'compilation': b'cpil'}
    ilst = b''.join(atom(ids[k], atom(b'data', bytes(8) + (b'\1' if k == 'compilation' else x.encode()))) for k, x in tags)
    return atom(b'ftyp', b'M4A ' + bytes(8)) + atom(b'mdat', bytes(300)) + atom(b'moov', atom(b'mvhd', bytes(20)) + atom(b'udta', atom(b'meta', bytes(4) + atom(b'hdlr', bytes(9)) + atom(b'ilst', ilst))))
def ogg(tags, opus=False):
    def pages(packets):
        lace, body, out = [], b'', b''
        for p in packets: lace += [255] * (len(p) // 255) + [len(p) % 255]; body += p
        while lace:
            n = lace[:200]; lace = lace[200:]
            out += b'OggS' + bytes(22) + bytes([len(n)]) + bytes(n) + body[:sum(n)]; body = body[sum(n):]
        return out
    return pages([b'OpusHead' + bytes(11) if opus else b'\1vorbis' + bytes(23)]) + pages([(b'OpusTags' if opus else b'\3vorbis') + vorbis(tags), bytes(400)])
def apev2(tags):
    b = b''.join(u32(len(v.encode())) + u32(0) + k.encode() + b'\0' + v.encode() for k, v in tags)
    return bytes(300) + b + b'APETAGEX' + u32(2000) + u32(len(b) + 32) + u32(len(tags)) + bytes(12)
def tool(*args):
    p = subprocess.run([*RUNNER, SORT, *args], capture_output=True, timeout=60)
    check('sort: no sanitizer report', p.returncode == 0 and not p.stderr, p.stderr.decode(errors='replace')[:3000])
    return p.stdout.decode(errors='replace').splitlines()
def write(path, b):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f: f.write(b)
    return path


def tag_tests(d):
    T = [('artist', 'Björk ÿ 椎名'), ('albumartist', 'Sigur Rós'), ('album', 'Ágætis'), ('title', 'Ný')]
    L = [(k, v.replace(' 椎名', '')) for k, v in T]
    big = bytes(range(256)) * 2000
    files = {'flac': (flac(T), T), 'flac picture': (flac([('comment', 'x' * 5000)] + T, big), T), 'id3 before flac': (id3([('artist', 'no')]) + flac(T), T),
             'ogg': (ogg([('METADATA_BLOCK_PICTURE', 'A' * 90000)] + T), T), 'opus': (ogg(T, True), T), 'mp4': (mp4(T), T), 'ape': (apev2(T), T),
             'dsf': (b'DSD ' + u64(28) + u64(0) + u64(100) + bytes(72) + id3(T) + bytes(99), T),
             'wav': (b'RIFF' + u32(0) + b'WAVE' + b'data' + u32(301) + bytes(302) + b'id3 ' + u32(9) + id3(T) + bytes(99), T),
             'aiff': (b'FORM' + bytes(4) + b'AIFF' + b'SSND' + (300).to_bytes(4, 'big') + bytes(300) + b'ID3 ' + bytes(4) + id3(T) + bytes(99), T)}
    for v in (2, 3, 4):
        for enc in range(4):
            for un in (False, True):
                for pic in (b'', big): files[f'id3 2.{v} enc {enc} unsync {un} pic {len(pic)}'] = id3(L if enc == 0 else T, v, enc, un, pic) + bytes(200), L if enc == 0 else T
    paths = [write(os.path.join(d, 't', f'{i}'), b) for i, (b, _) in enumerate(files.values())]
    for (name, (_, want)), line in zip(files.items(), tool('tags', *paths)): check(f'tags: {name}', line.split('\t') == ['0', *[v for _, v in want], '0'], line)
    odd = [flac([('artist', ' A '), ('artist', 'B'), ('album artist', 'C\x1b[1m'), ('compilation', '1')]), id3([('compilation', '1'), ('album', 'x')]) + bytes(200), mp4([('compilation', ''), ('album', 'x')]), bytes(500), b'']
    out = [x.split('\t') for x in tool('tags', *[write(os.path.join(d, 'o', str(i)), b) for i, b in enumerate(odd)])]
    check('tags: first value, blanks, controls, compilation', out[0] == ['0', 'A', 'C?[1m', '', '', '1'] and out[1][5] == out[2][5] == '1' and out[3][0] == out[4][0] == '-1', str(out))
    r, bad = random.Random(5), []
    whole = [b for n, (b, _) in files.items() if len(b) < 5000]
    for i in range(1500):
        b = bytearray(r.choice(whole))
        for _ in range(r.randrange(1, 6)): b[r.randrange(min(len(b), r.choice([40, 400, 5000])))] = r.choice([0, 255, 127, r.randrange(256)])
        if r.random() < .3: del b[r.randrange(len(b)):]
        bad.append(write(os.path.join(d, 'z', str(i)), bytes(b)))
    check('tags: damaged files survived', len(tool('tags', *bad)) == len(bad))
    if shutil.which('ffmpeg') and not RUNNER:   # real encoders, where there is one
        for ext in ('flac', 'mp3', 'm4a', 'ogg', 'opus', 'wv'):
            p = os.path.join(d, 'real.' + ext)
            subprocess.run(['ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', 'sine=d=1', '-strict', '-2', *[x for k, v in (('artist', T[0][1]), ('album_artist', T[1][1]), ('album', T[2][1]), ('title', T[3][1])) for x in ('-metadata', f'{k}={v}')], p], check=True)
            line, = tool('tags', p)
            check(f'tags: ffmpeg {ext}', line.split('\t')[:5] == ['0', *[v for _, v in T]], line)


def sort_tests(d):
    n = 0
    def go(songs, have=(), artist='-', dirs=()):
        """songs: (file name, artist, album artist, album, title); have: library files. The library's files after, and what was said."""
        nonlocal n
        n += 1
        lib, inbox = os.path.join(d, str(n), 'music'), os.path.join(d, str(n), 'in', 'x')
        for p in dirs: os.makedirs(os.path.join(lib, p))
        for p, title in have: write(os.path.join(lib, p), flac([('title', title)]))
        paths = [write(os.path.join(inbox, f), flac([(k, v) for k, v in zip(('artist', 'albumartist', 'album', 'title'), rest) if v])) for f, *rest in songs]
        out = tool('sort', lib, artist, *paths)
        return tree(lib), tree(os.path.dirname(inbox)), out, os.path.exists(inbox)
    S = lambda i, a='Radiohead', aa='', al='OK Computer': (f'{i}.flac', a, aa, al, f'Song {i}')
    got = go([S(1), S(2)])
    check('sort: new artist and album', got[0] == ['Radiohead/OK Computer/1.flac', 'Radiohead/OK Computer/2.flac'] and not got[3] and 'new artist' in got[2][-1], str(got))
    got = go([S(1, 'RADIOHEAD', '', 'Ok computer')], dirs=['Radiohead/OK Computer'])
    check('sort: case does not matter', got[0] == ['Radiohead/OK Computer/1.flac'], str(got))
    for tag, there in (('Sigur Rós', 'Sigur Ros'), ('Beatles', 'The Beatles'), ('The Beatles', 'Beatles'), ('AC/DC', 'AC_DC'), ('Simon & Garfunkel', 'Simon and Garfunkel'), ('КИНО', 'Кино'), ('Bjo\u0308rk', 'Björk')):
        got = go([S(1, tag)], dirs=[there])
        check(f'sort: {tag} into {there}', got[0] == [f'{there}/OK Computer/1.flac'], str(got))
    got = go([S(1, 'Mono')], dirs=['Möno', 'Mono', 'MONO'])
    check('sort: the exact name first', got[0] == ['Mono/OK Computer/1.flac'], str(got))
    for a, b in (('!!!', '???'), ('Air', 'Airbourne'), ('椎名林檎', '東京事変')):
        got = go([S(1, a)], dirs=[b])
        check(f'sort: {a} is not {b}', got[0] and not got[0][0].startswith(b), str(got))
    got = go([S(1, 'Moby', 'Moby'), S(2, 'Moby feat. X', 'Moby'), S(3, 'Y', '')])
    check('sort: the album artist decides', len(got[0]) == 3 and got[0][0].startswith('Moby/'), str(got))
    got = go([S(1, 'Moby'), S(2, 'Moby feat. X'), S(3, 'Moby (ft. Z)')])
    check('sort: guests do not count', len(got[0]) == 3 and got[0][0].startswith('Moby/'), str(got))
    got = go([S(1, 'A'), S(2, 'B')])
    check('sort: two artists: not sorted, choices', got[0] == [] and len(got[1]) == 2 and got[2][0] == 'album\tOK Computer\t\t2\tA\tB\tVarious Artists', str(got))
    got = go([S(1, 'A'), S(2, 'B')], artist='Various Artists')
    check('sort: the choice is taken', got[0] == ['Various Artists/OK Computer/1.flac', 'Various Artists/OK Computer/2.flac'], str(got))
    for song in (S(1, '', '', 'X'), S(1, 'A', '', '')):
        got = go([song])
        check('sort: a tag is missing: left alone', got[0] == [] and len(got[1]) == 1 and 'not sorted' in got[2][-1], str(got))
    got = go([S(1), S(2, 'Radiohead', '', '')])
    check('sort: one file without an album goes with the others', len(got[0]) == 2, str(got))
    got = go([S(1), S(2, 'Radiohead', '', 'Kid A')])
    check('sort: two albums in one download', got[0] == ['Radiohead/Kid A/2.flac', 'Radiohead/OK Computer/1.flac'], str(got))
    got = go([S(1), S(2), S(3)], have=[('Radiohead/OK Computer/01 - x.flac', 'song 1'), ('Radiohead/OK Computer/2.flac', 'other')])
    check('sort: only what is missing', got[0] == ['Radiohead/OK Computer/01 - x.flac', 'Radiohead/OK Computer/2.flac', 'Radiohead/OK Computer/3.flac'] and got[1] == ['x/1.flac', 'x/2.flac'], str(got))
    got = go([S(1, '../../up', '', '..'), S(2, '/etc', '', 'a/b')])
    root = os.path.join(d, str(n))
    check('sort: never outside', tree(root) == sorted(['music/' + p for p in got[0]] + ['in/' + p for p in got[1]]) and all(p.count('/') == 2 for p in got[0]) and len(got[0] + got[1]) == 2, str(got))


def cover_tests(d):
    song = flac([('artist', 'A'), ('album', 'Al')])
    pic = lambda n: rnd.randbytes(n)
    good = pic(5000)
    def go(name, extra, script='search a\nget 1\n', files=None, **kw):
        w = World(); out, lib = os.path.join(d, name, 'in'), os.path.join(d, name, 'lib')
        User(w, 'u', files or [('q\\x\\1.flac', song, FLAC)], extra=[(p, b, []) for p, b in extra], **kw)
        rc, o = run(w, script, out, extra=('-m', lib))
        return tree(lib), tree(out), o, lib
    got = go('front', [('q\\x\\back.jpg', pic(9000)), ('q\\x\\Folder.JPG', good), ('q\\x\\A - Al.jpg', pic(9999)), ('q\\x\\Scans\\cover.jpg', pic(9999)), ('q\\x\\notes.txt', pic(9999))])
    check('cover: the front one, with the album', got[0] == ['A/Al/1.flac', 'A/Al/cover.jpg'] and not got[1] and read(got[3], 'A/Al/cover.jpg') == good, str(got))
    got = go('any', [('q\\x\\A - Al.png', good), ('q\\x\\cd1.png', pic(9000)), ('q\\x\\tiny.png', pic(99)), ('q\\x\\huge.png', pic(4_000_000))])
    check('cover: one of another name', read(got[3], 'A/Al/cover.png') == good, str(got[:3]))
    got = go('none', [('q\\x\\back.jpg', good)])
    check('cover: none there: the songs all the same', got[0] == ['A/Al/1.flac'] and 'no cover' in got[2] and '1 done, 0 user not reachable, 0 failed' in got[2], str(got))
    got = go('up', [('q\\x\\cover.jpg', good)], files=[('q\\x\\1.flac', flac([('artist', 'A'), ('album', 'Al')]), FLAC), ('q\\x\\2.flac', flac([('artist', 'A feat. B'), ('album', 'Al')]), FLAC)])
    check('cover: no vote on the artist', len(got[0]) == 3, str(got))
    entry = lambda name, size: b'\1' + st(name) + u64(size) + st('') + u32(0)
    def silent():
        got = go('mute', [], mute=1)
        check('cover: no answer: the songs all the same', got[0] == ['A/Al/1.flac'] and 'not listed' in got[2], str(got))
    def bad(i, f):
        got = go(f'bad{i}', [], list=f)
        check(f'cover: bad list {i} survived', got[0] == ['A/Al/1.flac'], str(got))
    lists = (lambda t, x: b'junk', lambda t, x: zlib.compress(u32(t) + st(x) + u32(0xffffffff)), lambda t, x: zlib.compress(u32(t) + st(x) + u32(1) + st(x) + u32(0xffffffff) + entry('cover.jpg', 5000)[:9]),
                           lambda t, x: zlib.compress(u32(t) + st(x) + u32(1) + st(x) + u32(2) + entry('..\\..\\cover.jpg', 5000) + entry('/cover.jpg', 1 << 60)))
    with cf.ThreadPoolExecutor() as pool:   # each waits for a list that never comes
        for f in [pool.submit(silent)] + [pool.submit(bad, i, f) for i, f in enumerate(lists)]: f.result()


def sorted_download_tests(d):
    lib = os.path.join(d, 'lib'); os.makedirs(os.path.join(lib, 'moby', 'PLAY'))
    a, b = flac([('artist', 'A'), ('album', 'Mix')]), flac([('artist', 'B'), ('album', 'Mix')])
    w = World(); User(w, 'u', [('q\\1.flac', a, FLAC), ('q\\2.flac', b, FLAC)])
    p = subprocess.Popen([*RUNNER, CLIENT, '-T', '-s', '127.0.0.1', '-p', str(w.port), '-l', str(free_port()), '-w', '2', '-o', os.path.join(d, 'in'), '-m', lib], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    threading.Timer(30, p.kill).start()
    p.stdin.write(b'me\nx\nsearch a\nget 1\n'); p.stdin.flush()
    out = b''
    while b'artist 3 ' not in out:
        c = p.stdout.read1(4096)
        if not c: break
        out += c
    o, e = p.communicate(b'artist 9\nartist 2\nquit\n')
    check('pc: asked, answered, sorted', tree(lib) == ['B/Mix/1.flac', 'B/Mix/2.flac'] and b'No such number' in o and not e, (out + o + e).decode(errors='replace'))


def main():
    with tempfile.TemporaryDirectory() as d:
        tests = login_tests, download_tests, resume_tests, failure_tests, crowd_tests, hostile_tests, program_session, program_other, program_artist, program_link, inflate_tests, tag_tests, sort_tests, cover_tests, sorted_download_tests
        dirs = [os.path.join(d, t.__name__) for t in tests]
        for p in dirs: os.mkdir(p)
        with cf.ThreadPoolExecutor() as pool:  # they share nothing but the counters
            for f in [pool.submit(t, p) for t, p in zip(tests, dirs)]: f.result()
    print(f'{passed} passed, {failed} failed')
    return failed > 0


sys.exit(main())
