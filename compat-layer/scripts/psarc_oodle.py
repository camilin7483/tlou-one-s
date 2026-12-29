#!/usr/bin/env python3
"""PSARC TLOU PC: lista nombres o extrae una entrada de archivos 'oodl' (Oodle)
y 'zlib' usando el propio oo2core_9_win64.dll de la copia local (wine + bwrap).
Uso:
  psarc_oodle.py <psarc> --list [--grep regex] [--save names.txt]
  psarc_oodle.py <psarc> --get <nombre> --out <archivo>
Solo lectura; no toca la consola.
"""
import hashlib, json, os, re, struct, subprocess, sys, zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
HDR = struct.Struct('>4sI4sIIIII')


def md5(b):
    return hashlib.md5(b, usedforsecurity=False).digest()


class Codec:
    def __enter__(self):
        self.p = subprocess.Popen(['bash', str(HERE / 'bin/codec.sh')],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        return self

    def block(self, data, size):
        assert 0 < len(data) <= 65536 and 0 < size <= 65536
        self.p.stdin.write(struct.pack('<III', len(data), size, 0) + data)
        self.p.stdin.flush()
        raw = self.p.stdout.read(4)
        if len(raw) != 4:
            raise RuntimeError('codec dead: ' + repr(self.p.poll()))
        n = struct.unpack('<I', raw)[0]
        d = self.p.stdout.read(n)
        if len(d) != n:
            raise RuntimeError('codec short read')
        return d

    def __exit__(self, *exc):
        try:
            self.p.stdin.close(); self.p.stdout.close()
        except Exception:
            pass
        self.p.wait(timeout=20)


class Entry:
    def __init__(self, arc, raw):
        self.a = arc
        self.key = raw[:16]
        self.first = int.from_bytes(raw[16:20], 'big')
        self.length = int.from_bytes(raw[20:25], 'big')
        self.off = int.from_bytes(raw[25:30], 'big')
        n = (self.length + 65535) // 65536
        self.blocks = arc.blocks[self.first:self.first + n]
        assert len(self.blocks) == n
        self.size = sum(self.blocks)

    def __iter__(self):
        self.a.f.seek(self.off)
        for i, sz in enumerate(self.blocks):
            full = min(65536, self.length - i * 65536)
            data = self.a.f.read(sz)
            assert len(data) == sz
            if sz == full:
                yield data
            elif self.a.typ == b'oodl':
                yield self.a.codec.block(data, full)
            else:
                d = zlib.decompress(data)
                assert len(d) == full
                yield d

    def read(self):
        return b''.join(self)


class Archive:
    def __init__(self, path):
        self.path = Path(path)
        self.f = self.path.open('rb', buffering=0)
        h = HDR.unpack(self.f.read(32))
        assert h[0] == b'PSAR' and h[1] == 65540 and h[2] in (b'oodl', b'zlib') and h[4] == 30 and h[6] == 65536, h
        self.typ = h[2]
        table = self.f.read(h[3] - 32)
        self.blocks = [n or 65536 for n, in struct.iter_unpack('>H', table[30 * h[5]:])]
        self.keys = {}
        for i in range(h[5]):
            e = Entry(self, table[i * 30:(i + 1) * 30])
            self.keys[e.key] = e
        assert len(self.keys) == h[5]
        self.entries = sorted(self.keys.values(), key=lambda k: k.first)
        # Los psarcs grandes no siempre tienen los datos contiguos en orden de
        # bloque (hay huecos/duplicados); no se valida el layout aqui.
        self.codec = Codec().__enter__()
        self.by_name = {}
        try:
            man = self.keys[bytes(16)]
            names = man.read().split(b'\x00')
            for n in names:
                e = self.keys.get(md5(n))
                if e is not None:
                    self.by_name[n.decode('utf-8', 'replace')] = e
        except Exception:
            self.codec.__exit__(None, None, None)
            raise

    def close(self):
        self.codec.__exit__(None, None, None)
        self.f.close()


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument('psarc')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--grep', default='')
    ap.add_argument('--save', default='')
    ap.add_argument('--get', default='')
    ap.add_argument('--out', default='')
    ap.add_argument('--scan-regex', default='')
    ap.add_argument('--cohort', default='')
    ap.add_argument('--json', default='')
    ap.add_argument('--quiet', action='store_true')
    a = ap.parse_args()
    ar = Archive(a.psarc)
    try:
        if a.scan_regex:
            import time
            sys.path.insert(0, str(HERE))
            from pak_shaders import scan, cohort_tags
            rx = re.compile(a.scan_regex)
            known = cohort_tags(a.cohort) if a.cohort else {}
            seen = {}
            files = 0
            t0 = time.time()
            for n in sorted(ar.by_name):
                if not rx.search(n):
                    continue
                e = ar.by_name[n]
                if e.length > 512 * 1024 * 1024:
                    print('skip huge', n, e.length, file=sys.stderr)
                    continue
                data = e.read()
                files += 1
                for s in scan(data):
                    if s['tag'] not in seen:
                        s['file'] = n
                        s['known'] = (s['tag'] in known) if known else None
                        seen[s['tag']] = s
            new = [s for s in seen.values() if s['known'] is False]
            from collections import Counter
            print(f'# scan {a.psarc}: files={files} unique_shaders={len(seen)} new={len(new)} '
                  f'secs={time.time()-t0:.1f} stages_new={dict(Counter(s["stage"] for s in new))}', file=sys.stderr)
            if a.json:
                Path(a.json).write_text(json.dumps(list(seen.values()), indent=1))
            if not a.quiet:
                for s in sorted(seen.values(), key=lambda s: (s['stage'] or 0, s['tag'])):
                    print('%s %08x st=%s sm=%02x %6d %s' % ('NEW' if s['known'] is False else 'known',
                          s['tag'], s['stage'], s['model'] or 0, s['size'], s['file']))
            return 0
        if a.get:
            e = ar.by_name.get(a.get)
            if e is None:
                print('no existe en indice:', a.get, file=sys.stderr)
                return 1
            data = e.read()
            Path(a.out).write_bytes(data)
            print(f'{a.get} -> {a.out} ({len(data)} bytes)', file=sys.stderr)
            return 0
        names = sorted(ar.by_name)
        if a.grep:
            rx = re.compile(a.grep)
            names = [n for n in names if rx.search(n)]
        print(f'# {a.psarc}: type={ar.typ.decode()} entries={len(ar.keys)} named={len(ar.by_name)} shown={len(names)}', file=sys.stderr)
        if a.save:
            Path(a.save).write_text('\n'.join(names) + '\n')
        for n in names:
            print(n)
    finally:
        ar.close()


if __name__ == '__main__':
    sys.exit(main())
