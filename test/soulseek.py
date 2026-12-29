"""The Soulseek test client (soulseek/) against a fake server and fake users on loopback; run by `make soulseek-test`.

Nothing here touches the real network. Usage: soulseek.py CLIENT
"""
import concurrent.futures as cf, hashlib, os, random, re, socket, struct, subprocess, sys, tempfile, threading, time, zlib

CLIENT = os.path.abspath(sys.argv[1])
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

    def serve(self):
        self.conn, _ = self.sock.accept()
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
                if 'deny' in self.kw: s.sendall(msg(50, st(path) + st(self.kw['deny'])))
                else:
                    s.sendall(msg(44, st(path) + u32(7)))
                    token = random.getrandbits(31)
                    data = next(d for p, d, _ in self.files if (p if isinstance(p, bytes) else p.encode()) == path)
                    self.pending[token] = data
                    s.sendall(msg(40, u32(1) + u32(token) + st(path) + u64(len(data))))
            elif code == 41:
                token = r.u32()
                if r.u8(): threading.Thread(target=self.upload, args=(self.pending.pop(token), token), daemon=True).start()
            else: self.replies.append((code, r.b[4:]))

    def upload(self, data, token):
        try:
            s = self.connect('F')
            s.sendall(u32(token))
            off = struct.unpack('<Q', exact(s, 8))[0]
            self.offsets.append(off)
            cut = self.kw.pop('cut', None)
            s.sendall(data[off:cut])
            if cut: s.close()
            else: s.settimeout(10), s.recv(1)  # the downloader closes
        except (EOFError, OSError): pass


def run(w, script, out, wait=2, timeout=40, during=None, extra=()):
    port = free_port()
    p = subprocess.Popen([CLIENT, '-T', '-s', '127.0.0.1', '-p', str(w.port), '-l', str(port), '-w', str(wait), '-o', out, *extra],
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


def main():
    with tempfile.TemporaryDirectory() as d:
        tests = login_tests, download_tests, resume_tests, failure_tests, crowd_tests, hostile_tests
        dirs = [os.path.join(d, t.__name__) for t in tests]
        for p in dirs: os.mkdir(p)
        with cf.ThreadPoolExecutor() as pool:  # they share nothing but the counters
            for f in [pool.submit(t, p) for t, p in zip(tests, dirs)]: f.result()
    print(f'{passed} passed, {failed} failed')
    return failed > 0


sys.exit(main())
