S=/home/claude/winx; D=/home/claude/build_rel/_deps
CXX="clang++-20 --target=x86_64-w64-mingw32 --gcc-install-dir=/usr/lib/gcc/x86_64-w64-mingw32/13-posix"
CC="clang-20 --target=x86_64-w64-mingw32 --gcc-install-dir=/usr/lib/gcc/x86_64-w64-mingw32/13-posix"
INC="-I/home/claude/winb/shim"; for d in src src/ai src/common_types src/filesystem src/gamestate src/gui src/gui/province_tiles src/gui/topbar_subwindows src/gui/topbar_subwindows/diplomacy_subwindows src/gui/topbar_subwindows/production_subwindows src/gui/topbar_subwindows/politics_subwindows src/gui/topbar_subwindows/military_subwindows src/graphics src/parsing src/window src/text src/sound src/map src/network src/nations src/gamerule src/provinces src/economy src/culture src/military src/logistics src/scripting src/scripting/luajit src/zstd src/lunasvg ankerl; do INC="$INC -I$S/$d"; done
INC="$INC -I$D/glew-src/include/GL -I$D/glew-src/include -I$D/freetype-build/include -I$D/freetype-src/include -I$D/harfbuzz-src/src -I$D/glm-src -I$D/tbb-src/include -I$D/fmt-src/include -isystem $D/datacontainer-src/CommonIncludes -isystem $S/dependencies/stb/."
DEF="-DGLEW_NO_GLU -DGLEW_STATIC -DGLM_ENABLE_EXPERIMENTAL -DPREFER_ONE_TBB -DNDEBUG -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNOMINMAX -DWIN32 -D_WINDOWS"
OPT="-O2 -march=nehalem -ffp-model=precise -ffp-contract=off -fms-extensions"
INC="$INC -I/home/claude/winb/icuinc"
DEF="$DEF -DSTRSAFE_NO_DEPRECATE"
