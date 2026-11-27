"""BIOS LZ77 (0x10) streams, with VRAM-safe backreference distances."""
from collections import defaultdict, deque


def compress(data):
    """Optimal shortest-path BIOS LZ77 (0x10) encoder with dist >= 2 VRAM safety.

    Decompresses bit-identically with BIOS swi 0x11/0x12 and decompress() below.
    """
    data = bytes(data)
    n = len(data)
    if not 0 < n < (1 << 24):
        raise ValueError('BIOS LZ77 length outside 24-bit range')
    history = defaultdict(deque)
    best_len = bytearray(n)
    best_dist = [0] * n
    depth = 128
    for pos in range(n - 2):
        key = data[pos:pos + 3]
        cands = history[key]
        while cands and pos - cands[0] > 4096:
            cands.popleft()
        if cands:
            bl = 0
            bd = 0
            lim = 18 if n - pos >= 18 else n - pos
            checked = 0
            for prev in reversed(cands):
                dist = pos - prev
                if dist < 2:
                    continue  # BIOS VRAM output is written as halfwords
                k = 3
                while k < lim and data[prev + k] == data[pos + k]:
                    k += 1
                if k > bl:
                    bl, bd = k, dist
                    if k == lim:
                        break
                checked += 1
                if checked >= depth:
                    break
            if bl >= 3:
                best_len[pos] = bl
                best_dist[pos] = bd
        cands.append(pos)

    # Backward DP minimizing exact BIOS LZ77 bit cost (9 bits literal vs 17 bits ref)
    cost = [0] * (n + 1)
    choice = bytearray(n)
    for pos in range(n - 1, -1, -1):
        best_c = 9 + cost[pos + 1]
        best_k = 1
        bl = best_len[pos]
        if bl >= 3:
            for k in range(3, bl + 1):
                c = 17 + cost[pos + k]
                if c < best_c:
                    best_c = c
                    best_k = k
        cost[pos] = best_c
        choice[pos] = best_k

    out = bytearray([0x10]) + n.to_bytes(3, 'little')
    at = 0
    while at < n:
        flag = len(out)
        out.append(0)
        for bit in range(7, -1, -1):
            if at == n:
                break
            take = choice[at]
            if take >= 3:
                out[flag] |= 1 << bit
                ref = ((take - 3) << 12) | (best_dist[at] - 1)
                out.extend(ref.to_bytes(2, 'big'))
            else:
                out.append(data[at])
            at += take
    out.extend(bytes(-len(out) % 4))
    return bytes(out)


def decompress(data):
    if data[0] != 0x10:
        raise ValueError('Not a BIOS LZ77 stream')
    size = int.from_bytes(data[1:4], 'little')
    result = bytearray()
    at = 4
    while len(result) < size:
        flags = data[at]
        at += 1
        for bit in range(7, -1, -1):
            if len(result) == size:
                break
            if flags & (1 << bit):
                ref = int.from_bytes(data[at:at + 2], 'big')
                at += 2
                count, distance = (ref >> 12) + 3, (ref & 4095) + 1
                if distance < 2 or distance > len(result) or len(result) + count > size:
                    raise ValueError('Invalid VRAM backreference')
                for _ in range(count):
                    result.append(result[-distance])
            else:
                result.append(data[at])
                at += 1
    return bytes(result)
