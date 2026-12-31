. /home/claude/winb/env.sh; cd /home/claude/winb
export CC CXX OPT DEF INC
[ -f pch.gch ] || $CXX -std=gnu++20 -fno-rtti $OPT $DEF -DINCREMENTAL=1 $INC -w -x c++-header pch.hxx -o pch.gch
python3 gen.py
[ -f o/glew.o ] || $CC $OPT $DEF $INC -w -c $D/glew-src/src/glew.c -o o/glew.o
[ -f o/harfbuzz.o ] || $CXX -std=c++17 -O2 -march=nehalem -w -DHAVE_FREETYPE=1 -DHAVE_FT_GET_VAR_BLEND_COORDINATES=1 -DHAVE_FT_SET_VAR_BLEND_COORDINATES=1 -DHAVE_FT_DONE_MM_VAR=1 -DHAVE_FT_GET_TRANSFORM=1 $INC -c $D/harfbuzz-src/src/harfbuzz.cc -o o/harfbuzz.o
xargs -P2 -d '\n' -I{} sh -c '{} || echo "FAILED {}"' < cmds.txt
echo alldone
