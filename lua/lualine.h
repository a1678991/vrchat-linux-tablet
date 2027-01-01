// The prompt of lua: arrows, history, Japanese. lua.c takes its own reader away when it finds this one.
#pragma once
char *line_read(const char *prompt); // 0 at Ctrl+D
#define lua_initreadline(L) ((void)L)
#define lua_readline(L, b, p) ((void)L, ((b) = line_read(p)) != 0)
#define lua_saveline(L, line) ((void)L) // line_read keeps its own history
#define lua_freeline(L, b) ((void)L)
