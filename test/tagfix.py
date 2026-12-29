#!/usr/bin/env python3
"""The Fix Artists program (tagfix/tagfix.c, docs/modules/fixartists.md) on made-up and real FLAC files: names, titles, the untouched rest, damage, a full stop at any moment.

Usage: test/tagfix.py PROGRAM     (RUNNER: an emulator to run it with)
"""
import os, random, shutil, signal, struct, subprocess, sys, tempfile, time

RUNNER, PROG = os.environ.get('RUNNER', '').split(), os.path.abspath(sys.argv[1])
passed = failed = 0
VENDOR = b'reference libFLAC 1.4.3'
PIC, SEEK, INFO = bytes(range(256)) * 40, bytes(18 * 5), bytes(34)


def check(name, ok, detail=''):
    global passed, failed
    if ok: passed += 1
    else: failed += 1; print(f'FAIL: {name} {str(detail)[:900]}')


def le(n): return struct.pack('<I', n)
def block(kind, b, last=False): return bytes([kind | (128 if last else 0)]) + len(b).to_bytes(3, 'big') + b
def comment(tags): return le(len(VENDOR)) + VENDOR + le(len(tags)) + b''.join(le(len(t.encode())) + t.encode() for t in tags)
def flac(tags, audio, pad=100, tagged=True):
    return b'fLaC' + block(0, INFO) + block(3, SEEK) + (block(4, comment(tags)) if tagged else b'') + block(6, PIC) + block(1, bytes(pad), True) + audio
def parse(b):
    """(blocks but comment and padding, the tags, the audio)"""
    assert b[:4] == b'fLaC'; i, rest, tags, last = 4, [], None, False
    while not last:
        last, kind, n = b[i] & 128, b[i] & 127, int.from_bytes(b[i + 1:i + 4], 'big'); d = b[i + 4:i + 4 + n]; i += 4 + n
        if kind == 4:
            j = 4 + struct.unpack_from('<I', d)[0]; k = struct.unpack_from('<I', d, j)[0]; j += 4; tags = []
            for _ in range(k): m = struct.unpack_from('<I', d, j)[0]; tags.append(d[j + 4:j + 4 + m].decode()); j += 4 + m
            assert j == n
        elif kind != 1: rest.append((kind, d))
    return rest, tags, b[i:]


class Album:
    def __init__(self, d, songs):
        self.d = tempfile.mkdtemp(dir=d); self.music = os.path.join(self.d, "Some 'Album'"); os.mkdir(self.music)
        self.out, self.undo, self.paths, self.audio = os.path.join(self.d, 'out'), os.path.join(self.d, 'undo'), [], []
        for i, tags in enumerate(songs):
            self.paths.append(os.path.join(self.music, f'{i:02}.flac')); self.audio.append(random.Random(i).randbytes(300_000 + i))
            with open(self.paths[-1], 'wb') as f: f.write(tags if isinstance(tags, bytes) else flac(tags, self.audio[-1]))
            os.utime(self.paths[-1], (1e9, 1e9))
    def cmd(self, mode, name='', guests=1):
        with open(os.path.join(self.d, 'in'), 'w') as f: f.write(f'{name}\n{guests}\n' + ''.join(p + '\n' for p in self.paths))
        return [*RUNNER, PROG, mode, os.path.join(self.d, 'in'), self.out, self.undo]
    def run(self, mode, name='', guests=1, usb=None):
        r = subprocess.run(self.cmd(mode, name, guests), capture_output=True, timeout=60, env={**os.environ, 'TAGFIX_USB': usb or '/nonexistent'})
        check(f'{mode}: ends well', r.returncode == 0 and not r.stderr, r.stderr.decode())
        with open(self.out, errors='replace') as f: return [x.split('\t') for x in f.read().split('\n')[:-1]]
    def tags(self, i=0): return parse(self.bytes(i))[1]
    def bytes(self, i=0):
        with open(self.paths[i], 'rb') as f: return f.read()
    def files(self): return sorted(os.listdir(self.music))


def name_tests(d):
    a = Album(d, [['TITLE=One', 'ARTIST=A & B', 'ALBUMARTIST=A & B'], ['title=Two', 'Artist=A & B feat. C', 'albumartist=A & B'], ['TITLE=3', 'ARTIST=A', 'ARTIST=B', 'ALBUMARTIST=A & B'], b'ID3 not flac'])
    r = a.run('list')
    check('list: the album artist first, then by songs', r == [['N', '1', 'A & B'], ['N', '1', 'A & B feat. C'], ['N', '1', 'A, B'], ['B', '4', '3'], ['D']], r)
    before = [a.bytes(i) for i in range(4)]
    r = a.run('plan', 'A & B'); check('plan: the titles that change', r == [['T', 'Two', 'Two (feat. C)'], ['B', '4', '3'], ['D']], r)
    r = a.run('plan', 'A & B', 0); check('plan: titles kept', r == [['B', '4', '3'], ['D']], r)
    check('list and plan change no file', before == [a.bytes(i) for i in range(4)] and not os.path.exists(a.undo))
    for artist, name, title, want in (   # artist line, merged name, title, new title
            ('Czarface, Frankie Pulitzer, Kool Keith', 'Czarface & Frankie Pulitzer', 'X', 'X (feat. Kool Keith)'), ('Common feat. Bilal & Lyte', 'Common', 'X', 'X (feat. Bilal & Lyte)'),
            ('Common (feat. Bilal)', 'common', 'X', 'X (feat. Bilal)'), ('A ft. B, C', 'A', 'X', 'X (feat. B, C)'), ('Q & R feat. Z', 'A', 'X', 'X (feat. Q & R, Z)'), ('Commoner', 'Common', 'X', 'X (feat. Commoner)'),
            ('Common feat. Bilal', 'Common', 'X (feat. Bilal)', None), ('Common feat. Bilal', 'Common', 'X ft. someone', None), ('Common feat. Bilal', 'Common', 'Song for Bilal', None),
            ('Nas', 'Various Artists', 'X', 'X (Nas)'), ('Kacy & Clayton', 'Kacy & Clayton, Marlon Williams', 'X', None), ('AC/DC', 'AC/DC', 'X', None), ('AC/DC', 'Someone', 'X', 'X (feat. AC/DC)'),
            ('Björk; Räv', 'Björk', 'Å', 'Å (feat. Räv)'), ('Common feat. ', 'Common', 'X', None), ('A & B', 'A', 'Defeat', 'Defeat (feat. B)')):
        r = Album(d, [[f'TITLE={title}', f'ARTIST={artist}']]).run('plan', name)
        check(f'{artist!r} in {name!r}, {title!r}', [x[2] for x in r if x[0] == 'T'] == ([want] if want else []), r)


def fix_tests(d):
    full = ['TITLE=Song', 'ARTIST=Common', 'ARTIST=Bilal', 'ARTISTS=Common', 'ARTISTS=Bilal', 'ARTISTSORT=Common; Bilal; Lyte, MC', 'Album Artist=Common', 'ALBUMARTISTSORT=x', 'ALBUM=Be', 'COMMENT=a=b\tc\nd', 'COMMENT=', 'odd', 'MUSICBRAINZ_ARTISTID=1']
    a = Album(d, [full, ['ARTIST=Common', 'ALBUM=Be'], ['TITLE=T', 'ARTIST=Common', 'ALBUMARTIST=Common'], b'fLaC' + bytes(3), flac([], b'audio' * 999, tagged=False)])
    before = [a.bytes(i) for i in range(5)]
    r = a.run('fix', 'Common')
    check('every artist field is the one name, the rest as it was', a.tags() == ['TITLE=Song (feat. Bilal)', 'ARTIST=Common', 'ARTISTS=Common', 'ARTISTSORT=Common', 'Album Artist=Common', 'ALBUMARTISTSORT=Common', *full[8:], 'ALBUMARTIST=Common'], a.tags())
    check('no title: none is made', a.tags(1) == ['ARTIST=Common', 'ALBUM=Be', 'ALBUMARTIST=Common'], a.tags(1))
    check('a file without tags gets the two', a.tags(4) == ['ARTIST=Common', 'ALBUMARTIST=Common'], a.tags(4))
    check('the sound, the pictures and the other blocks are the same bytes', all(parse(a.bytes(i))[0] == parse(before[i])[0] and parse(a.bytes(i))[2] == parse(before[i])[2] for i in (0, 1, 2, 4)))
    check('a song that needs nothing is not written', a.bytes(2) == before[2])
    check('a damaged file is left alone and named', a.bytes(3) == before[3] and [x[0] for x in r if x[-1] == 'damaged'] == ['E'], r)
    check('the report', r[0] == ['P', '5', '5'] and r[1] == ['F', a.paths[0], 'Common', 'Common', 'Song (feat. Bilal)'] and r[2] == ['F', a.paths[1], 'Common', 'Common', ''] and r[-1] == ['D'], r)
    check('dates kept, nothing left behind', os.stat(a.paths[0]).st_mtime == 1e9 and len(a.files()) == 5, a.files())
    now = a.bytes(); r = a.run('undo', a.paths[0]); check('undo: the song that plays is left, and can be undone later', a.bytes() == now and ['E', a.paths[0], 'it is playing'] in r and os.path.exists(a.undo), r)
    r = a.run('undo')
    check('undo: the tags as they were', [parse(a.bytes(i))[1] for i in (0, 1, 2)] == [parse(before[i])[1] for i in (0, 1, 2)] and parse(a.bytes(4))[1] in ([], None), r)
    check('undo: the report and the end of it', ['F', a.paths[0], 'Common / Bilal', 'Common', 'Song'] in r and not os.path.exists(a.undo), r)
    r = a.run('undo'); check('undo twice', r[-2:] == [['E', '', 'nothing to undo'], ['D']], r)
    r = a.run('fix', ''); check('no name: nothing done', r[1][0] == 'E' and a.tags(1) == ['ARTIST=Common', 'ALBUM=Be'], r)


def stop_tests(d):
    a = Album(d, [[f'TITLE={i}', 'ARTIST=A feat. B'] for i in range(12)]); good = [parse(a.bytes(i)) for i in range(12)]
    def whole(what):   # each song is the old one or the new one, never a part
        ok = 0
        for i in range(12):
            r, t, s = parse(a.bytes(i))
            check(f'{what}: song {i} is whole', (r, s) == (good[i][0], good[i][2]) and t in (good[i][1], [f'TITLE={i} (feat. B)', 'ARTIST=A', 'ALBUMARTIST=A']), t); ok += t != good[i][1]
        return ok
    for i, sig in enumerate([signal.SIGKILL] * 6 + [signal.SIGTERM] * 4):
        p = subprocess.Popen(a.cmd('fix', 'A'), env={**os.environ, 'TAGFIX_USB': '/nonexistent'}); time.sleep(.02 + i % 6 * .02); p.send_signal(sig); p.wait()
        whole(f'stopped {i}')
        if os.path.exists(a.undo): a.run('undo'); check('then undone', [a.tags(i) for i in range(12)] == [g[1] for g in good])
    a.run('fix', 'A'); check('and finished', whole('finished') == 12 and len(a.files()) == 12, a.files())
    a = Album(d, [['ARTIST=A', 'ARTIST=B']]); b = a.bytes(); r = a.run('fix', 'A', usb=d)
    check('USB storage is on: no song is touched', a.bytes() == b and r[-1] == ['D'], r)
    a = Album(d, [['ARTIST=A', 'ARTIST=B']]); b = a.bytes(); os.chmod(a.music, 0o500); r = a.run('fix', 'A'); os.chmod(a.music, 0o700)
    check('a folder that cannot be written', a.bytes() == b and r[1][0] == 'E', r)


def rough_tests(d):
    r = random.Random(5); base = flac(['TITLE=x', 'ARTIST=A feat. B', 'ALBUMARTIST=A'], b'z' * 5000)
    songs = []
    for _ in range(250):
        b = bytearray(base[:r.choice((len(base), r.randrange(len(base))))])
        for _ in range(r.randrange(1, 5)):
            if b: b[r.choice((r.randrange(len(b)), r.randrange(min(len(b), 400))))] = r.randrange(256)
        songs.append(bytes(b))
    a = Album(d, songs); a.run('list'); a.run('plan', 'A'); x = a.run('fix', 'A')
    check('damaged files: each is answered for', len([l for l in x if l[0] in 'EF']) == 250, len(x))
    check('damaged files: those refused are untouched', all(a.bytes(i) == songs[i] for i, p in enumerate(a.paths) if any(l[0] == 'E' and l[1] == p for l in x)))
    a.run('undo')


def real_tests(d):
    if not shutil.which('flac') or not shutil.which('metaflac'): print('  no flac here: the real files are skipped'); return
    a = Album(d, []); raw = os.path.join(a.d, 'x.raw')
    with open(raw, 'wb') as f: f.write(random.Random(1).randbytes(400_000))
    p = os.path.join(a.music, 'real.flac'); a.paths = [p]
    subprocess.run(['flac', '-s', '--force-raw-format', '--endian=little', '--sign=signed', '--channels=2', '--bps=16', '--sample-rate=44100', '-o', p, '-T', 'ARTIST=A feat. B', '-T', 'TITLE=T', raw], check=True)
    md5 = lambda: subprocess.run(['metaflac', '--show-md5sum', p], capture_output=True, check=True).stdout
    one = md5(); a.run('fix', 'A')
    t = subprocess.run(['flac', '-s', '-t', p], capture_output=True); tags = subprocess.run(['metaflac', '--export-tags-to=-', p], capture_output=True).stdout.decode().split('\n')
    check('a real file: decodes, same sound, tags read by metaflac', t.returncode == 0 and md5() == one and {'ARTIST=A', 'ALBUMARTIST=A', 'TITLE=T (feat. B)'} <= set(tags), (t.stderr, tags))


with tempfile.TemporaryDirectory() as d:
    for f in (name_tests, fix_tests, stop_tests, rough_tests, real_tests): f(d)
print(f'{passed} passed, {failed} failed'); sys.exit(failed > 0)
