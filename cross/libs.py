import json,subprocess,re,os
d=json.load(open('/home/claude/build_rel/compile_commands.json'))
T='--target=x86_64-w64-mingw32 --gcc-install-dir=/usr/lib/gcc/x86_64-w64-mingw32/13-posix'
D='/home/claude/build_rel/_deps'; I='-I/home/claude/winb/shim'
bad=[]
def run(cmd,o):
    if os.path.exists(o): return
    r=subprocess.run(cmd,shell=True,capture_output=True,text=True)
    if r.returncode: bad.append(o); print(o,[l for l in r.stderr.splitlines() if 'error' in l][:4])
seen=set()
for e in d:
    f=e['file']; n=os.path.basename(f)
    if 'freetype-src' in f:
        defs=' '.join(x for x in e['command'].split() if x.startswith(('-D','-I')) and 'UNISTD' not in x and 'FCNTL' not in x)
        if 'ftsystem' in n: f=D+'/freetype-src/builds/windows/ftsystem.c'
        if 'ftdebug' in n: f=D+'/freetype-src/builds/windows/ftdebug.c'
        run(f'clang-20 {T} -O2 -march=nehalem -w {I} {defs} -c {f} -o o/ft_{n}.o',f'o/ft_{n}.o')
    elif 'tbb-src/src/tbb/' in f and 'tbbmalloc' not in f:
        run(f'clang++-20 {T} -std=c++20 -femulated-tls -include cpuidfix.h -O2 -march=nehalem -mrtm -mwaitpkg -w -DNDEBUG -DPREFER_ONE_TBB -D__TBB_BUILD -D__TBB_DYNAMIC_LOAD_ENABLED=0 -D__TBB_SOURCE_DIRECTLY_INCLUDED=1 -D_WIN32_WINNT=0x0A00 {I} -I{D}/tbb-src/include -c {f} -o o/tbb_{n}.o',f'o/tbb_{n}.o')
print('bad',bad)
