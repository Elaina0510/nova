#!/usr/bin/env python3
"""Generate src/looks.c: tone-curve records (firmware gamma format, 42 bytes) and colour parameters for the NOVA looks.
Curves are designed on the camera's own Standard curve (decoded from the firmware) so exposure stays where the user expects."""
import math,os,struct
HERE=os.path.dirname(os.path.abspath(__file__))
P=open(os.path.join(HERE,'..','..','decrypted_v12','program.plaintext.bin'),'rb').read(); B=0x20000
WIDTHS=[6,6,7,7,7,7,7,7,7,7,7,7,7,7,8,8,8,8,8,8,9,9,9,9,10,11,12,12]
def decode(rec):
    nib=[]
    for b in rec[:14]: nib+=[b&15,b>>4]
    xs=[0];ys=[0]
    for n,d in zip(nib,rec[14:42]): xs.append(xs[-1]+(1<<n)); ys.append(ys[-1]+32*d)
    return xs,ys
def at(c,x):
    xs,ys=c
    for i in range(len(xs)-1):
        if xs[i]<=x<=xs[i+1]: return ys[i]+(ys[i+1]-ys[i])*(x-xs[i])/(xs[i+1]-xs[i])
    return ys[-1]
def rom(a): return decode(P[a-B:a-B+42])
STD=rom(0x59963c); std=lambda x: at(STD,min(1,max(0,x))*16384)/16384
def encode(f):
    xs=[0]
    for n in WIDTHS: xs.append(xs[-1]+(1<<n))
    nib=bytearray(14)
    for i,n in enumerate(WIDTHS): nib[i//2]|=n<<(4*(i%2))
    d=bytearray(); acc=0
    for i in range(28):
        t=round(max(0.0,min(1.0,f(min(1.0,xs[i+1]/16384))))*512); st=max(0,min(255,t-acc)); d.append(st); acc+=st
    return bytes(nib)+bytes(d)
def vlog(r): return 5.6*r+0.125 if r<0.01 else 0.241514*math.log10(r+0.00873)+0.598206
def hlg(e):
    a,b,c=0.17883277,0.28466892,0.55991073
    return math.sqrt(3*e) if e<=1/12 else a*math.log(12*e-b)+c
def shape(contrast=1.0,pivot=0.45,toe=0.0,shoulder=0.0,lift=0.0,white=1.0,gamma=1.0):
    """f(x): the camera's Standard curve followed by an output-referred grade that keeps black and white anchored.
    contrast: >1 steeper around the pivot; toe: >0 opens shadows, <0 deepens them; shoulder: 0..1 softer highlight roll-off;
    lift / white: output black and white levels (matte looks); gamma: overall brightness (<1 brighter)."""
    def f(x):
        y=max(0.0,min(1.0,std(x)))**gamma
        if contrast!=1: y=pivot*(y/pivot)**contrast if y<pivot else 1-(1-pivot)*((1-y)/(1-pivot))**contrast
        k0=0.30
        if toe and y<k0: y=k0*(y/k0)**(2.0**(-toe))
        k1=0.62
        if shoulder and y>k1: t=(y-k1)/(1-k1); y=k1+(1-k1)*(t-shoulder*0.45*t*(1-t)*(1-t)*4*0.5)
        return max(0,min(1,lift+(white-lift)*y))
    return f
import looks_lib as LL
STD_FAM=P[0x59a254-B:0x59a254-B+0x13e]
LOOK_GROUPS=['Cinema','Lumix-style','Film colour','Film B&W','Creative']
def _mine(name,desc,fn,sat,group):
    return dict(name=name,desc=desc,group=group,_fn=fn,sat=sat,sector_sat=[1.0]*16,sector_hue=[0.0]*16,sector_lum=[0.0]*16,mono=(sat==0))
# V-Log L (tmp/dayVLOG/out/records.json, vlogl_TRUE_lift): literal record, stored byte-exact (not re-fitted). NOVA loads
# the companion Live LUT itself (feat.c vlog_companion: built-in tables VLOGL_VGO / VLOGL_LIFT, flags 0x07 absolute).
import json as _json
VLOG_REC=bytes(_json.load(open(os.path.join(HERE,'..','..','tmp','dayVLOG','out','records.json')))['vlogl_TRUE_lift']['rec'])
assert len(VLOG_REC)==42
def _lit(name,desc,rec,group):
    d=_mine(name,desc,None,100,group); del d['_fn']; d['_rec']=rec; return d
MINE=[_lit('V-Log L','V-Log L curve + V-Gamut LUT. Expose at -1 2/3 EV',VLOG_REC,'Cinema'),
      _lit('V-Log L (709 colour)','V-Log L + lift LUT, 709 colour. -1 2/3 EV',VLOG_REC,'Cinema'),
      _mine('Linear','Sensor-linear output, no tone curve',lambda x: x,100,'Creative'),
      _mine('Night','Brighter shadows for dark scenes',shape(contrast=0.94,toe=0.9,gamma=0.88),95,'Creative')]
LMONOD_REC=bytes([102,119,119,119,119,119,119,136,136,136,153,153,186,204,14,16,26,19,15,15,15,19,17,16,17,17,15,17,33,28,24,18,15,12,19,15,11,7,13,18,33,31])
# ^ Panasonic G9 L.Monochrome D, row 0x29 slot A re-encoded for the GX80 (tmp/g9/port/lmonod_g9.inc, map/g9-reference.md 2.5)
SHELF_GROUP={'COLOUR':'Film colour','SLIDE':'Film colour','B&W':'Film B&W','CINE':'Cinema','CREATIVE':'Creative','LUMIX':'Lumix-style'}
STD_REC=P[0x59963c-B:0x59963c-B+42]
def all_looks():
    """build-2 look list: the shelf films (looks_lib.SHELF order; base = Standard record + pack LUT), then the Lumix
    styles (tone-record looks, unchanged). Each item: dict(name, desc, rec, fam (144 bytes or None), has_fam,
    family_src, group, mono, lut, grain, var, lutname, shelf, key, source)."""
    import mkluts
    plan=mkluts.pack_plan(); by_src={s:i for i,(n,g,s) in enumerate(plan)}; by_name={n:i for i,(n,g,s) in enumerate(plan)}
    out=[]
    for name,shelf,key,src,var,grain in LL.SHELF:
        lut=by_name[src[5:]] if src.startswith('pack:') else by_src[src]
        vi=[by_src[v] for v in var][:4]
        mono=1 if shelf=='B&W' else 0
        rec=LMONOD_REC if name=='L.Monochrome D' else STD_REC
        out.append(dict(name=name,desc=LL.SHELF_DESC.get(name,''),rec=rec,fam=None,has_fam=0,family_src=0,group=LOOK_GROUPS.index(SHELF_GROUP[shelf]),
                        mono=mono,lut=lut,grain=grain,var=vi,lutname=plan[lut][0],shelf=shelf,key=key,source=src))
    lib={lk['name']:lk for lk in LL.LIB}
    for lk in [lib[n] for n in LL.LUMIX_STYLES]+MINE[:2]:
        rec=lk['_rec'] if '_rec' in lk else (encode(lk['_fn']) if '_fn' in lk else bytes(LL.tone_record(lk)))
        fsrc=lk.get('family_src',None)
        if fsrc is None:
            fam=bytes(LL.family_patch(lk,STD_FAM)); assert len(fam)==0x13e
            assert fam[:0x10]==STD_FAM[:0x10] and fam[0x20:0x40]==STD_FAM[0x20:0x40] and fam[0xc0:]==STD_FAM[0xc0:], lk['name']
            famb=fam[0x10:0x20]+fam[0x40:0xc0]; has=1; fsrc=-1
        else: famb=None; has=0
        out.append(dict(name=lk['name'][:20],desc=lk.get('desc','')[:70],rec=rec,fam=famb,has_fam=has,family_src=int(fsrc),
                        group=LOOK_GROUPS.index('Lumix-style') if lk['name'] in LL.LUMIX_STYLES else LOOK_GROUPS.index(lk['group']),
                        mono=1 if lk.get('mono') else 0,lut=-1,grain=0,var=[],lutname='',shelf='LUMIX',key=None,source=lk.get('source','')))
        if out[-1]['mono']:   # B&W from the luma-only pack LUT, like L.Monochrome D: zero chroma gains leave a blue cast on the camera
            out[-1].update(lut=by_name['Mono (luma only)'],lutname='Mono (luma only)')
    for d in out:
        d['desc']=d['desc'].replace('"',"'")
        assert len(d['name'])<=20 and len(d['desc'])<=70 and len(d['rec'])==42, d['name']
    names=[d['name'] for d in out]; assert len(set(names))==len(names)
    return out
H=r"""#pragma once
/* generated by gen/mklooks.py (build 2). Films: rec = rec_standard (L.Monochrome D: Panasonic's G9 record), no family
 * patch (family_src 0 = Standard), `lut` = record index in a:\NOVALUTS.BIN (flags 0x07, absolute), `lutname` = that
 * record's 20-byte name, NUL-trimmed. Lumix styles: lut = -1 (tone record + colour family, as before). */
typedef struct {
    const char *name, *desc;
    unsigned char rec[42];               /* tone record installed on every style row (rec_standard for LUT films; G9 record for L.Monochrome D) */
    const unsigned char *fam;            /* 144-byte colour-family data (as today's fam[]), or 0 when has_fam == 0  (shared static arrays: saves memory) */
    unsigned char has_fam; signed char family_src; unsigned char group, mono;
    short lut;                           /* pack record index in NOVALUTS.BIN of the film's LUT, -1 = tone-record look (Lumix styles) */
    unsigned char grain;                 /* default stills grain 0 off, 1 low, 2 standard, 3 high (Tri-X high, Portra low, slide films off, ...) */
    unsigned char nvar;                  /* number of variants (0..4) */
    short var[4];                        /* variant LUT pack indices */
    const char *lutname;                 /* pack record name (exactly the 20-byte name field, NUL-trimmed) of `lut`, for a run-time check */
} look;
extern const look looks[]; extern const int n_looks; extern const unsigned char rec_standard[42]; extern const char *const look_groups[];
#define N_LOOK_GROUPS %d
#define LOOKS_PACK_RECORDS %d            /* records in the NOVALUTS.BIN these indices refer to */
"""
def cs(s): return '"%s"'%s.replace('\\','\\\\').replace('"','\\"')
if __name__=='__main__':
    import mkluts
    L=all_looks(); plan=mkluts.pack_plan()
    try:
        pk=[n for n,g,t in mkluts.read_pack()]
    except FileNotFoundError: raise SystemExit('run gen/mkluts.py first')
    assert pk==[p[0] for p in plan], 'out/NOVALUTS.BIN is stale: run gen/mkluts.py first'
    fams=[]; out=['/* generated by gen/mklooks.py (build 2) */','#include "looks.h"']
    for d in L:
        if d['fam'] is not None and d['fam'] not in fams: fams.append(d['fam'])
    for i,f in enumerate(fams): out.append('static const unsigned char fam_%d[144]={%s};'%(i,','.join(map(str,f))))
    out.append('const look looks[]={')
    for d in L:
        var=(d['var']+[-1]*4)[:4]
        out.append(' {%s,%s,{%s},%s,%d,%d,%d,%d,%d,%d,%d,{%s},%s},'%(cs(d['name']),cs(d['desc']),','.join(map(str,d['rec'])),
                   'fam_%d'%fams.index(d['fam']) if d['fam'] is not None else '0',d['has_fam'],d['family_src'],d['group'],d['mono'],
                   d['lut'],d['grain'],len(d['var']),','.join(map(str,var)),cs(d['lutname'])))
    out.append('};'); out.append('const int n_looks=%d;'%len(L))
    out.append('const unsigned char rec_standard[42]={%s};'%','.join(str(b) for b in STD_REC))
    out.append('const char *const look_groups[]={%s};'%','.join('"%s"'%g for g in LOOK_GROUPS))
    open(os.path.join(HERE,'..','src','looks.c'),'w').write('\n'.join(out)+'\n')
    open(os.path.join(HERE,'..','src','looks.h'),'w').write(H%(len(LOOK_GROUPS),len(plan)))
    import collections
    print(len(L),'looks;',dict(collections.Counter(d['shelf'] for d in L)),'; LUT films',sum(d['lut']>=0 for d in L),'; shared fam arrays',len(fams))
