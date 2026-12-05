// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * lua-run.c - runs a Lua script with the real Lua 5.5 interpreter library.
 *
 * It is an ordinary C program, built statically with musl against liblua.a
 * from the Lua source tree (LUA_SRC in the Makefile).  The script is built
 * in, because the boot manifest cannot pass arguments to a program yet.
 */
#include <stdio.h>
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

static const char script[] =
	"local function fib(n) if n < 2 then return n end return fib(n-1) + fib(n-2) end\n"
	"print(_VERSION .. ': fib(20) = ' .. fib(20))\n"
	"local count = 0\n"
	"for i = 2, 10000 do\n"
	"  local prime = true\n"
	"  for d = 2, math.floor(math.sqrt(i)) do\n"
	"    if i % d == 0 then prime = false break end\n"
	"  end\n"
	"  if prime then count = count + 1 end\n"
	"end\n"
	"print('primes below 10000: ' .. count)\n"
	"local t = {}\n"
	"for i = 1, 2000 do t[i] = (i * 7919) % 2003 end\n"
	"table.sort(t)\n"
	"print(string.format('sorted: %d values, min %d, max %d', #t, t[1], t[#t]))\n"
	"print(string.format('pi to 2 places: %5.2f', math.pi))\n"
	"print(('ab'):rep(3):upper())\n";

int main(void)
{
	lua_State *L = luaL_newstate();
	int status;

	if (!L) {
		fputs("lua-run: no memory\n", stderr);
		return 1;
	}
	luaL_openlibs(L);
	status = luaL_dostring(L, script);
	if (status != LUA_OK) {
		fprintf(stderr, "lua-run: %s\n", lua_tostring(L, -1));
		lua_close(L);
		return 1;
	}
	lua_close(L);
	return 0;
}
