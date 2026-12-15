"""Whole-program check of the game sources for two faults the compiler cannot see across files.

  py -3 tools/abi_scan.py [regex]     compiles every source (10-25 min; also refreshes the objects) and reports
  py -3 tools/abi_scan.py --report    the report again, from build/game/abi_scan.pkl

WIDTH   a call whose arguments do not sit where the definition reads them (a 32-bit value for a 64-bit one, a
        float out of order).
WRITES  a stack buffer shorter than what the callee writes through the pointer (READS: than what it reads).

It sees constant offsets and direct calls only: loops and virtual calls are not covered. A definition that
src/game/runtime or a recompiled function replaces at link is marked (replaced): its source does not run, so
check the replacement's own argument order before changing a caller.
Known false alarms: func_005A0828 (the third result is for another precision); wrappers passing 4 ints on.
"""
import sys,re,types,json,subprocess,threading,pickle; from pathlib import Path
ROOT=Path(__file__).resolve().parent.parent; sys.path.insert(0,str(ROOT/"tools")); PKL=ROOT/"build/game/abi_scan.pkl"
import port_build as pb; from concurrent.futures import ThreadPoolExecutor
import collections
if "--report" not in sys.argv:
    real=pb.to_x64; cur=threading.local(); ir={}
    def hook(t):
        ir[cur.f]=t; return real(t)
    pb.to_x64=hook
    pb.ARGS=types.SimpleNamespace(force=True); pb.EE_INLINE_ARGS=pb.ee_inline_args(); pb.EE_INLINE_TIME=0; pb.names()
    bad=set(json.load(open(pb.GAME/"triage.json"))["failures"])
    s=[x.relative_to(pb.SRC).as_posix() for x in pb.SRC.rglob("*") if x.suffix in(".c",".cpp") and x.relative_to(pb.SRC).as_posix() not in bad]
    if len(sys.argv)>1: s=[x for x in s if re.search(sys.argv[1],x)]
def split(a):
    o=[];d=0;c="";q=False
    for ch in a:
        if ch=='"': q=not q
        if not q:
            if ch in "([{<": d+=1
            elif ch in ")]}>": d-=1
            elif ch=="," and d==0: o.append(c.strip()); c=""; continue
        c+=ch
    if c.strip(): o.append(c.strip())
    return o
class Mod:
    def __init__(m,t,f):
        m.f=f; m.ty={}; m.fn={}
        m.i64al=8 if "i64:64" in (re.search(r'datalayout = "([^"]*)',t) or [0,""])[1] else 4
        for a,b in re.findall(r'^(%[^ ]+) = type (.*)$',t,re.M): m.ty[a]=b
    def sz(m,t): # size, align
        t=t.strip()
        if t=="ptr" : return 4,4
        if t=="float": return 4,4
        if t=="double": return 8,m.i64al
        g=re.fullmatch(r"i(\d+)",t)
        if g: n=(int(g[1])+7)//8; return (n,min(n,4)) if n<=4 else (n,m.i64al)
        if t[0]=="%": return m.sz(m.ty[t]) if t in m.ty else (0,1)
        if t.startswith("<{"): return sum(m.sz(x)[0] for x in split(t[2:-2])),1
        if t[0]=="{":
            o=0;A=1
            for x in split(t[1:-1]):
                n,a=m.sz(x); o=(o+a-1)//a*a+n; A=max(A,a)
            return (o+A-1)//A*A,A
        g=re.fullmatch(r"[\[<](\d+) x (.*)[\]>]",t)
        if g: n,a=m.sz(g[2]); return n*int(g[1]),a
        return 0,1
    def field(m,t,i):
        t=t.strip()
        while t[0]=="%": t=m.ty[t]
        if t[0] in "[<" and not t.startswith("<{"):
            g=re.fullmatch(r"[\[<](\d+) x (.*)[\]>]",t); return i*m.sz(g[2])[0],g[2]
        pk=t.startswith("<{"); e=split(t[2:-2] if pk else t[1:-1]); o=0
        for k,x in enumerate(e):
            n,a=m.sz(x)
            if not pk: o=(o+a-1)//a*a
            if k==i: return o,x
            o+=n
def wid(m,p):
    p=p.strip()
    if p=="...": return "v"
    g=re.search(r"(byval|sret)\(((?:[^()]|\([^()]*\))*)\)",p)
    if g and g[1]=="byval": return ("b",m.sz(g[2])[0])
    if g: return "s"
    T=p.split()[0] if p[0] not in "<[{%" else (re.match(r"%\S+|<.*?>|\[.*?\]|\{.*?\}",p) or [p])[0]
    return {"ptr":4,"float":"f","double":"d"}.get(T) or m.sz(T)[0]
def parse(t,f):
    m=Mod(t,f); out={}; fn=None
    for l in t.splitlines():
        if l.startswith("define"):
            g=re.match(r'define .*?@("[^"]+"|[\w.$]+)\((.*)\)[^()]*\{',l)
            if not g: fn=None; continue
            ps=split(g[2]); val={}
            for i,p in enumerate(ps):
                q=re.search(r'(%[\w.]+)$',p)
                if q and p.startswith("ptr"): val[q[1]]=("p",i,0)
            fn=dict(sig=[wid(m,p) for p in ps],cs=[],rd={},val=val,w={},dyn=set(),calls=[],al={},f=f); out[g[1].strip('"')]=fn; continue
        if l.startswith("}"): fn=None; continue
        if not fn: continue
        l=l.strip(); v=fn["val"]
        try:
            g=re.match(r'(%[\w.]+) = alloca (.*?), align',l)
            if g: fn["al"][g[1]]=m.sz(split(g[2])[0])[0]; v[g[1]]=("a",g[1],0); continue
            g=re.match(r'(%[\w.]+) = getelementptr (?:inbounds |nuw |nusw )*(.*)',l)
            if g:
                a=split(g[2]); b=a[1].split()[-1]
                if b in v:
                    o=v[b][2]; ty=a[0]; ok=o is not None
                    for k,x in enumerate(a[2:]):
                        if x.startswith("!"): break
                        n=re.fullmatch(r"i\d+ (-?\d+)",x)
                        if not n: ok=False; break
                        n=int(n[1])
                        if k==0: o=(o or 0)+n*m.sz(ty)[0]
                        else: d,ty=m.field(ty,n); o=(o or 0)+d
                    v[g[1]]=(v[b][0],v[b][1],o if ok else None)
                continue
            g=re.match(r'%[\w.]+ = load (?:volatile )?(.*)',l)
            if g:
                a=split(g[1]); p=a[1].split()[-1]
                if p in v and v[p][2] is not None: fn["rd"][v[p][:2]]=max(fn["rd"].get(v[p][:2],0),v[p][2]+m.sz(a[0])[0])
                continue
            g=re.match(r'store (?:volatile )?(.*)',l)
            if g:
                a=split(g[1]); p=a[1].split()[-1]
                if p in v:
                    k,b,o=v[p]; T=a[0].rsplit(" ",1)[0] if not a[0].startswith(("<","{","[")) else re.match(r"(<\d+ x \w+>|\[.*?\]|\{.*?\})",a[0])[1]
                    if o is None: fn["dyn"].add((k,b))
                    else: fn["w"][(k,b)]=max(fn["w"].get((k,b),0),o+m.sz(T)[0])
                continue
            g=re.search(r'\bcall .*?@("[^"]+"|[\w.$]+)\((.*)\)',l)
            if g:
                n=g[1].strip('"'); a=split(g[2]); r=[]
                for i,x in enumerate(a):
                    q=x.split()[-1] if x else ""
                    r.append(v.get(q) if x.startswith("ptr") else (int(q) if re.fullmatch(r"-?\d+",q) else None))
                fn["calls"].append((n,r)); fn["cs"].append((n,[wid(m,x) for x in a]))
        except Exception as e: fn.setdefault("err",[]).append(l[:100]+str(e))
    return out
def go(f):
    cur.f=f; pb.compile_one(pb.SRC/f); t=ir.pop(f,None)
    if t is None: return {}
    t=subprocess.run([str(pb.CLANG),"--target=i686-pc-windows-itanium","-O2","-fno-inline-functions","-S","-emit-llvm","-x","ir","-","-o","-"],input=t,capture_output=True,text=True).stdout
    return parse(t,f)
if "--report" in sys.argv: F=pickle.load(open(PKL,"rb"))
else:
    F={}
    with ThreadPoolExecutor(16) as e:
        for r in e.map(go,s): F.update(r)
    pickle.dump(F,open(PKL,"wb")); print(len(s),"files",len(F),"functions",sum(len(x.get("err",[])) for x in F.values()),"errs"); print([x["err"][0] for x in F.values() if "err" in x][:5])
N=pb.names(); LINK={}
try:
    for l in open(ROOT/"build/Release/gt4pc.map",errors="replace"):
        g=re.match(r"\s*\d{4}:[0-9a-f]+\s+(\S+)\s+[0-9a-f]+\s+(?:f\s+)?(?:i\s+)?(\S+)\s*$",l)
        if g: LINK[g[1]]=g[2]
except OSError: pass
mark=lambda n:" (replaced)" if "rt_" in LINK.get("_"+n,"") else ""
def key(n):
    if n in N: return N[n]
    m=re.match(r"_Z(\d+)(.*)",n)
    if m:
        s=m[2][:int(m[1])]
        if s in N: return N[s]
        if re.fullmatch(r"func_[0-9A-F]{8}",s): return int(s[5:],16)
    m=re.match(r"\x01?_?func_([0-9A-F]{8})$",n)
    return int(m[1],16) if m else n
D={}
for f,x in F.items(): D.setdefault(key(f),(f,x))
sl=lambda w: 2 if w in (8,"d") else (w[1]+3)//4 if isinstance(w,tuple) else 1
seen=collections.defaultdict(set)
for f,x in F.items():
    for n,a in x["cs"]:
        d=D.get(key(n))
        if not d or n.startswith("llvm"): continue
        s=d[1]["sig"]; so=ao=0
        for i,w in enumerate(s):
            if w=="v" or i>=len(a): break
            if so!=ao or sl(w)!=sl(a[i]) or (w in("f","d"))!=(a[i] in ("f","d")):
                seen[(d[0],d[1]["f"],str(s),str(a))].add(x["f"]); break
            so+=sl(w); ao+=sl(a[i])
for k,v in sorted(seen.items()): print("WIDTH"+mark(k[0]),k[0],k[1],"def",k[2],"call",k[3],len(v),sorted(v)[:3])
MEM={"func_005A48D8":(0,2),"memset":(0,2)}; CPY={"memcpy","memmove","func_005A4724"}; VW={"func_005F5040":(1,12),"func_005F5268":(0,12),"func_005F5230":(0,12)}
for kind in "w","rd":
    W={key(f):{b:n for (k,b),n in x[kind].items() if k=="p"} for f,x in F.items()}
    def ex(n,r):
        if n in MEM or n in CPY or n.startswith("llvm.mem"):
            cp=n in CPY or "memcpy" in n or "memmove" in n
            d=0 if kind=="w" else 1 if cp else None
            if d is not None and len(r)>2 and isinstance(r[2],int): yield d,r[2]
        elif n in VW:
            if kind=="w": yield VW[n]
        else: yield from W.get(key(n),{}).items()
    ch=True
    while ch:
        ch=False
        for f,x in F.items():
            o=W[key(f)]
            for n,r in x["calls"]:
                for i,s in list(ex(n,r)):
                    if i<len(r) and isinstance(r[i],tuple) and r[i][0]=="p" and r[i][2] is not None and o.get(r[i][1],0)<r[i][2]+s<65536: o[r[i][1]]=r[i][2]+s; ch=True
    for f,x in sorted(F.items()):
        for n,r in x["calls"]:
            for i,s in ex(n,r):
                if i<len(r) and isinstance(r[i],tuple) and r[i][0]=="a" and r[i][2] is not None and r[i][2]+s>x["al"][r[i][1]]>0: print("WRITES" if kind=="w" else "READS",x["f"],"buf",x["al"][r[i][1]],"at",r[i][2],"<-",n,"arg",i,s)
