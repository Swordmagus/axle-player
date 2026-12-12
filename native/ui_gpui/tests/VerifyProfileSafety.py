"""Negative profile tests against a hash-pinned candidate in new private directories."""
import argparse, ctypes as c, hashlib, json, os, subprocess, sys, tempfile, threading, time
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor

def digest(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("dll",type=Path); ap.add_argument("sha256"); ap.add_argument("scratch",type=Path)
    ap.add_argument("--child",choices=("queue","folder")); a=ap.parse_args()
    if not __debug__ or digest(a.dll)!=a.sha256.lower(): raise SystemExit("Use the verified DLL hash and enabled assertions")
    W,I,V,F,U,T=c.c_wchar_p,c.c_int,c.c_void_p,c.c_bool,c.c_uint,c.c_size_t
    visit=c.CFUNCTYPE(None,V,V,T)
    lib=c.CDLL(str(a.dll.resolve()))
    def fn(name,result,*args):
        func=getattr(lib,name);func.argtypes=args;func.restype=result;return func
    save=fn('mp_write_queue',F,W,c.POINTER(W),T)
    history=fn('mp_recent_media',F,W,W,visit,V)
    pref=fn('mp_remember_recent',I,W,I)
    folder=fn('mp_library_folder',F,W,F,F,W)
    listing=fn('mp_library_list',F,W,U,visit,V)
    def write(root,items):return save(str(root),(W*len(items))(*items),len(items))
    def read(root,add=None,kind=None):
        out=[]
        cb=visit(lambda _,v,n:out.append(c.wstring_at(v,n)))
        return (history(str(root),add,cb,None) if kind is None else listing(str(root),kind,cb,None)),out
    if a.child:
        assert a.scratch.name.startswith('profile-check-') and (a.scratch/'barrier').exists()
        root=a.scratch/'race'
        for n in range(35):
            ok=write(root,[f"{n}.mkv"]) if a.child=='queue' else folder(str(root),True,True,str(a.scratch/str(n)))
            if not ok:raise SystemExit(2)
        return
    a.scratch.mkdir(parents=True,exist_ok=True)
    base=Path(tempfile.mkdtemp(dir=a.scratch,prefix='profile-check-'))
    checks={}
    def check(name,passed):checks[name]=bool(passed)
    def new(name,data=None):
        root=base/name
        p=root/'userdata/library.txt';p.parent.mkdir(parents=True)
        if data is not None:p.write_bytes(data)
        return root,p
    original=b'H\t0\nM\toldFolder\nQ\tprior.mp4\n'
    root,p=new('denied',original)
    k=c.WinDLL('kernel32',use_last_error=True)
    k.CreateFileW.argtypes=[W,U,U,V,U,U,V];k.CreateFileW.restype=V
    k.CloseHandle.argtypes=[V];k.CloseHandle.restype=F
    h=k.CreateFileW(str(p),0x80000000,6,None,3,0x80,None)
    assert h!=V(-1).value
    try:
        check('denied.preference',pref(str(root),-1)==-1)
        check('denied.queue',not write(root,['new.mp4']))
        check('denied.history',not read(root,'new.mp4')[0])
        check('denied.folder',not folder(str(root),True,True,str(base)))
        check('denied.change',pref(str(root),1)==-1)
    finally:k.CloseHandle(h)
    check('denied.original',p.read_bytes()==original)
    check('denied.retry',write(root,['new.mp4']) and pref(str(root),-1)==0 and read(root,kind=4)==(True,['new.mp4']) and read(root,kind=0)==(True,['oldFolder']))
    for name,data in (
            ('oversize',b'H\t0\nQ\told.mp4\n'+b'#'*(32<<20)),('record',original+b'M\troot\n'*49998),
            ('line',original+b'M\t'+b'x'*131070+b'\n'),('queue',b'Q\tclip.mp4\n'*10001),
            ('invalid-utf8',original+b'M\t\xff\n'),('volume',original+b'V\t17xyz\n'),
            ('unknown',original+b'Z\tfuture\n'),('invalid-opt-out',b'H\tfalse\n'),('duplicate',original+b'H\t1\n'),
            ('embedded-null',original+b'Q\tx\0y\n'),('partial',original+b'H\t'),('zero',b'')):
        root,p=new(name,data)
        before=digest(p)
        check(name+'.load',pref(str(root),-1)==-1 and not read(root,kind=4)[0])
        check(name+'.write',not write(root,['replace.mp4']) and not read(root,'bad.mp4')[0] and before==digest(p))
    root,p=new('writer',original)
    for k1,invalid in enumerate(['','bad\rname','bad\nname','a'*32768,'\ud800']):
        check('row.'+str(k1),not write(root,['good',invalid,'last']) and p.read_bytes()==original)
    check('queue.limit',write(root,['same.mp4']*10000) and len(read(root,kind=4)[1])==10000 and not write(root,['a']*10001))
    root,p=new('blocked');p.mkdir()
    check('blocked.history',read(root,'unwritten.mp4')==(False,[]))
    root,p=new('unpublishable',b'H\t1\nR\tprior.mp4\n')
    previous=p.read_bytes()
    h=k.CreateFileW(str(p),0x80000000,3,None,3,0x80,None);assert h!=V(-1).value
    try:check('blocked.publish',read(root,'unwritten.mp4')==(False,[]) and p.read_bytes()==previous)
    finally:k.CloseHandle(h)
    check('history.retry',read(root,'opened.mp4')==(True,['opened.mp4','prior.mp4']))
    check('no.tmp',not list(p.parent.glob('*.tmp')))
    complete=[]
    def visitor(*args):
        if complete:return
        done=threading.Event()
        th=threading.Thread(target=lambda:(write(root,['other.mp4']),done.set()))
        th.start();complete.append(done.wait(1))
    check('unlocked.visitor',history(str(root),None,visit(visitor),None) and complete==[True])
    root,p=new('race',original)
    for n in range(35):(base/str(n)).mkdir()
    (base/'barrier').touch()
    def child(action):
        return subprocess.run([sys.executable,'-B',__file__,str(a.dll),a.sha256,str(base),'--child',action],timeout=45).returncode
    with ThreadPoolExecutor(2) as pool:r=list(pool.map(child,('queue','folder')))
    check('concurrency',r==[0,0] and read(root,kind=4)==(True,['34.mkv']) and len(read(root,kind=0)[1])==36 and pref(str(root),-1)==0)
    report=dict(dll=a.sha256,checks=checks,failures=[k for k,v in checks.items() if not v])
    (base/'results.json').write_text(json.dumps(report,indent=2))
    print(base, len(checks),'checks,',len(report['failures']),'failed',report['failures'])
    if report['failures']:raise SystemExit(1)
if __name__=='__main__': main()
