import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from wiitools import *
from PIL import Image
def dec(d):
    i = tpl_info(d)[0]; w, h = i['w'], i['h']; im = Image.new('RGBA', (w, h)); px = im.load(); p = i['off']
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    v, = struct.unpack('>H', d[p:p + 2]); p += 2
                    c = (((v >> 10) & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, (v & 31) * 255 // 31, 255) if v & 0x8000 else \
                        (((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 // 7)
                    if x < w and y < h: px[x, y] = c
    return im
b = open(sys.argv[1], 'rb').read(); o = u8_unpack(b[0x640:])
f, _ = load_bin(o['meta/banner.bin']); bg = dec(f['arc/timg/BannerBack.tpl']); lg = dec(f['arc/timg/WadderMain.tpl'])
print('fmt', tpl_info(f['arc/timg/WadderMain.tpl'])[0])
lg = lg.resize((lg.width * 2, lg.height * 2), Image.LANCZOS); bg.alpha_composite(lg, ((bg.width - lg.width) // 2, (bg.height - lg.height) // 2)); bg.save(sys.argv[2] + '-banner.png')
f, _ = load_bin(o['meta/icon.bin']); bg = dec(f['arc/timg/IconBack.tpl']); lg = dec(f['arc/timg/WadderMainSmall.tpl'])
lg = lg.resize((156, 92), Image.LANCZOS); bg.alpha_composite(lg, (7, 2)); bg.resize((bg.width*3,bg.height*3)).save(sys.argv[2] + '-icon.png')
