#!/usr/bin/env python3
"""The Soulseek test program: /usr/bin/m1plus-slsk, built from soulseek/ (docs/modules/soulseek.md "On the player").

A static program for the player's processor, compiled with the pinned ziglang package (clang with musl libc), so it
depends on nothing in the firmware. patch/soulseek.c starts it from Settings > Developer.

Usage: mod_slsk.py SRC_WORKDIR OUT_WORKDIR SOURCE_SHA     (OUT == SRC edits in place; SOURCE_SHA keys the build cache)
"""
import hashlib, os, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from modlib import clone_workdir
import paths

SRC = os.path.join(paths.ROOT, 'soulseek')
SOURCES = ('slsk.c', 'inflate.c', 'tags.c', 'sort.c', 'device.c')
REL = 'usr/bin/m1plus-slsk'
MODE, MTIME = 0o755, 1750924035   # a stock mtime, so the build is deterministic
# nan2008: the player's kernel refuses to start a program whose ELF header does not say so, as every stock program does
FLAGS = ['-target', 'mipsel-linux-musleabi', '-mcpu=mips32r2+nan2008', '-std=gnu11', '-Os', '-static', '-s', '-Wall', '-Wextra', '-Werror']


def source_sha():
    h = hashlib.sha256(' '.join(FLAGS).encode())
    for name in SOURCES + ('slsk.h', 'tags.h'):
        with open(os.path.join(SRC, name), 'rb') as f: h.update(name.encode() + b'\0' + f.read())
    return h.hexdigest()


def added_rels(stock_rootfs=None, *args):
    return [REL]


def build(out):
    cache = os.path.join(paths.WORK, 'cache', 'zig')
    env = {**os.environ, 'ZIG_GLOBAL_CACHE_DIR': cache, 'ZIG_LOCAL_CACHE_DIR': cache}
    subprocess.run([sys.executable, '-I', '-m', 'ziglang', 'cc', *FLAGS, '-o', out, *SOURCES], check=True, cwd=SRC, env=env)


def apply(out):
    path = os.path.join(out, 'rootfs', REL)
    assert not os.path.exists(path), path
    build(os.path.abspath(path))
    with open(path, 'rb') as f: head = f.read(40)
    assert head[:7] == b'\x7fELF\1\1\1' and head[18:20] == b'\x08\0', 'not a 32-bit little-endian MIPS program'
    assert head[37] & 4, 'not marked nan2008: the player would not start it'
    os.chmod(path, MODE); os.utime(path, (MTIME, MTIME))
    print(f'soulseek: /{REL} ({os.path.getsize(path)} bytes)')


if __name__ == '__main__':
    assert sys.argv[3] == source_sha(), 'soulseek/ changed during the build'
    clone_workdir(sys.argv[1], sys.argv[2]); apply(sys.argv[2])
