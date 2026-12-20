#!/usr/bin/env python3
"""extract_addrs.py -- mechanically list every firmware address (and every value tied to firmware bytes) in a NOVA tree.

Usage: extract_addrs.py MOD_DIR [-o out.tsv]
  Scans MOD_DIR/src/*.{c,h,S,inc}, ../loader/sdk/gx80.h (the SDK header NOVA includes) and MOD_DIR/emu.py (+ test/*.py).
  Comments are skipped (C /* */ and //, asm @, python #); string literals are skipped.
  Output TSV columns: file line col text value region kind context
  kind:
    addr:<sub>     a firmware address (sub = call | patch | table | ram | settings | fninfo | ref) -> must be relocated
    enc            a value equal to the v1.2 bytes at an address used on the same line / named array (original-byte check,
                   stock instruction word) -> must be re-taken from v1.3 if those bytes changed
    noaddr         looks like it lies in a firmware region but is a constant (colour, mask, size, hash, fixed-point);
                   decided by the explicit NONADDR list below or by context rules (printed with the rule)
  Every literal in a SHIFTING region (program 0x1071b0..0x7dd000 and RAM .data 0x1d78544..0x1dad000) that is classified
  noaddr must be in NONADDR explicitly -- otherwise it is reported as kind 'UNDECIDED' and the build tool refuses.
"""
import os, re, sys, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# values that are not addresses although they fall in an address range (reviewed by hand, 20 Nov 2026)
NONADDR = {
    0x1000000, 0xfffffe, 0x20000, 0x40000, 0x80000, 0x100000, 0x200000, 0x400000, 0x800000, 0x1000193, 0x811c9dc5,
    0xffffff, 0xff00ff, 0xffc400, 0xff0000, 0x10000000, 0x20000000, 0x08000000, 0x0fffffff, 0x4200000,
    0x13880, 0x186a0, 0x1fbd0, 0x27100, 0x30d40,                 # ISO values x100 (gx80_state.h)
    0x550000, 0xab0000,                                          # pstyle fixed-point gains (16.16), not addresses
    0x3153434e, 0x30385847, 0x47444d4e,                          # magics
    0xa000a, 0x404040,                                           # emu.py: night-mode increment value, MMIO register value
    0x7d0000, 0x1320000, 0x1500000,                              # NOVA's own image window (uh_nova / uh_persistent bounds):
                                                                 # NOVA decides where it loads, not the firmware version
}
# per-file constants that are not firmware addresses (emulator scratch memory, region sizes) -- reviewed 21 Nov 2026
NONADDR_AT = {('test/disp/emu_disp.py', 0x214000), ('test/disp/emu_disp.py', 0x143000), ('test/disp/emu_disp.py', 0x384000),
              ('test/disp/emu_disp.py', 0x7dd000), ('test/grain/test_g9g.py', 0x1f0000), ('test/grain/test_g9g.py', 0x1ff000),
              ('test/grain/test_g9g.py', 0x1f0001), ('test/video/emu_video.py', 0x16e360),   # bitrate value 1,500,000
              ('host/sim.c', 0x1fffff),
              ('src/usbcam.c', 0x300000),                       # src_info bit 18|19 mask, not an address
              ('src/unhook.h', 0x150000)}                       # NOVA image span in uh_target(), not an address
SHIFT_RANGES = [(0x1071b0, 0x7dd2dc), (0x1d78544, 0x1dad000)]
FW_RANGES = [(0x20000, 0x7dd2dc), (0x920000, 0x1520000), (0x1c00000, 0x8000000)]   # where a literal may be a fw address

def strip(text, lang):
    """Return text with comments and strings blanked (same length, newlines kept)."""
    out = list(text); i = 0; n = len(text)
    def blank(a, b):
        for k in range(a, b):
            if out[k] != '\n': out[k] = ' '
    while i < n:
        c = text[i]
        if lang == 'py':
            if c == '#': j = text.find('\n', i); j = n if j < 0 else j; blank(i, j); i = j; continue
            if text.startswith(('"""', "'''"), i):
                q = text[i:i + 3]; j = text.find(q, i + 3); j = n if j < 0 else j + 3; blank(i, j); i = j; continue
            if c in '"\'':
                j = i + 1
                while j < n and text[j] != c and text[j] != '\n': j += 2 if text[j] == '\\' else 1
                blank(i, j + 1); i = j + 1; continue
        else:
            if text.startswith('/*', i): j = text.find('*/', i + 2); j = n if j < 0 else j + 2; blank(i, j); i = j; continue
            if text.startswith('//', i) or (lang == 'S' and c == '@'):
                j = text.find('\n', i); j = n if j < 0 else j; blank(i, j); i = j; continue
            if c == '"' or (c == "'" and lang != 'S'):
                j = i + 1
                while j < n and text[j] != c and text[j] != '\n': j += 2 if text[j] == '\\' else 1
                if c == '"' and lang == 'c' and '__asm' in text[max(0, i - 400):i] and False: pass
                blank(i, j + 1); i = j + 1; continue
        i += 1
    return ''.join(out)

def asm_strings(text):
    """C inline asm: string contents are code. Return spans (start, end) of string literals that look like asm lines."""
    spans = []
    for m in re.finditer(r'"((?:[^"\\\n]|\\.)*)"', text):
        s = m.group(1)
        if re.search(r'^\s*(bl|b|ldr|str|push|pop|movs?|movw|movt|\.word|blx|cmp|subs|adds)\b|^\s*\w+:\s*$|\\n', s): spans.append((m.start(1), m.end(1)))
    return spans

HEX = re.compile(r'(?<![\w.])0[xX]([0-9a-fA-F]{5,8})([uUlL]*)\b')
CALL = re.compile(r'\bFW\s*\(|p_call\s*\(|p_ui_call\s*\(|\b(FN|FW)_\w+|\(\*\s*const|_t\)\s*0x|\)\)\s*\(?0x|\|\s*1\b|0x[0-9a-f]+u?\s*\|\s*1|\bcase\s+0x|\.word|IRQ_|call\(', re.I)
PATCH = re.compile(r'p_code_patch|_SITE|SITE\b|HOOK|_AT\b|\bT_[A-Z]|\bC_[A-Z0-9]+\b|ORIG|tramp|enc_bw|enc_movw|bl_enc|patch', re.I)
COLOR = re.compile(r'can_ramp|mixc|colou?r|rgb|C_ACCENT|ui_gray|R_AMBER|ALPHA|opacity|hsh|hash|fnv', re.I)

def region(v):
    a = v & ~1
    if 0x7dd2dc <= a < 0x920000 or 0x3cac8 <= a < 0x40000: return 'nova_own'
    if 0x40000 <= a < 0x56000: return 'settings_ram'
    if 0x20000 <= a < 0x437000: return 'program_code'
    if 0x437000 <= a < 0x920000: return 'program_data'
    if 0x920000 <= a < 0xd20000: return 'postboot1'
    if 0xd20000 <= a < 0x1360000: return 'postboot2'
    if 0x1360000 <= a < 0x1520000: return 'postboot5'
    if 0x1c00000 <= a < 0x8000000: return 'ram'
    if 0x10000000 <= a < 0x18000000: return 'ram_uncached'
    if a >= 0x40000000: return 'mmio'
    return None

def shifting(v): return any(lo <= (v & ~1) < hi for lo, hi in SHIFT_RANGES)

def scan_file(path, rel, R=None):
    text = open(path, encoding='utf-8', errors='replace').read()
    lang = 'py' if path.endswith('.py') else 'S' if path.endswith('.S') else 'c'
    code = strip(text, lang)
    if lang == 'c':                                  # inline asm strings count as code
        code = list(code)
        for a, b in asm_strings(text):
            seg = text[a:b]; seg = re.sub(r'@[^\\]*', lambda m: ' ' * len(m.group()), seg)
            code[a:b] = list(seg)
        code = ''.join(code)
    lines = text.split('\n'); starts = [0]
    for l in lines: starts.append(starts[-1] + len(l) + 1)
    import bisect
    rows = []
    for m in HEX.finditer(code):
        v = int(m.group(1), 16); reg = region(v)
        if reg is None: continue
        ln = bisect.bisect_right(starts, m.start()) - 1; col = m.start() - starts[ln]
        ctx = code[starts[ln]:starts[ln + 1] - 1].strip() if ln + 1 < len(starts) else ''
        pre = code[:m.start()].rstrip()[-1:]; post = code[m.end():].lstrip()[:1]
        slice_idx = lang == 'py' and pre in ('[', ':') and post in (':', ']')
        rows.append(dict(file=rel, line=ln + 1, col=col, start=m.start(), end=m.end(), text=m.group(0), value=v, region=reg, ctx=ctx, slice=slice_idx))
    return rows, text

def classify(rows):
    for r in rows:
        v, reg, ctx, f = r['value'], r['region'], r['ctx'], r['file']
        if reg in ('nova_own', 'mmio'): r['kind'] = 'noaddr'; r['why'] = reg; continue
        if r.get('slice'): r['kind'] = 'noaddr'; r['why'] = 'NONADDR list'; continue          # python slice bound (a length / file offset)
        f = r['file'].replace('\\', '/')          # NONADDR_AT uses forward slashes; os.path.relpath gives '\' on Windows
        if (v & ~1) in NONADDR or v in NONADDR or (f, v) in NONADDR_AT: r['kind'] = 'noaddr'; r['why'] = 'NONADDR list'; continue
        if f.endswith('can.c') and re.fullmatch(r'0x[0-9A-F]{6}', r['text']): r['kind'] = 'noaddr'; r['why'] = 'can.c colour table'; continue
        if f.endswith('theme2_layout.inc'):
            first = re.search(r'0x([0-9a-fA-F]+)', ctx)
            if first and int(first.group(1), 16) == v: r['kind'] = 'addr:patch'
            else: r['kind'] = 'enc'; r['why'] = 'stock/new instruction word'
            continue
        if reg == 'ram_uncached':
            r['kind'] = 'noaddr' if not re.search(r'p_peek|p_poke', ctx) else 'addr:ram'; r['why'] = 'uncached-range constant'; continue
        if COLOR.search(ctx) and not shifting(v) and not re.search(r'p_peek|p_poke|p_call|SITE|FW_|FN_', ctx):
            r['kind'] = 'noaddr'; r['why'] = 'colour/hash context (unshifted region: harmless)'; continue
        if f.endswith('natmenu_table.inc'): r['kind'] = 'addr:fninfo' if reg.startswith(('program', 'postboot')) else 'addr:table'; continue
        if reg in ('settings_ram',): r['kind'] = 'addr:settings'; continue
        if reg == 'ram': r['kind'] = 'addr:ram'; continue
        if PATCH.search(ctx): r['kind'] = 'addr:patch'
        elif CALL.search(ctx) or (v & 1): r['kind'] = 'addr:call'
        elif re.search(r'p_peek|p_poke|cp_words|get16|TAB|LUT|REF', ctx, re.I) or reg == 'program_data': r['kind'] = 'addr:table'
        else: r['kind'] = 'addr:ref'
    return rows

def find_encodings(rows, text_by_file, R):
    """Values tied to firmware bytes: (1) other literals on the same line/initialiser as an address, (2) u8/u16/u32 arrays in
    the same file whose content equals the v1.2 bytes at a patch/ref address of that file.  Needs fwreloc.Reloc (R)."""
    enc = []
    byfile = {}
    for r in rows: byfile.setdefault(r['file'], []).append(r)
    for f, rs in byfile.items():
        text = text_by_file[f]
        addrs = [r for r in rs if r['kind'].startswith('addr:') and r['region'] in ('program_code', 'program_data', 'postboot1', 'postboot2', 'postboot5')]
        if not addrs: continue
        lang = 'S' if f.endswith('.S') else 'py' if f.endswith('.py') else 'c'
        code = strip(text, lang)
        # (2) byte arrays  {0x.., 0x.., ...}  and single small literals on the same line
        for m in re.finditer(r'\{([^{}]*)\}', code):
            body = m.group(1)
            toks = [t.strip() for t in body.split(',') if t.strip()]
            if not toks or not all(re.fullmatch(r'(0[xX][0-9a-fA-F]+|\d+)[uU]?', t) for t in toks): continue
            vals = [int(t.rstrip('uU'), 0) for t in toks]
            if not (1 <= len(vals) <= 64) or not all(0 <= x <= 0xff for x in vals) and not all(0 <= x <= 0xffffffff for x in vals): continue
            line = text.count('\n', 0, m.start()) + 1
            # candidate addresses: same line first, then any patch/ref address in the file named like the array
            cands = [a for a in addrs if a['line'] == line] or addrs
            if all(x <= 0xff for x in vals):
                blob = bytes(vals)
                same_line = any(a['line'] == line for a in cands)
                for a in cands:
                    b12 = R.bytes12(a['value'], len(blob))
                    if b12 == blob and len(blob) >= (2 if same_line else 4):
                        enc.append(dict(file=f, line=line, col=m.start(1) - code.rfind('\n', 0, m.start(1)) - 1, start=m.start(1), end=m.end(1),
                                        text=' '.join(body.split()), value=blob.hex(), site=a['value'], width='bytes', kind='enc'))
                        break
        # (1) 32-bit / 16-bit words on the same line as an address or a #define'd address name (nm_sig, p_peek32(SITE) != 0x...)
        macros = {}
        for a in addrs:
            mm = re.match(r'\s*#define\s+(\w+)\s', a['ctx'])
            if mm: macros[mm.group(1)] = a
        clines = code.split('\n')
        for m in re.finditer(r'(?<![\w.])0[xX]([0-9a-fA-F]{4,8})[uU]?\b', code):
            v = int(m.group(1), 16); line = text.count('\n', 0, m.start()) + 1
            lineaddrs = [a for a in addrs if a['line'] == line]
            for name, a in macros.items():
                if a['line'] != line and re.search(r'\b' + name + r'\b', clines[line - 1]): lineaddrs.append(dict(a, line=line, start=-1))
            for a in lineaddrs:
                if a['start'] == m.start(): continue
                for wdt in (4, 2):
                    b12 = R.bytes12(a['value'], wdt)
                    if b12 and int.from_bytes(b12, 'little') == v and v > 0xff:
                        enc.append(dict(file=f, line=line, col=m.start() - code.rfind('\n', 0, m.start()) - 1, start=m.start(), end=m.end(),
                                        text=m.group(0), value=v, site=a['value'], width=wdt, kind='enc'))
                        break
    # de-duplicate (same file+start)
    seen = set(); out = []
    for e in enc:
        k = (e['file'], e['start'])
        if k not in seen: seen.add(k); out.append(e)
    return out

def collect(mod):
    mod = os.path.abspath(mod)
    files = []
    for d, rel in ((os.path.join(mod, 'src'), 'src/'),):
        for fn in sorted(os.listdir(d)):
            if fn.endswith(('.c', '.h', '.S', '.inc')): files.append((os.path.join(d, fn), rel + fn))
    sdk = os.path.join(mod, 'sdk', 'gx80.h')   # repo layout: developer/sdk/gx80.h
    if not os.path.exists(sdk): sdk = os.path.join(mod, '..', 'loader', 'sdk', 'gx80.h')
    if os.path.exists(os.path.join(mod, 'sdk_gx80.h')): sdk = os.path.join(mod, 'sdk_gx80.h')
    files.append((sdk, 'sdk/gx80.h'))
    extra = ['emu.py']
    for sub in ('test', 'host', 'tools'):
        for d, _, fs in sorted(os.walk(os.path.join(mod, sub))):
            if '__pycache__' in d or 'port13' in d: continue   # the port tools themselves are not NOVA sources
            for x in sorted(fs):
                if x.endswith(('.py', '.c', '.h', '.inc')): extra.append(os.path.relpath(os.path.join(d, x), mod))
    for fn in extra:
        p = os.path.join(mod, fn)
        if os.path.exists(p): files.append((p, fn))
    # version-independent by design (they hold the addresses of BOTH firmware versions): never extracted / rewritten
    SKIP = ('src/fwid.h', 'src/fwdisp.c', 'fwdisp.ld', 'src/unhook_tab.inc', 'tools/mksites.py')
    files = [(p, rel) for p, rel in files
             if rel.replace('\\', '/') not in SKIP and not rel.replace('\\', '/').startswith('test/fw/')]
    rows = []; texts = {}
    for p, rel in files:
        rs, t = scan_file(p, rel); rows += rs; texts[rel] = t
    return classify(rows), texts, files

def main():
    if len(sys.argv) < 2: print(__doc__); return
    mod = sys.argv[1]; out = sys.argv[sys.argv.index('-o') + 1] if '-o' in sys.argv else None
    rows, texts, files = collect(mod)
    from fwreloc import Reloc
    R = Reloc()
    enc = find_encodings([r for r in rows if not r['file'].endswith('.py')], texts, R)
    encpos = {(e['file'], e['start']) for e in enc}
    for r in rows:
        if (r['file'], r['start']) in encpos and r['kind'] != 'addr:patch': r['kind'] = 'enc'
        if r['kind'] == 'noaddr' and shifting(r['value']) and r.get('why') not in ('NONADDR list', 'nova_own', 'mmio', 'can.c colour table'):
            r['kind'] = 'UNDECIDED'
    lines = ['file\tline\tcol\ttext\tvalue\tregion\tkind\tsite\tcontext']
    for r in rows:
        if (r['file'], r['start']) in encpos: continue
        lines.append(f"{r['file']}\t{r['line']}\t{r['col']}\t{r['text']}\t{r['value']:#x}\t{r['region']}\t{r['kind']}\t\t{r['ctx'][:160]}")
    for e in enc:
        v = e['value'] if isinstance(e['value'], str) else f"{e['value']:#x}"
        lines.append(f"{e['file']}\t{e['line']}\t{e['col']}\t{e['text']}\t{v}\tenc\tenc:{e['width']}\t{e['site']:#x}\t")
    s = '\n'.join(lines) + '\n'
    if out: open(out, 'w').write(s)
    else: sys.stdout.write(s)
    import collections
    c = collections.Counter(r['kind'] for r in rows if (r['file'], r['start']) not in encpos)
    ua = set(r['value'] & ~1 for r in rows if r['kind'].startswith('addr:'))
    print(f'# {len(files)} files, {len(rows)} literals in fw ranges; unique addresses {len(ua)}; encodings {len(enc)}; kinds {dict(c)}', file=sys.stderr)

if __name__ == '__main__':
    main()
