"""drop_dj_runs.py <dj-index.lsix> <dj-not-dj.txt> <out.lsix>  - leaves sounds that aren't the DJ out of the DJ list.

dj-index.lsix holds chains of packet fingerprints (key = crc32(previous packet) << 32 | crc32(packet)). Every
chain (a 12-packet block of one recording) that contains a key listed in dj-not-dj.txt is dropped whole, so the
mod never takes that sound (horn, siren, alarm...) for the DJ. Lines starting with # are comments.
"""
import struct
import sys


def load_keys(path):
    out = set()
    for line in open(path, encoding='utf-8'):
        line = line.strip()
        if line and not line.startswith('#'):
            out.add(int(line, 16))
    return out


def drop(index, bad):
    """index: {key: tag}. Returns the index without every chain that holds a bad key."""
    nxt, prv = {}, {}
    for k in index:
        a, b = k >> 32, k & 0xFFFFFFFF
        nxt.setdefault(a, set()).add(b)
        prv.setdefault(b, set()).add(a)
    # every packet linked to a bad key, walking both ways along the chain
    todo = []
    for k in bad:
        if k in index:
            todo += [k >> 32, k & 0xFFFFFFFF]
    seen = set()
    while todo:
        p = todo.pop()
        if p in seen:
            continue
        seen.add(p)
        todo += list(nxt.get(p, ())) + list(prv.get(p, ()))
    return {k: v for k, v in index.items() if (k >> 32) not in seen and (k & 0xFFFFFFFF) not in seen}


def read_lsix(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'LSIX' + struct.pack('<I', 1), 'not an LSIX v1 file'
    n = struct.unpack_from('<I', d, 8)[0]
    return dict(struct.unpack_from('<QI', d, 12 + i * 12) for i in range(n))


def write_lsix(path, index):
    with open(path, 'wb') as o:
        o.write(b'LSIX' + struct.pack('<II', 1, len(index)))
        for k in sorted(index):
            o.write(struct.pack('<QI', k, index[k]))


if __name__ == '__main__':
    src, keys, out = sys.argv[1:4]
    index = read_lsix(src)
    bad = load_keys(keys)
    kept = drop(index, bad)
    write_lsix(out, kept)
    print(f"{len(bad)} listed keys ({sum(1 for k in bad if k in index)} in the list): "
          f"{len(index) - len(kept)} fingerprint pairs dropped, {len(kept)} kept -> {out}")
