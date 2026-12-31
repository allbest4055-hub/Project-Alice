import json,os
d=json.load(open('/home/claude/build_rel/compile_commands.json')); fs=[e['file'] for e in d if 'AliceIncremental.dir' in e['command'] and 'cmake_pch' not in e['file']]
S='/home/claude/winx'; out=[]
heavy=('system_state','commands','military','triggers','effects','parsers','economy','serialization','lua_alice','oos')
for f in fs:
    r=f.split('project-alice/')[1]; o='o/i_'+r[4:].replace('/','_')+'.o'
    if os.path.exists(o): continue
    if r.endswith('.c'): out.append(f'$CC $OPT $DEF -DINCREMENTAL=1 $INC -w -c {S}/{r} -o {o}')
    else: out.append(f'$CXX -std=gnu++20 -fno-rtti $OPT $DEF -DINCREMENTAL=1 $INC -w -include-pch pch.gch -c {S}/{r} -o {o}')
open('cmds.txt','w').write('\n'.join(out)+'\n'); print(len(out))
