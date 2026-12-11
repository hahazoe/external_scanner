#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "lua_profiler.h"
#include "lua_api_hooks.h"
#include "lua_profiler_vm.h"

/* Optional integration test: loads the given host Lua DLL into this test
   process and creates an independent VM. It does not launch the host. */
static CocosDebugLuaProfilerVmApi g_vm;
static char g_names[64][COCOS_DEBUG_IPC_METHOD_KEY];
static uint32_t g_count;
static CocosDebugLuaProfilerFrame g_frame;

static struct {
    lua_State *L;
    int (__cdecl *pcall)(lua_State *, int, int, int);
    HANDLE ready;
    HANDLE worker;
    int passed;
} g_install_race;

static int __cdecl install_probe(lua_State *L) {
    g_vm.pushlightuserdata(L, L);
    return 1;
}

static DWORD WINAPI call_during_install(void *unused) {
    lua_State *L = g_install_race.L;
    (void)unused;
    if (WaitForSingleObject(g_install_race.ready, 5000) != WAIT_OBJECT_0)
        return 1;
    g_vm.pushcclosure(L, install_probe, 0);
    return g_install_race.pcall(L, 0, 1, 0) || g_vm.touserdata(L, -1) != L;
}

static void after_patch(void *target) {
    DWORD result;
    if (target != (void *)g_install_race.pcall) return;
    SetEvent(g_install_race.ready);
    g_install_race.passed =
        WaitForSingleObject(g_install_race.worker, 5000) == WAIT_OBJECT_0 &&
        GetExitCodeThread(g_install_race.worker, &result) && result == 0;
}

static uint32_t intern_method(const char *name) {
    uint32_t i;
    for (i = 0; i < g_count; i++)
        if (strcmp(name, g_names[i]) == 0) return i + 1;
    if (g_count == 64) return 0;
    strncpy(g_names[g_count], name, sizeof(g_names[0]) - 1);
    return ++g_count;
}

static int __cdecl prepare_vm(lua_State *L) {
    cocos_debug_lua_profiler_vm_prepare(&g_vm, L);
    return 0;
}

int main(int argc, char **argv) {
    static const char script[] =
        "local function leaf(x) return x+1 end\n"
        "local function body()\n"
        "  local n=0\n"
        "  for i=1,2000 do n=leaf(n) end\n"
        "  return n\n"
        "end\n"
        "for i=1,20 do\n"
        "  local co=coroutine.create(function() coroutine.yield(); return body() end)\n"
        "  assert(coroutine.resume(co)); local ok,n=coroutine.resume(co)\n"
        "  assert(ok and n==2000)\n"
        "end\n";
    HMODULE dll;
    lua_State *(__cdecl *newstate)(void);
    void (__cdecl *close_vm)(lua_State *);
    int (__cdecl *open_base)(lua_State *);
    int (__cdecl *gettop)(lua_State *);
    int (__cdecl *loadstring)(lua_State *, const char *);
    int (__cdecl *pcall)(lua_State *, int, int, int);
    int (__cdecl *gc)(lua_State *, int, int);
    const char *(__cdecl *tolstring)(lua_State *, int, size_t *);
    CocosDebugLuaProfilerApi api;
    lua_State *L;
    int hooks, i;
    uint32_t total_events = 0;

    if (argc != 2) {
        fprintf(stderr, "Usage: lua_profiler_host_dll_test <absolute path to liblua.dll>\n");
        return 1;
    }
    dll = LoadLibraryExA(argv[1], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) {
        fprintf(stderr, "LoadLibraryEx failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
#define LOAD(dst, symbol) do { \
    (dst) = (__typeof__(dst))GetProcAddress(dll, #symbol); \
    if (!(dst)) { fprintf(stderr, "Missing export: %s\n", #symbol); return 1; } \
} while (0)
    LOAD(newstate, luaL_newstate);
    LOAD(close_vm, lua_close);
    LOAD(open_base, luaopen_base);
    LOAD(gettop, lua_gettop);
    LOAD(loadstring, luaL_loadstring);
    LOAD(pcall, lua_pcall);
    LOAD(gc, lua_gc);
    LOAD(tolstring, lua_tolstring);
    LOAD(g_vm.settop, lua_settop);
    LOAD(g_vm.newthread, lua_newthread);
    LOAD(g_vm.newuserdata, lua_newuserdata);
    LOAD(g_vm.xmove, lua_xmove);
    LOAD(g_vm.pushlightuserdata, lua_pushlightuserdata);
    LOAD(g_vm.pushthread, lua_pushthread);
    LOAD(g_vm.pushvalue, lua_pushvalue);
    LOAD(g_vm.pushcclosure, lua_pushcclosure);
    LOAD(g_vm.createtable, lua_createtable);
    LOAD(g_vm.pushstring, lua_pushstring);
    LOAD(g_vm.setfield, lua_setfield);
    LOAD(g_vm.setmetatable, lua_setmetatable);
    LOAD(g_vm.rawset, lua_rawset);
    LOAD(g_vm.rawgeti, lua_rawgeti);
    LOAD(g_vm.rawseti, lua_rawseti);
    LOAD(g_vm.tothread, lua_tothread);
    LOAD(g_vm.topointer, lua_topointer);
    LOAD(g_vm.tocfunction, lua_tocfunction);
    LOAD(g_vm.type, lua_type);
    LOAD(g_vm.touserdata, lua_touserdata);
    LOAD(g_vm.getinfo, lua_getinfo);
    memset(&api, 0, sizeof(api));
    LOAD(api.sethook, lua_sethook);
    LOAD(api.getstack, lua_getstack);
#undef LOAD
    api.getinfo = g_vm.getinfo;
    api.intern_method = intern_method;
    api.track_thread = cocos_debug_lua_profiler_vm_track_thread;
    api.thread_alive = cocos_debug_lua_profiler_vm_thread_alive;
    api.on_owner_thread = cocos_debug_lua_profiler_vm_on_owner_thread;
    api.lookup_function = cocos_debug_lua_profiler_vm_lookup_function;
    api.cache_function = cocos_debug_lua_profiler_vm_cache_function;
    L = newstate();
    if (!L || !cocos_debug_lua_profiler_init(&api)) return 1;
    g_install_race.L = newstate();
    g_install_race.pcall = pcall;
    g_install_race.ready = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!g_install_race.L || !g_install_race.ready) return 1;
    g_install_race.worker = CreateThread(NULL, 0, call_during_install, NULL, 0, NULL);
    if (!g_install_race.worker) return 1;
    cocos_debug_lua_api_hooks_set_after_patch(after_patch);
    hooks = cocos_debug_lua_api_hooks_install(
        (void *)GetProcAddress(dll, "lua_resume"), (void *)g_vm.newthread,
        (void *)pcall, (void *)GetProcAddress(dll, "lua_call"));
    cocos_debug_lua_api_hooks_set_after_patch(NULL);
    if ((hooks & 5) != 5 || !g_install_race.passed) {
        fprintf(stderr, "Concurrent lua_pcall failed while installing its detour\n");
        return 1;
    }
    CloseHandle(g_install_race.worker);
    CloseHandle(g_install_race.ready);
    close_vm(g_install_race.L);
    puts("[OK] concurrent lua_pcall before hook installation returned");
    open_base(L);
    g_vm.settop(L, 0);
    g_vm.pushcclosure(L, prepare_vm, 0);
    if (pcall(L, 0, 0, 0) || gettop(L) || !api.on_owner_thread()) return 1;
    for (i = 0; i < 24; i++) {
        cocos_debug_lua_profiler_start();
        cocos_debug_lua_profiler_register_thread(L);
        cocos_debug_lua_profiler_set_line_capture(i % 2);
        cocos_debug_lua_profiler_frame_begin((uint64_t)i + 1);
        if (loadstring(L, script) || pcall(L, 0, 0, 0)) {
            fprintf(stderr, "Lua execution failed: %s\n", tolstring(L, -1, NULL));
            return 1;
        }
        if (!cocos_debug_lua_profiler_frame_end(&g_frame) || gettop(L) ||
            g_frame.hook_events < 80000 || !g_frame.method_count ||
            (g_frame.flags & COCOS_DEBUG_IPC_FRAME_THREAD_LIMITED)) {
            fprintf(stderr, "Bad frame %d: %u hooks, %u methods, flags=0x%x\n",
                    i, g_frame.hook_events, g_frame.method_count, g_frame.flags);
            return 1;
        }
        total_events += g_frame.hook_events;
        gc(L, LUA_GCCOLLECT, 0);
        cocos_debug_lua_profiler_stop();
    }
    cocos_debug_lua_profiler_start();
    cocos_debug_lua_profiler_register_thread(L);
    close_vm(L);
    if (api.on_owner_thread()) {
        fprintf(stderr, "Profiler kept its VM live after lua_close\n");
        return 1;
    }
    cocos_debug_lua_profiler_shutdown();
    cocos_debug_lua_api_hooks_remove();
    FreeLibrary(dll);
    printf("[OK] host Lua DLL: 24 start/stop cycles, %u hook events, VM close\n", total_events);
    return 0;
}
