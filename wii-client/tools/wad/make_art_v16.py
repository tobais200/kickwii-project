"""KickWii v1.6: arte del canal WAD (banner del Menu Wii + icono) a partir del logo actual del repo (logo.jpg:
"KickWii" verde lima con los dos Wiimotes). Genera art/BannerBack.png, art/WadderMain.png, art/IconBack.png,
art/WadderMainSmall.png (todos OPACOS sobre negro: el fondo del banner es negro, asi la textura queda en RGB555 sin
perder color por el alfa de 3 bits del formato RGB5A3). Despues: python3 make_banner.py -> out/00000000.app"""
import os, sys
import numpy as np
from PIL import Image
H = os.path.dirname(os.path.abspath(__file__)); A = os.path.join(H, 'art'); os.makedirs(A, exist_ok=True)
LOGO = sys.argv[1] if len(sys.argv) > 1 else os.path.join(H, '../kickwii-project/logo.jpg')
src = Image.open(LOGO).convert('RGB')
a = np.asarray(src).astype(int)
ys, xs = np.where(a.max(axis=2) > 40)
wm = src.crop((xs.min() - 6, ys.min() - 6, xs.max() + 7, ys.max() + 7))
# el logo es JPEG: el "negro" del fondo trae ruido; se aplasta el casi-negro a negro puro
arr = np.asarray(wm).astype(np.float32); lum = arr.max(axis=2, keepdims=True)
arr = np.where(lum < 24, 0, arr); wm = Image.fromarray(arr.astype(np.uint8))
def canvas(w, h, fill, dy=0):
    im = Image.new('RGB', (w, h), (0, 0, 0))
    ww = int(w * fill); wh = int(ww * wm.height / wm.width)
    if wh > h * 0.92: wh = int(h * 0.92); ww = int(wh * wm.width / wm.height)
    lg = wm.resize((ww, wh), Image.LANCZOS)
    im.paste(lg, ((w - ww) // 2, (h - wh) // 2 + dy)); return im
Image.new('RGB', (832, 456), (0, 0, 0)).save(os.path.join(A, 'BannerBack.png'))
canvas(242, 142, 0.92).save(os.path.join(A, 'WadderMain.png'))
Image.new('RGB', (170, 96), (0, 0, 0)).save(os.path.join(A, 'IconBack.png'))
canvas(98, 58, 0.94).save(os.path.join(A, 'WadderMainSmall.png'))
# previews
pb = Image.new('RGB', (832, 456)); L = canvas(484, 284, 0.92); pb.paste(L, ((832 - 484) // 2, (456 - 284) // 2)); pb.save(os.path.join(H, 'banner-preview.png'))
print('OK', wm.size)
