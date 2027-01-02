"""Check the shipped Lot 5 USSE permutations against the original four GXP files.

Run with NumPy and GXPTOOL set to gxptool. This interpreter only models the
shared secondary, cutout and VDUAL idioms of these binaries, not SGX timing.
"""
import hashlib
import os
from pathlib import Path
import re
import subprocess

import numpy as np

np.seterr(all="ignore")
SHADERS = Path(__file__).resolve().parents[1] / "vita/shaders"


def decode(path):
    text = subprocess.check_output([os.environ.get("GXPTOOL", "gxptool"), "disasm", path],
                                   encoding="utf-8")
    header, body = re.sub(r"[ \t]*;[^\n]*", "", text).split("\n.primary\n")
    return header, [x.strip() for x in body.splitlines() if x.strip()]


def variants(base, fast, cut, instructions):
    ids = list(range(1, len(instructions) + 1))
    k = 7 * cut
    if not fast:
        ids.insert(k + 27, ids.pop(k + 19))
        yield base + "_t1", ids, 1
        return
    yield base + "_t2", ids, 2
    yield base.replace("fast_f", "fast_tex0_f"), [i for i in ids if i-k not in (9,10,11)], 2


H=np.float16
F=np.float32
def vectors(seed,n,zero=False):
    rng=np.random.default_rng(seed)
    def data(t,lo=0,hi=1):
        a=rng.uniform(lo,hi,n).astype(t)
        bits=np.uint16 if t==H else np.uint32
        special=([0,32768,1,32769,1023,1024,0x7bff,0xfbff,0x7c00,0xfc00,0x7d05,0xfe15,0x1c18,0x1c19,0x1c1a,0x3bff,0x3c00,0x3c01]
                 if t==H else [0,0x80000000,1,0x80000001,0x007fffff,0x00800000,0x7f7fffff,0xff7fffff,0x7f800000,0xff800000,0x7f800005,0xffc00042])
        a[n//2::3]=rng.choice(np.array(special,dtype=bits),size=len(a[n//2::3])).view(t)
        a[n//2+1::3]=rng.integers(0,2**(16 if t==H else 32),len(a[n//2+1::3]),dtype=bits).view(t)
        return a
    d={k:[data(t,lo,hi) for _ in range(4)] for k,t,lo,hi in
       [('lit',H,0,2),('tex',H,0,1),('normal',H,-1,1),('view',F,-500,500),
        ('fog',F,0,1),('color',H,0,1),('pos0',F,-500,500),('pos1',F,-500,500),
        ('dir0',H,-1,1),('dir1',H,-1,1),('diff0',H,0,2),('diff1',H,0,2),
        ('int0',F,0,1),('int1',F,0,1),('junk',H,-2,2)]}
    d['bw']=[rng.choice(np.array([0,.5,1],H),n) for _ in range(2)]+[data(H,-.2,1.2),data(H)]
    if zero:
        for i in (0,1): d['bw'][i].fill(0)
    d['tex'][3][1:6]=np.array([0x1c18,0x1c19,0x1c1a,0,0x8000],np.uint16).view(H)
    for k,v in dict(lit=[1,1,1,.25],tex=[1,1,1,1],fog=[0,1,0,0],bw=[0,0,1,0],color=[0]*4,junk=[0]*4).items():
        for a,b in zip(d[k],v): a[0]=b
    return d
def execute(d,fast,cut,p,ids):
    # The unchanged secondary block aliases PA to SA. Only live words are needed.
    # Record each instruction's live result, including bit copies and pack conversions.
    n=len(d['lit'][0])
    c=lambda v,t=H: np.full(n,v,t)
    reg={'pa0':d['lit'][:],'pa2':d['tex'][:],'pa4':d['normal'][:],'pa6':d['view'][:],
         'r0':d['junk'][:],'r2':d['junk'][:],'c0':[c(0)]*4,'c15':[c(1)]*4}
    log={}
    def rec(k,*a): log[k]=tuple(a)
    def sa(num,*a): reg['sa'+str(num)]=list(a)+[c(0)]*(4-len(a))
    base=0 if fast else 24
    lit=base+8+4*cut
    sa(base+4,*d['color'])
    if fast: sa(6,*d['bw'])
    sa(lit,c(1.9921875),np.array([0x358637bd],np.uint32).view(F).repeat(n))
    if fast: sa(lit+2,c(1/3))
    tmp=np.fmin(c(1),d['bw'][2]); rec('S1',tmp)
    alpha=np.fmax(c(0),tmp); rec('S2',alpha); sa(lit+2,alpha) if not fast else sa(lit+4,alpha)
    for j in (0,1):
        q=d['fog'][j].astype(H);rec('S'+str(3+j),q);sa((2-2*j) if fast else (30-4*j),q)
    # Secondary PACK only writes the low half. SA2.w is the high half of uFog.w.
    if fast: reg['sa2'][3]=d['fog'][3].view(np.uint16)[1::2].view(H)
    if not fast:
        for j in (0,1):
            sa(j*4,*d['pos'+str(j)]);sa(8+2*j,*d['dir'+str(j)]);sa(12+2*j,*d['diff'+str(j)])
        for k,r,i in ((5,2,24),(7,0,18)):
            a,b=d['int0'][r],d['int1'][r]
            rec('S'+str(k),a);rec('S'+str(k+1),b);sa(i,a,b)
        for k,r,i in ((9,0,18),(11,1,16)):
            x=[d['int0'][r],d['int1'][r]]
            if k==11: rec('S10',*x)
            x=[z.astype(H) for z in x];sa(i,*x);rec('S'+str(k),*x)
    killed=np.zeros(n,bool)
    if cut:
        # Fixed test / materialized 0 or 1 / test / kill idiom, equal bytes checked separately.
        a=d['tex'][3]
        test=(a-H(.004))<=0
        rec(1);rec(2,test);rec(3,c(1,np.uint32))
        word=test.astype(np.uint32);rec(4,word);rec(5,word==0)
        killed=word!=0;rec(6,killed);rec(7)
        if fast: reg['r0'][:2]=[word.view(H)[i::2] for i in (0,1)]
    def read(s):
        name,sw=s.split('.')
        return [c(int(x),F) if x.isdigit() else reg[name]['xyzw'.index(x)] for x in sw]
    def store(name,mask,vals):
        if name not in reg: reg[name]=[c(0)]*4
        for ch,z in zip(mask,vals): reg[name]['xyzw'.index(ch)]=z
    for idx,line in zip(ids,p):
        if idx<=7*cut: continue
        if line.startswith('phas'): rec(idx);continue
        if line.startswith('dual.f32 vadd, vssq'):
            v=[a-b for a,b in zip(reg['i1'][:3],reg['pa6'][:3])]
            x,y,z=reg['i2'][:3]; q=(x*x+y*y)+z*z
            store('i1','xyz',v);store('pa6','x',[q]);rec(idx,*v,q);continue
        op,ops=line.split(' ',1)
        ops=ops.split(' skipinv')[0]
        dest,srcs=ops.split(', ',1)
        name,mask=dest.split('.')
        if op=='pack.f32.f32':
            assert srcs in ('(sa4, sa6).xyzx','(sa0, sa2).xyzx')
            w=reg[srcs[1:4]][:3]
        else:
            args=[read(x) for x in srcs.split(', ')]
            if op=='mad2.f16':
                assert mask in ('x','xz')
                mask='xyzw' if mask=='xz' else 'xy'
            if op in ('dp.f16','dp3.f32'):
                prod=[a.astype(F)*b.astype(F) for a,b in zip(*args)]
                z=sum(prod[1:],prod[0])
                w=[z.astype(H if op=='dp.f16' else F)]*len(mask)
            elif op=='rsq.f32.f32': w=[F(1)/np.sqrt(args[0][0])]
            else:
                w=[]
                for ch in mask:
                    j='xyzw'.index(ch)
                    v=[a[j].astype(F) for a in args]
                    if 's1mod=1' in line: v[0]=-v[0]
                    if 's2mod=1' in line: v[2]=-v[2]
                    if 's1neg' in line: v[1]=-v[1]
                    fun={'min':np.fmin,'max':np.fmax,'add':np.add,'mul':np.multiply,
                         'mad2':lambda a,b,c:a*b+c,'mad3':lambda a,b,c:a*b+c}[op.split('.')[0]]
                    z=fun(*v)
                    w.append(z.astype(H if op.endswith('f16') and name[0]!='i' else F))
        store(name,mask,w);rec(idx,*w)
    return log,killed,reg['pa0']

def diffs(a,b):
    assert a.dtype==b.dtype
    return a.view('u'+str(a.itemsize))!=b.view('u'+str(b.itemsize))

def validate():
    seeds = (13275821, 72715031, 19582009)
    print("NumPy", np.__version__, "seeds", seeds)
    for mode in ("opaque", "cutout"):
        for family in ("fast", "spot2du"):
            base = f"mesh_{mode}_{family}_f"
            fast, cut = family == "fast", mode == "cutout"
            header, original = decode(SHADERS / (base + ".gxp"))
            for name, ids, temp in variants(base, fast, cut, original):
                path = SHADERS / (name + ".gxp")
                h, candidate = decode(path)
                expected = re.sub(r"(\.temp_reg_count1\s+)3\b", r"\g<1>" + str(temp), header)
                if "tex0" in name:
                    # Removing three 64-bit instructions relocates the following table.
                    def moved(match):
                        offset = int.from_bytes(bytes.fromhex(match[1]), "little") - 24
                        return ".header_extra " + offset.to_bytes(4, "little").hex(" ")
                    expected = re.sub(r"(?m)^\.header_extra (.*)$", moved, expected)
                assert h == expected
                assert len(ids) == len(candidate)
                assert original[:7*cut] == candidate[:7*cut]
                killed = 0
                for seed in seeds:
                    n = 40960
                    d = vectors(seed, n)
                    if "tex0" in name:
                        d["bw"][1].fill(0)
                        for j, stride in enumerate((1, 37, 97)):
                            words = (np.arange(n, dtype=np.uint32)*stride + 0x3c00) % 0x3c01
                            d["tex"][j] = words.astype(np.uint16).view(H)
                    ref, kr, a = execute(d, fast, cut, original, range(1,len(original)+1))
                    new, kn, b = execute(d, fast, cut, candidate, ids)
                    assert np.array_equal(kr, kn)
                    assert not cut or kr[1:6].tolist() == [True,True,False,True,True]
                    killed += int(kr.sum())
                    for x, y in zip(a, b):
                        assert not (diffs(x, y) & ~kr).any(), (name, seed)
                    for i, values in new.items():
                        # W in this intermediate vec4 is dead before final alpha.
                        live = 3 if isinstance(i,int) and original[i-1].startswith("mad2.f16 pa0.xz") else len(values)
                        assert len(values) == len(ref[i])
                        for x, y in zip(values[:live], ref[i][:live]):
                            assert not (diffs(x,y) & ~kr).any(), (name, seed, i)
                    if seed == seeds[0]:
                        mutant = [x.replace("pa2.wwww", "pa2.xxxx") if x.startswith("mul.f16 pa0.w")
                                  else x for x in candidate]
                        _, _, m = execute(d, fast, cut, mutant, ids)
                        assert (diffs(m[3], b[3]) & ~kr).any()
                print(name, hashlib.sha256(path.read_bytes()).hexdigest(),
                      "vectors=122880 bitDiff=0 killDiff=0 killed=", killed, "mutant_alpha=DETECTED")


if __name__ == "__main__":
    validate()
