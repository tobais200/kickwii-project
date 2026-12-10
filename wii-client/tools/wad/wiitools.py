"""Herramientas minimas para banners de canal Wii: U8, IMD5, IMET, LZ77, TPL."""
import struct, hashlib

# ---------------- U8 ----------------
def u8_unpack(data):
    assert data[:4] == b'\x55\xAA\x38\x2D', 'no es U8'
    root_off, hdr_size, data_off = struct.unpack('>III', data[4:16])
    def node(i):
        o = root_off + i * 12
        t = data[o]; name_off = int.from_bytes(data[o+1:o+4], 'big')
        a, b = struct.unpack('>II', data[o+4:o+12])
        return t, name_off, a, b
    _, _, _, total = node(0)
    str_base = root_off + total * 12
    def name(off):
        e = data.index(b'\0', str_base + off)
        return data[str_base + off:e].decode()
    files = {}  # path -> bytes ; dirs listed with None
    stack = [(total, '')]
    i = 1
    dir_end = [(total, '')]
    path_stack = []
    ends = []
    while i < total:
        while ends and i >= ends[-1]:
            ends.pop(); path_stack.pop()
        t, no, a, b = node(i)
        n = name(no)
        p = '/'.join(path_stack + [n])
        if t == 1:
            files[p] = None
            path_stack.append(n); ends.append(b)
        else:
            files[p] = data[a:a+b]
        i += 1
    return files

def u8_pack(files):
    """files: dict ordenado path->bytes|None (None = carpeta). Se arma el arbol."""
    # construir arbol
    tree = {}
    for p, v in files.items():
        parts = p.split('/')
        d = tree
        for part in parts[:-1]:
            d = d.setdefault(part, {})
        if v is None: d.setdefault(parts[-1], {})
        else: d[parts[-1]] = v
    nodes = []   # [type, name, a, b]
    names = b'\0'
    def add_name(n):
        nonlocal names
        off = len(names); names += n.encode() + b'\0'; return off
    nodes.append([1, 0, 0, 0])
    file_datas = []
    def walk(d, parent_idx):
        for k in sorted(d.keys(), key=lambda s: s.lower()):
            v = d[k]
            if isinstance(v, dict):
                idx = len(nodes); nodes.append([1, add_name(k), parent_idx, 0])
                walk(v, idx)
                nodes[idx][3] = len(nodes)
            else:
                idx = len(nodes); nodes.append([0, add_name(k), 0, len(v)])
                file_datas.append((idx, v))
    walk(tree, 0)
    nodes[0][3] = len(nodes)
    root_off = 0x20
    hdr_size = len(nodes) * 12 + len(names)
    data_off = (root_off + hdr_size + 0x1F) & ~0x1F
    out = bytearray(data_off)
    cur = data_off
    blobs = bytearray()
    for idx, v in file_datas:
        nodes[idx][2] = cur + len(blobs)
        blobs += v
        while len(blobs) % 0x20: blobs += b'\0'
    struct.pack_into('>4sIII', out, 0, b'\x55\xAA\x38\x2D', root_off, hdr_size, data_off)
    o = root_off
    for t, no, a, b in nodes:
        out[o] = t; out[o+1:o+4] = no.to_bytes(3, 'big'); struct.pack_into('>II', out, o+4, a, b); o += 12
    out[o:o+len(names)] = names
    return bytes(out) + bytes(blobs)

# ---------------- LZ77 (tipo 0x10 de Nintendo) ----------------
def lz77_decompress(d):
    # d empieza con "LZ77" y luego 0x10 + tamano (24 bits LE)
    if d[:4] == b'LZ77': d = d[4:]
    assert d[0] == 0x10
    size = d[1] | (d[2] << 8) | (d[3] << 16)
    out = bytearray(); i = 4
    while len(out) < size:
        flags = d[i]; i += 1
        for bit in range(8):
            if len(out) >= size: break
            if flags & (0x80 >> bit):
                b1, b2 = d[i], d[i+1]; i += 2
                n = (b1 >> 4) + 3; disp = ((b1 & 0xF) << 8 | b2) + 1
                for _ in range(n): out.append(out[-disp])
            else:
                out.append(d[i]); i += 1
    return bytes(out)

# ---------------- IMD5 ----------------
def imd5_strip(d):
    assert d[:4] == b'IMD5'
    return d[32:]

def imd5_wrap(payload):
    return b'IMD5' + struct.pack('>I', len(payload)) + b'\0' * 8 + hashlib.md5(payload).digest() + payload

def load_bin(d):
    """IMD5 (+LZ77 opcional) + U8 -> (files, era_lz77)"""
    p = imd5_strip(d)
    lz = p[:4] == b'LZ77'
    if lz: p = lz77_decompress(p)
    return u8_unpack(p), lz

# ---------------- IMET ----------------
LANGS = 10  # jp en de fr es it nl zhs zht ko

def build_imet(icon_size, banner_size, sound_size, title, region_bytes):
    """region_bytes: los 0x600 bytes originales (para conservar campos desconocidos)."""
    r = bytearray(region_bytes)
    assert r[0x40:0x44] == b'IMET'
    struct.pack_into('>III', r, 0x4C, icon_size, banner_size, sound_size)
    # nombres: 10 idiomas x 2 lineas x 21 chars utf-16be = 84 bytes por idioma
    base = 0x5C
    for lang in range(LANGS):
        o = base + lang * 84
        t = title.encode('utf-16-be')[:42].ljust(42, b'\0')
        r[o:o+42] = t
        r[o+42:o+84] = b'\0' * 42
    r[0x5F0:0x600] = b'\0' * 16
    r[0x5F0:0x600] = hashlib.md5(bytes(r[0x40:0x600])).digest() if False else hashlib.md5(bytes(r)).digest()
    return bytes(r)

# ---------------- TPL ----------------
def tpl_info(d):
    assert d[:4] == b'\x00\x20\xAF\x30'
    n, tab = struct.unpack('>II', d[4:12])
    imgs = []
    for k in range(n):
        ih, ph = struct.unpack('>II', d[tab + 8*k: tab + 8*k + 8])
        h, w, fmt, doff = struct.unpack('>HHII', d[ih:ih+12])
        imgs.append(dict(w=w, h=h, fmt=fmt, off=doff, hdr=ih, pal=ph))
    return imgs

def _rgba8_encode(img):
    w, h = img.size; px = img.load(); out = bytearray()
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            ar = bytearray(); gb = bytearray()
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    r, g, b, a = px[x, y] if x < w and y < h else (0, 0, 0, 0)
                    ar += bytes((a, r)); gb += bytes((g, b))
            out += ar + gb
    return bytes(out)

def _rgb5a3_encode(img):
    w, h = img.size; px = img.load(); out = bytearray()
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    r, g, b, a = px[x, y] if x < w and y < h else (0, 0, 0, 0)
                    if a >= 0xE0:
                        v = 0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)
                    else:
                        v = ((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4)
                    out += struct.pack('>H', v)
    return bytes(out)

def _ia8_encode(img):
    w, h = img.size; px = img.load(); out = bytearray()
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    r, g, b, a = px[x, y] if x < w and y < h else (0, 0, 0, 0)
                    out += bytes((a, (r * 30 + g * 59 + b * 11) // 100))
    return bytes(out)

def _rgb565_encode(img):
    w, h = img.size; px = img.load(); out = bytearray()
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    r, g, b, a = px[x, y] if x < w and y < h else (0, 0, 0, 0)
                    out += struct.pack('>H', ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
    return bytes(out)

ENCODERS = {6: _rgba8_encode, 5: _rgb5a3_encode, 3: _ia8_encode, 4: _rgb565_encode}

def tpl_replace(d, img):
    """Reemplaza la primera imagen del TPL conservando tamano y formato."""
    info = tpl_info(d)[0]
    if info['fmt'] not in ENCODERS:
        raise ValueError('formato TPL %d no soportado' % info['fmt'])
    img = img.convert('RGBA').resize((info['w'], info['h']))
    enc = ENCODERS[info['fmt']](img)
    out = bytearray(d)
    end = info['off'] + len(enc)
    if end > len(out): out += b'\0' * (end - len(out))
    out[info['off']:end] = enc
    return bytes(out)

def tpl_new_rgba8(img):
    """TPL nuevo de una imagen RGBA8."""
    img = img.convert('RGBA')
    w, h = img.size
    enc = _rgba8_encode(img)
    hdr = bytearray(0x40)
    struct.pack_into('>4sII', hdr, 0, b'\x00\x20\xAF\x30', 1, 0x0C)
    struct.pack_into('>II', hdr, 0x0C, 0x14, 0)
    struct.pack_into('>HHII', hdr, 0x14, h, w, 6, 0x40)
    struct.pack_into('>IIIIfBBBB', hdr, 0x20, 0, 0, 1, 1, 0.0, 0, 0, 0, 0)
    return bytes(hdr) + enc


def lz77_compress(src):
    """Compresor LZ77 0x10 (greedy con cadenas hash), compatible con lz77_decompress."""
    n = len(src)
    out = bytearray(b'LZ77' + bytes((0x10, n & 0xFF, (n >> 8) & 0xFF, (n >> 16) & 0xFF)))
    heads = {}
    i = 0
    while i < n:
        flag_pos = len(out); out.append(0); flags = 0
        for bit in range(8):
            if i >= n: break
            best_len = 0; best_disp = 0
            if i + 3 <= n:
                key = src[i:i+3]
                cands = heads.get(key, [])
                for j in reversed(cands[-32:]):
                    disp = i - j
                    if disp > 0x1000: break
                    if disp < 1: continue
                    l = 0
                    while l < 18 and i + l < n and src[j + l] == src[i + l]: l += 1
                    if l > best_len: best_len, best_disp = l, disp
                    if l == 18: break
            if best_len >= 3:
                flags |= 0x80 >> bit
                d = best_disp - 1
                out += bytes((((best_len - 3) << 4) | (d >> 8), d & 0xFF))
                for k in range(best_len):
                    if i + k + 3 <= n: heads.setdefault(src[i+k:i+k+3], []).append(i + k)
                i += best_len
            else:
                if i + 3 <= n: heads.setdefault(src[i:i+3], []).append(i)
                out.append(src[i]); i += 1
        out[flag_pos] = flags
    while len(out) % 4: out.append(0)
    return bytes(out)
