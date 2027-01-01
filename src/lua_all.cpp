// Lua 5.4.9 (MIT, see lua/LICENSE-Lua.txt) as one file, compiled as C++: an error in a script then is a C++ exception, so
// what the C++ code around it holds is let go of properly. Only the parts a script may use are in here.
#pragma warning(push, 0)
#pragma warning(disable : 4702 4146 4244 4267 4310 4324 4334)
#define LUA_CORE
#define LUA_LIB
#define ltable_c
#define lvm_c
#define LUAI_FUNC static
#define LUAI_DDEC(def) /* empty */
#define LUAI_DDEF static
#define LUAI_MAXCCALLS 120  // how deep calls nest in C: a script runs on the plugin's own small stack
#define MAXCCALLS 100       // ... and how deep a text pattern does
#include "../lua/lprefix.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../lua/luaconf.h"
#include "../lua/lua.h"
void imz_tick(lua_State* L, size_t cost);  // script.cpp: counts work against the script's budget
#include "../lua/lzio.c"
#include "../lua/lctype.c"
#include "../lua/lopcodes.c"
#include "../lua/lmem.c"
#include "../lua/lundump.c"
#include "../lua/ldump.c"
#include "../lua/lstate.c"
#include "../lua/lgc.c"
#include "../lua/llex.c"
#include "../lua/lcode.c"
#include "../lua/lparser.c"
#include "../lua/ldebug.c"
#include "../lua/lfunc.c"
#include "../lua/lobject.c"
#include "../lua/ltm.c"
#include "../lua/lstring.c"
#include "../lua/ltable.c"
#include "../lua/ldo.c"
#include "../lua/lvm.c"
#include "../lua/lapi.c"
#include "../lua/lauxlib.c"
#include "../lua/lbaselib.c"
#include "../lua/lmathlib.c"
#include "../lua/lstrlib.c"
#include "../lua/ltablib.c"
#pragma warning(pop)
