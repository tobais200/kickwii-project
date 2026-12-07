#!/usr/bin/env python3
# Adds missing rows to wii-client/source/i18n_table.c without regenerating it (the committed table is
# hand-merged; gen.py would drop rows). 1) keys with "SD/USB" copy the row of the old "SD" key, with
# "SD" -> "SD/USB" in every column; 2) new keys come from NEW below (zh-Hant via OpenCC s2twp).
# Then adds their CJK characters to cjk/chars.json so gen_cjk.py rasterises them.
import sys, os, re, json
root = sys.argv[1]                      # .../wii-client
NEW = json.load(open(sys.argv[2], encoding='utf8')) if len(sys.argv) > 2 else {}
tools = os.path.join(root, 'tools/i18n'); sys.path.insert(0, tools)
from keys import keys
tab = os.path.join(root, 'source/i18n_table.c')
src = open(tab, encoding='latin1').read()
def dec(lit):
    b = bytearray(); i = 0; s = lit
    while i < len(s):
        c = s[i]
        if c == '\\':
            n = s[i+1]
            if n in '01234567': b.append(int(s[i+1:i+4], 8)); i += 4; continue
            b.append({'n': 10, '"': 34, '\\': 92, 't': 9}[n]); i += 2; continue
        b.append(ord(c)); i += 1
    return bytes(b)
def lit(s):
    o = ''
    for c in s.encode('utf8'):
        if c == 34: o += '\\"'
        elif c == 92: o += '\\\\'
        elif c == 10: o += '\\n'
        elif 32 <= c < 127: o += chr(c)
        else: o += '\\%03o' % c
    return '"' + o + '"'
head, rest = src.split('const i18n_entry_t i18n_table[] = {\n', 1)
body, tail = rest.split('};\nconst int i18n_table_n', 1)
rows = [l for l in body.split('\n') if l.startswith('{"')]
STR = r'"((?:[^"\\]|\\.)*)"'
def parse(l): return [dec(x).decode('utf8') for x in re.findall(STR, l)]
table = {}
for l in rows: p = parse(l); table[p[0]] = p[1:]
ks = keys(); added = []; missing = []
from opencc import OpenCC; occ = OpenCC('s2twp')
for k in ks:
    if k in table: continue
    if k in NEW:
        en, fr, de, it, nl, pt, ja, zh, ko = NEW[k]
        table[k] = [en, k, fr, de, it, nl, pt, ja, zh, occ.convert(zh), ko]
        added.append(k)
    elif 'SD/USB' in k and k.replace('SD/USB', 'SD') in table:
        old = table[k.replace('SD/USB', 'SD')]
        table[k] = [x.replace('SD/USB', 'SD').replace('SD', 'SD/USB') for x in old]
        added.append(k)
    else: missing.append(k)
# drop the old "SD" favorite rows that no longer have a key in the sources
dropped = [k for k in list(table) if k not in ks and k.replace('SD', 'SD/USB') in ks and 'SD/USB' not in k]
for k in dropped: del table[k]
order = sorted(table, key=lambda x: x.encode('utf8'))
out = head + 'const i18n_entry_t i18n_table[] = {\n' + ''.join('{%s,{%s}},\n' % (lit(k), ','.join(lit(x) for x in table[k])) for k in order) + '};\nconst int i18n_table_n' + re.sub(r'= \d+;', '= %d;' % len(order), tail, count=1)
open(tab, 'w', encoding='latin1').write(out)
cj = os.path.join(tools, 'cjk/chars.json'); C = json.load(open(cj, encoding='utf8'))
idx = {'ja': 7, 'zh': 8, 'zt': 9, 'ko': 10}
for k in added:
    for L, i in idx.items():
        s = set(C['sets'][L]); s.update(c for c in table[k][i] if ord(c) > 255); C['sets'][L] = sorted(s)
json.dump(C, open(cj, 'w', encoding='utf8'), ensure_ascii=False)
print('added', len(added), 'dropped', len(dropped), 'rows', len(order))
for k in added: print(' +', repr(k))
for k in dropped: print(' -', repr(k))
print('still missing (not added):', len(missing))
