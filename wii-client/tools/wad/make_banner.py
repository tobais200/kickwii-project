"""Genera out/00000000.app (opening.bnr: banner + icono + sonido del Menu Wii) de KickWii.
Parte del layout MIT de osc-forwarder (tools/base/00000000.app) y reemplaza las 4 texturas
con el arte propio de make_art.py y el sonido con intro.bns (Wagner, Cabalgata de las
Valquirias, dir. Philip Milman, CC BY 3.0, Wikimedia Commons)."""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from wiitools import *
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = os.path.join(HERE, 'tools', 'base', '00000000.app')
OUT = os.path.join(HERE, 'out', '00000000.app')
TITLE = 'KickWii'

b = open(BASE, 'rb').read()
region = b[0x40:0x640]
outer = u8_unpack(b[0x640:])

import struct
def make_static(files):
    # banner plano: la animacion original (240 frames en loop) movia Picture_01 en X -100..+100
    # y lo escalaba 1.0..1.5. Se dejan todos los keyframes constantes (X=0, escala 1).
    an = bytearray(files['arc/anim/banner.brlan'])
    for o in (0x68, 0x74, 0x80): an[o:o+4] = struct.pack('>f', 0.0)
    for base in (0x98, 0xe0):
        for k in range(5): an[base+12*k:base+12*k+4] = struct.pack('>f', 1.0)
    files['arc/anim/banner.brlan'] = bytes(an)
    ly = bytearray(files['arc/blyt/banner.brlyt'])
    assert ly[0x214:0x220] == b'Picture_01\0\0'
    ly[0x230:0x234] = struct.pack('>f', 0.0)            # X 54 -> 0: centrado
    ly[0x24c:0x254] = struct.pack('>ff', 484.0, 284.0)  # tamano fijo (2x del TPL 242x142)
    files['arc/blyt/banner.brlyt'] = bytes(ly)

def freeze_anim(files, k):
    # icono: misma animacion (X -20..+20, escala 1..1.2, 240 frames loop) -> constante
    an = bytearray(files[k]); assert an[0x44:0x48] == b'RLPA'
    for o in (0x68, 0x74, 0x80): an[o:o+4] = struct.pack('>f', 0.0)
    for base in (0x98, 0xe0):
        for j in range(5): an[base+12*j:base+12*j+4] = struct.pack('>f', 1.0)
    files[k] = bytes(an)

def rebuild(bin_name, replacements):
    files, _ = load_bin(outer[bin_name])
    for path, png in replacements.items():
        files[path] = tpl_replace(files[path], Image.open(os.path.join(HERE, 'art', png)))
    if 'arc/anim/banner.brlan' in files: make_static(files)
    if 'arc/anim/icon.brlan' in files: freeze_anim(files, 'arc/anim/icon.brlan')
    u8 = u8_pack(files)
    assert u8_unpack(u8).keys() == files.keys()
    comp = lz77_compress(u8)
    assert lz77_decompress(comp) == u8, 'LZ77 roundtrip fallo'
    return imd5_wrap(comp), len(u8)

icon_bin, icon_size = rebuild('meta/icon.bin', {
    'arc/timg/IconBack.tpl': 'IconBack.png',
    'arc/timg/WadderMainSmall.tpl': 'WadderMainSmall.png'})
banner_bin, banner_size = rebuild('meta/banner.bin', {
    'arc/timg/BannerBack.tpl': 'BannerBack.png',
    'arc/timg/WadderMain.tpl': 'WadderMain.png'})
bns = open(os.path.join(HERE, 'intro.bns'), 'rb').read()
assert bns[:4] == b'BNS '
sound_bin = imd5_wrap(bns)

new_outer = {'meta': None, 'meta/banner.bin': banner_bin, 'meta/icon.bin': icon_bin, 'meta/sound.bin': sound_bin}
u8 = u8_pack(new_outer)
imet = build_imet(icon_size, banner_size, len(bns), TITLE, region)
app = b'\0' * 0x40 + imet + u8
os.makedirs(os.path.dirname(OUT), exist_ok=True)
open(OUT, 'wb').write(app)
print('OK', OUT, len(app), 'bytes | icon', icon_size, 'banner', banner_size, 'sound', len(bns))
