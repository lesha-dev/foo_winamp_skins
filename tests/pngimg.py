"""Minimal PNG reading/writing and pixel comparison for skintest (Python 3, no dependencies).

Images are (w, h, px) with px a bytearray of RGB triples, row by row (alpha is dropped: every image
compared is opaque - captures force alpha 255, harness renders are composited on black)."""
import struct
import zlib


def load(path):
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError(f'{path}: not a PNG')
    i, idat, plte = 8, [], None
    w = h = depth = ctype = 0
    while i < len(data):
        n, t = struct.unpack('>I4s', data[i:i + 8])
        c = data[i + 8:i + 8 + n]
        i += 12 + n
        if t == b'IHDR':
            w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', c)
            if depth != 8 or interlace:
                raise ValueError(f'{path}: unsupported PNG (depth {depth}, interlace {interlace})')
        elif t == b'PLTE':
            plte = c
        elif t == b'IDAT':
            idat.append(c)
        elif t == b'IEND':
            break
    bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(b''.join(idat))
    stride = w * bpp
    prev = bytearray(stride)
    out = bytearray(w * h * 3)
    o = 0
    for y in range(h):
        f = raw[o]
        line = bytearray(raw[o + 1:o + 1 + stride])
        o += 1 + stride
        if f == 1:
            for x in range(bpp, stride):
                line[x] = (line[x] + line[x - bpp]) & 255
        elif f == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        prev = line
        base = y * w * 3
        if ctype == 2:
            out[base:base + w * 3] = line
        elif ctype == 6:
            row = out[base:base + w * 3]
            row[0::3], row[1::3], row[2::3] = line[0::4], line[1::4], line[2::4]
            out[base:base + w * 3] = row
        elif ctype == 3:
            for x in range(w):
                k = line[x] * 3
                out[base + x * 3:base + x * 3 + 3] = plte[k:k + 3]
        else:  # gray, gray + alpha
            for x in range(w):
                v = line[x * bpp]
                out[base + x * 3:base + x * 3 + 3] = bytes((v, v, v))
    return w, h, out


def save(path, w, h, px):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += px[y * w * 3:(y + 1) * w * 3]

    def chunk(t, c):
        return struct.pack('>I', len(c)) + t + c + struct.pack('>I', zlib.crc32(t + c) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b''))


def masked(w, h, rects):
    """A bytearray, 1 where a pixel is masked (excluded from comparisons); rects are (x, y, w, h)."""
    m = bytearray(w * h)
    for rx, ry, rw, rh in rects:
        for y in range(max(0, ry), min(h, ry + rh)):
            x0, x1 = max(0, rx), min(w, rx + rw)
            if x1 > x0:
                m[y * w + x0:y * w + x1] = b'\x01' * (x1 - x0)
    return m


def diff(a, b, rects=(), threshold=24):
    """Compares images a and b (as load() returns) over the union of their sizes, as modern_harness does: a pixel
    differs when a channel differs by more than threshold or it lies outside one of the images. Masked pixels
    (rects, in window coordinates) don't count. Returns (differing, counted, boxes): boxes are the bounding
    boxes (x0, y0, x1, y1, pixels) of clusters of differing pixels, largest first."""
    aw, ah, ap = a
    bw, bh, bp = b
    w, h = max(aw, bw), max(ah, bh)
    m = masked(w, h, rects) if rects else None
    pts = []
    counted = 0
    for y in range(h):
        if m is None and y < ah and y < bh and aw == bw and ap[y * aw * 3:(y + 1) * aw * 3] == bp[y * bw * 3:(y + 1) * bw * 3]:
            counted += w
            continue
        for x in range(w):
            if m is not None and m[y * w + x]:
                continue
            counted += 1
            if x >= aw or y >= ah or x >= bw or y >= bh:
                pts.append((x, y))
                continue
            i, j = (y * aw + x) * 3, (y * bw + x) * 3
            if abs(ap[i] - bp[j]) > threshold or abs(ap[i + 1] - bp[j + 1]) > threshold or abs(ap[i + 2] - bp[j + 2]) > threshold:
                pts.append((x, y))
    return len(pts), counted, clusters(pts)


def clusters(pts, gap=3, limit=4000):
    boxes = []
    for x, y in pts[:limit]:
        for bx in boxes:
            if bx[0] - gap <= x <= bx[2] + gap and bx[1] - gap <= y <= bx[3] + gap:
                bx[0], bx[1], bx[2], bx[3] = min(bx[0], x), min(bx[1], y), max(bx[2], x), max(bx[3], y)
                bx[4] += 1
                break
        else:
            boxes.append([x, y, x, y, 1])
    # merge overlapping boxes
    merged = True
    while merged:
        merged = False
        for i in range(len(boxes)):
            for j in range(i + 1, len(boxes)):
                p, q = boxes[i], boxes[j]
                if p[0] - gap <= q[2] and q[0] - gap <= p[2] and p[1] - gap <= q[3] and q[1] - gap <= p[3]:
                    boxes[i] = [min(p[0], q[0]), min(p[1], q[1]), max(p[2], q[2]), max(p[3], q[3]), p[4] + q[4]]
                    del boxes[j]
                    merged = True
                    break
            if merged:
                break
    boxes.sort(key=lambda bx: -bx[4])
    return [tuple(bx) for bx in boxes]


def crop_pair(a, b, box, scale, pad=4):
    """box (x0, y0, x1, y1) of both images, padded, scaled up; a above b with a 2-px magenta line between.
    Returns (w, h, px)."""
    aw, ah, ap = a
    bw, bh, bp = b
    x0, y0 = max(0, box[0] - pad), max(0, box[1] - pad)
    x1, y1 = min(max(aw, bw), box[2] + 1 + pad), min(max(ah, bh), box[3] + 1 + pad)
    cw, ch = x1 - x0, y1 - y0
    ow, oh = cw * scale, ch * scale * 2 + 2
    out = bytearray(b'\xff\x00\xff' * (ow * oh))
    for k, (iw, ih, ip) in enumerate((a, b)):
        top = k * (ch * scale + 2)
        for y in range(ch):
            sy = y0 + y
            row = bytearray()
            for x in range(cw):
                sx = x0 + x
                c = ip[(sy * iw + sx) * 3:(sy * iw + sx) * 3 + 3] if sx < iw and sy < ih else b'\xff\x00\xff'
                row += bytes(c) * scale
            for r in range(scale):
                o = ((top + y * scale + r) * ow) * 3
                out[o:o + ow * 3] = row
    return ow, oh, out
