#!/usr/bin/env python3
"""Our own programs: /usr/bin/m1plus-slsk, built from soulseek/ (docs/modules/soulseek.md "The background program"), and
/usr/bin/m1plus-tagfix, from tagfix/ (docs/modules/fixartists.md).

Static programs for the player's processor, compiled with the pinned ziglang package (clang with musl libc), so they
depend on nothing in the firmware. The Soulseek and Fix Artists pages (patch/soulseek.c, patch/fixartist.c) start them.

Usage: mod_slsk.py SRC_WORKDIR OUT_WORKDIR SOURCE_SHA     (OUT == SRC edits in place; SOURCE_SHA keys the build cache)
"""
import hashlib, os, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from modlib import clone_workdir
import paths

PROGRAMS = {   # below the rootfs: the sources, then the headers they read
    'usr/bin/m1plus-slsk': (('soulseek/slsk.c', 'soulseek/inflate.c', 'soulseek/tags.c', 'soulseek/sort.c', 'soulseek/device.c'), ('soulseek/slsk.h', 'soulseek/tags.h', 'soulseek/card.h')),
    'usr/bin/m1plus-tagfix': (('tagfix/tagfix.c',), ('soulseek/card.h',)),
}
MODE, MTIME = 0o755, 1750924035   # a stock mtime, so the build is deterministic
# nan2008: the player's kernel refuses to start a program whose ELF header does not say so, as every stock program does
FLAGS = ['-target', 'mipsel-linux-musleabi', '-mcpu=mips32r2+nan2008', '-std=gnu11', '-Os', '-static', '-s', '-Wall', '-Wextra', '-Werror']


def source_sha():
    h = hashlib.sha256(' '.join(FLAGS).encode())
    for rel, files in PROGRAMS.items():
        h.update(rel.encode() + b'\0')
        for name in files[0] + files[1]:
            with open(os.path.join(paths.ROOT, name), 'rb') as f: h.update(name.encode() + b'\0' + f.read())
    return h.hexdigest()


def added_rels(stock_rootfs=None, *args):
    return list(PROGRAMS)


def build(rel, out):
    cache = os.path.join(paths.WORK, 'cache', 'zig')
    env = {**os.environ, 'ZIG_GLOBAL_CACHE_DIR': cache, 'ZIG_LOCAL_CACHE_DIR': cache}
    subprocess.run([sys.executable, '-I', '-m', 'ziglang', 'cc', *FLAGS, '-o', out, *PROGRAMS[rel][0]], check=True, cwd=paths.ROOT, env=env)


def apply(out):
    for rel in PROGRAMS:
        path = os.path.join(out, 'rootfs', rel)
        assert not os.path.exists(path), path
        build(rel, os.path.abspath(path))
        with open(path, 'rb') as f: head = f.read(40)
        assert head[:7] == b'\x7fELF\1\1\1' and head[18:20] == b'\x08\0', 'not a 32-bit little-endian MIPS program'
        assert head[37] & 4, 'not marked nan2008: the player would not start it'
        os.chmod(path, MODE); os.utime(path, (MTIME, MTIME))
        print(f'programs: /{rel} ({os.path.getsize(path)} bytes)')


if __name__ == '__main__':
    assert sys.argv[3] == source_sha(), 'soulseek/ or tagfix/ changed during the build'
    clone_workdir(sys.argv[1], sys.argv[2]); apply(sys.argv[2])
