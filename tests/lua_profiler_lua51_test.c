#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include "../injection/lua_profiler.h"
#include "../injection/lua_profiler_vm.h"
#include "../injection/lua_api_hooks.h"

static char g_keys[COCOS_DEBUG_IPC_METHOD_DICT_CAP][COCOS_DEBUG_IPC_METHOD_KEY];
static uint32_t g_key_count;
static int g_dictionary_full;
static int g_failures;
static uint32_t g_event_counts[8];
static uint32_t g_name_reads;
static lua_State *g_last_tracked;
static uint32_t g_last_slot;
static lua_State *g_dead_thread;
static uint32_t g_dead_slot;
static uint64_t g_test_clock;
static int g_charge_metadata;
static lua_Alloc g_original_alloc;
static void *g_original_alloc_data;
static int g_fail_next_allocation;

static void *failing_alloc(void *userdata, void *ptr, size_t old_size, size_t new_size) {
    (void)userdata;
    if (new_size && g_fail_next_allocation) {
        g_fail_next_allocation--;
        return NULL;
    }
    return g_original_alloc(g_original_alloc_data, ptr, old_size, new_size);
}

static int __cdecl counted_getinfo(lua_State *L, const char *what, lua_Debug *ar) {
    if (strchr(what, 'n')) {
        g_name_reads++;
        if (g_charge_metadata) g_test_clock += 17;
    }
    return lua_getinfo(L, what, ar);
}

static int track_thread(lua_State *L, uint32_t slot) {
    g_last_tracked = L;
    g_last_slot = slot;
    return cocos_debug_lua_profiler_vm_track_thread(L, slot);
}

static int __cdecl checked_sethook(lua_State *L, lua_Hook hook, int mask, int count) {
    if (L == g_dead_thread &&
        !cocos_debug_lua_profiler_vm_thread_alive(L, g_dead_slot)) {
        fprintf(stderr, "[FAIL] attempted to set a hook on a collected coroutine\n");
        g_failures++;
        return 0;
    }
    return lua_sethook(L, hook, mask, count);
}

static int __cdecl prepare_vm(lua_State *L) {
    CocosDebugLuaProfilerVmApi vm;
    memset(&vm, 0, sizeof(vm));
    vm.settop = lua_settop;
    vm.newthread = lua_newthread;
    vm.newuserdata = lua_newuserdata;
    vm.xmove = lua_xmove;
    vm.pushlightuserdata = lua_pushlightuserdata;
    vm.pushthread = lua_pushthread;
    vm.pushvalue = lua_pushvalue;
    vm.pushcclosure = lua_pushcclosure;
    vm.createtable = lua_createtable;
    vm.pushstring = lua_pushstring;
    vm.setfield = lua_setfield;
    vm.setmetatable = lua_setmetatable;
    vm.rawset = lua_rawset;
    vm.rawgeti = lua_rawgeti;
    vm.rawseti = lua_rawseti;
    vm.tothread = lua_tothread;
    vm.topointer = lua_topointer;
    vm.tocfunction = lua_tocfunction;
    vm.type = lua_type;
    vm.touserdata = lua_touserdata;
    vm.getinfo = counted_getinfo;
    return cocos_debug_lua_profiler_vm_prepare(&vm, L) ? 0 : luaL_error(L, "VM adapter setup failed");
}

static int start_vm_adapter(lua_State *L) {
    lua_pushcfunction(L, prepare_vm);
    if (lua_pcall(L, 0, 0, 0)) {
        fprintf(stderr, "[FAIL] adapter setup: %s\n", lua_tostring(L, -1));
        lua_pop(L, 1);
        return 0;
    }
    return cocos_debug_lua_profiler_vm_on_owner_thread();
}

static DWORD WINAPI check_off_owner(LPVOID userdata) {
    lua_State *L = userdata;
    if (cocos_debug_lua_profiler_vm_on_owner_thread() ||
        cocos_debug_lua_profiler_vm_track_thread(L, 1) ||
        cocos_debug_lua_profiler_vm_thread_alive(L, 1))
        return 1;
    cocos_debug_lua_profiler_register_thread(L);
    return 0;
}

static uint32_t intern_key(const char *key) {
    uint32_t i;
    for (i = 0; i < g_key_count; i++) {
        if (strcmp(g_keys[i], key) == 0) return i + 1;
    }
    if (g_dictionary_full || g_key_count >= COCOS_DEBUG_IPC_METHOD_DICT_CAP) return 0;
    strncpy(g_keys[g_key_count], key, COCOS_DEBUG_IPC_METHOD_KEY - 1);
    g_keys[g_key_count][COCOS_DEBUG_IPC_METHOD_KEY - 1] = 0;
    return ++g_key_count;
}

static void capture_event(const CocosDebugIpcLuaEvent *event) {
    if (event && event->type < 8)
        g_event_counts[event->type]++;
}

static int call_lua_inner(lua_State *L) {
    lua_getglobal(L, "inner");
    lua_call(L, 0, 0);
    return 0;
}

static int busy_c(lua_State *L) {
    volatile int i;
    (void)L;
    for (i = 0; i < 100000; i++) {
    }
    return 0;
}

static int other_c(lua_State *L) {
    (void)L;
    return 0;
}

static uint64_t test_clock(void *userdata) {
    (void)userdata;
    return g_test_clock;
}

static int clock_work(lua_State *L) {
    (void)L;
    g_test_clock += 10;
    return 0;
}

static void fail(const char *message) {
    fprintf(stderr, "[FAIL] %s\n", message);
    g_failures++;
}

static void validate_frame(const char *name,
                           const CocosDebugLuaProfilerFrame *frame) {
    double split = frame->lua_script_self_ms + frame->lua_c_self_ms;
    uint32_t i;
    int saw_lua = 0;
    int saw_c = 0;
    if (frame->lua_wall_ms < 0.0 ||
        frame->lua_wall_ms > frame->body_ms + 0.2)
        fail("Lua wall is outside drawScene body");
    if (fabs(split - frame->lua_cpu_ms) > 0.05) {
        fprintf(stderr,
                "[FAIL] %s self split %.3f != CPU %.3f\n",
                name, split, frame->lua_cpu_ms);
        g_failures++;
    }
    if (fabs(frame->lua_wall_ms - frame->lua_cpu_ms) > 0.5) {
        fprintf(stderr,
                "[FAIL] %s single-thread wall %.3f != CPU %.3f\n",
                name, frame->lua_wall_ms, frame->lua_cpu_ms);
        g_failures++;
    }
    if (frame->flags & COCOS_DEBUG_IPC_FRAME_STACK_DESYNC)
        fail("Lua stack desynchronized");
    {
        double script_sum = 0.0;
        double c_sum = 0.0;
        for (i = 0; i < frame->method_count; i++) {
            if (frame->methods[i].inclusive_ms + 0.05 < frame->methods[i].self_ms)
                fail("method inclusive time is smaller than self time");
            if (frame->methods[i].kind == COCOS_DEBUG_IPC_LUA_METHOD_C) {
                saw_c = 1;
                c_sum += frame->methods[i].self_ms;
            } else {
                if (frame->methods[i].kind == COCOS_DEBUG_IPC_LUA_METHOD_LUA ||
                    frame->methods[i].kind == COCOS_DEBUG_IPC_LUA_METHOD_MAIN)
                    saw_lua = 1;
                script_sum += frame->methods[i].self_ms;
            }
        }
        if (fabs(script_sum - frame->lua_script_self_ms) > 0.05) {
            fprintf(stderr,
                    "[FAIL] %s lua method self %.3f != script %.3f\n",
                    name, script_sum, frame->lua_script_self_ms);
            g_failures++;
        }
        if (fabs(c_sum - frame->lua_c_self_ms) > 0.05) {
            fprintf(stderr,
                    "[FAIL] %s C method self %.3f != c %.3f\n",
                    name, c_sum, frame->lua_c_self_ms);
            g_failures++;
        }
    }
    if (!saw_lua) fail("Lua method samples missing");
    if (strcmp(name, "mixed") == 0 && !saw_c)
        fail("C method samples missing");
}

static int run_chunk(lua_State *L, const char *source) {
    int status = luaL_loadstring(L, source);
    if (status == 0) status = lua_pcall(L, 0, 0, 0);
    if (status != 0) {
        fprintf(stderr, "[FAIL] Lua: %s\n", lua_tostring(L, -1));
        lua_pop(L, 1);
        g_failures++;
    }
    return status;
}

static double benchmark_calls(lua_State *L, CocosDebugLuaProfilerApi *api,
                               int cached) {
    LARGE_INTEGER begin, end, frequency;
    CocosDebugLuaProfilerFrame frame;
    uint32_t before;
    cocos_debug_lua_profiler_shutdown();
    start_vm_adapter(L);
    api->lookup_function = cached ? cocos_debug_lua_profiler_vm_lookup_function : NULL;
    api->cache_function = cached ? cocos_debug_lua_profiler_vm_cache_function : NULL;
    cocos_debug_lua_profiler_init(api);
    cocos_debug_lua_profiler_start();
    cocos_debug_lua_profiler_register_thread(L);
    lua_getglobal(L, "bench_driver");
    lua_pcall(L, 0, 0, 0);
    before = g_name_reads;
    cocos_debug_lua_profiler_frame_begin(100);
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    lua_getglobal(L, "bench_driver");
    if (lua_pcall(L, 0, 0, 0)) fail("benchmark driver failed");
    QueryPerformanceCounter(&end);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (frame.hook_events != 200002) fail("benchmark lost function events");
    printf("[BENCH] cache %s: %.3f ms, %u symbolic name reads, %u hooks\n",
           cached ? "on" : "off",
           (double)(end.QuadPart - begin.QuadPart) * 1000.0 / frequency.QuadPart,
           g_name_reads - before, frame.hook_events);
    return (double)(end.QuadPart - begin.QuadPart) * 1000.0 / frequency.QuadPart;
}

int main(int argc, char **argv) {
    lua_State *L;
    lua_State *co;
    lua_State *preexisting_co;
    CocosDebugLuaProfilerApi api;
    CocosDebugLuaProfilerFrame frame;
    int status;
    uint32_t i;

    L = luaL_newstate();
    if (!L) return 1;
    /* This fork's int64 library is intentionally 64-bit-only. */
    luaopen_base(L);
    lua_settop(L, 0);
    lua_pushcfunction(L, busy_c);
    lua_setglobal(L, "busy_c");
    preexisting_co = lua_newthread(L);
    if (luaL_loadstring(preexisting_co,
        "coroutine.yield(); local n=0 for i=1,2000 do n=n+i end return n") ||
        lua_resume(preexisting_co, 0) != LUA_YIELD)
        fail("preexisting coroutine setup failed");
    lua_settop(preexisting_co, 0);

    memset(&api, 0, sizeof(api));
    api.sethook = checked_sethook;
    api.getinfo = counted_getinfo;
    api.getstack = lua_getstack;
    api.intern_method = intern_key;
    api.emit_event = capture_event;
    api.track_thread = track_thread;
    api.thread_alive = cocos_debug_lua_profiler_vm_thread_alive;
    api.on_owner_thread = cocos_debug_lua_profiler_vm_on_owner_thread;
    api.lookup_function = cocos_debug_lua_profiler_vm_lookup_function;
    api.cache_function = cocos_debug_lua_profiler_vm_cache_function;
    if (!start_vm_adapter(L)) return 1;
    if (!cocos_debug_lua_profiler_init(&api)) {
        lua_close(L);
        return 1;
    }
    {
        int hooks = cocos_debug_lua_api_hooks_install(
            (void *)lua_resume, (void *)lua_newthread,
            (void *)lua_pcall, (void *)lua_call);
        if ((hooks & 1) == 0)
            fail("lua_resume API hook install failed");
        if ((hooks & 4) == 0)
            fail("lua_pcall API hook install failed");
        if ((hooks & 8) == 0)
            fail("lua_call API hook install failed");
    }
    cocos_debug_lua_profiler_start();
    cocos_debug_lua_profiler_set_trace(1);
    cocos_debug_lua_profiler_register_thread(L);
    {
        lua_State *foreign = luaL_newstate();
        HANDLE worker = CreateThread(NULL, 0, check_off_owner, L, 0, NULL);
        DWORD result = 1;
        if (worker) {
            WaitForSingleObject(worker, INFINITE);
            GetExitCodeThread(worker, &result);
            CloseHandle(worker);
        }
        if (result || !foreign ||
            cocos_debug_lua_profiler_vm_track_thread(foreign, 1) ||
            !cocos_debug_lua_profiler_vm_thread_alive(L, 1))
            fail("profiler allowed access from a foreign thread or Lua VM");
        if (foreign) lua_close(foreign);
    }

    cocos_debug_lua_profiler_frame_begin(45);
    status = lua_resume(preexisting_co, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status) fail("preexisting coroutine resume failed");
    validate_frame("preexisting-resume", &frame);

    run_chunk(L,
        "function inner() local n=0 for i=1,2000 do n=n+i end end\n"
        "function outer() inner(); busy_c(); inner() end\n"
        "function tail(n) if n==0 then return 1 end "
        "return tail(n-1) end");

    lua_pushcfunction(L, call_lua_inner);
    lua_setglobal(L, "call_from_c");

    cocos_debug_lua_profiler_frame_begin(1);
    lua_getglobal(L, "outer");
    status = lua_pcall(L, 0, 0, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("mixed pcall failed");
    validate_frame("mixed", &frame);

    cocos_debug_lua_profiler_frame_begin(8);
    lua_getglobal(L, "call_from_c");
    status = lua_pcall(L, 0, 0, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("lua-call pcall failed");
    validate_frame("lua-call", &frame);

    cocos_debug_lua_profiler_frame_begin(2);
    lua_getglobal(L, "tail");
    lua_pushinteger(L, 20);
    status = lua_pcall(L, 1, 1, 0);
    lua_pop(L, 1);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("tail pcall failed");
    validate_frame("tail", &frame);

    run_chunk(L,
        "co2 = coroutine.create(function() "
        "local n=0 for i=1,2000 do n=n+i end return n end)");
    status = luaL_loadstring(L, "assert(coroutine.resume(co2))");
    if (status != 0) fail("Lua coroutine driver compile failed");
    cocos_debug_lua_profiler_frame_begin(3);
    if (status == 0) status = lua_pcall(L, 0, 0, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("Lua coroutine.resume failed");
    validate_frame("lua-resume", &frame);

    co = lua_newthread(L);
    status = luaL_loadstring(
        co,
        "local n=0 for i=1,1000 do n=n+i end "
        "coroutine.yield(n) "
        "for i=1,1000 do n=n+i end return n");
    if (status != 0) fail("coroutine compile failed");
    cocos_debug_lua_profiler_register_thread(co);

    cocos_debug_lua_profiler_frame_begin(4);
    status = lua_resume(co, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != LUA_YIELD) fail("coroutine did not yield");
    validate_frame("yield", &frame);

    lua_settop(co, 0);
    cocos_debug_lua_profiler_frame_begin(5);
    status = lua_resume(co, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("coroutine did not finish");
    validate_frame("resume", &frame);

    /* An error raised inside a protected call unwinds by longjmp, so the
       profiler gets no return hooks for the frames in between.  Those frames
       used to stay on its shadow stack forever; the work that followed in the
       same frame was then attributed against a stale depth. */
    run_chunk(L,
        "function boom() local t = nil return t.x end\n"
        "function after() local n=0 for i=1,2000 do n=n+i end return n end");
    cocos_debug_lua_profiler_frame_begin(6);
    lua_getglobal(L, "boom");
    status = lua_pcall(L, 0, 0, 0);
    if (status == 0) fail("boom() did not raise");
    lua_pop(L, 1);
    lua_getglobal(L, "after");
    status = lua_pcall(L, 0, 1, 0);
    lua_pop(L, 1);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("after() failed");
    validate_frame("pcall-error", &frame);
    for (i = 0; i < frame.method_count; i++) {
        if (frame.methods[i].active_at_end != 0) {
            fprintf(stderr,
                    "[FAIL] method %u still active after a caught error\n",
                    frame.methods[i].method_id);
            g_failures++;
        }
    }

    run_chunk(L,
        "function deep_protected(n) "
        "if n==0 then error('nested failure') end "
        "local ok=pcall(deep_protected,n-1); return ok end");
    cocos_debug_lua_profiler_frame_begin(60);
    run_chunk(L, "deep_protected(60); after()");
    cocos_debug_lua_profiler_frame_end(&frame);
    validate_frame("deep-protected", &frame);
    for (i = 0; i < frame.method_count; i++)
        if (frame.methods[i].active_at_end)
            fail("deep protected error left a stale stack entry");

    /* Line time.  Instruction sampling (one hit per 4000 VM instructions)
       cannot see time burnt inside a C call: the counter is frozen while the
       C function runs.  The line entry now also carries a real clock budget,
       so a line whose whole cost is `busy_c()` shows up with samples near
       zero but a non-zero time. */
    cocos_debug_lua_profiler_set_line_capture(1);
    run_chunk(L,
        "function cheavy() local n=0 for i=1,4000 do n=n+i end "
        "busy_c(); return n end");
    cocos_debug_lua_profiler_frame_begin(7);
    lua_getglobal(L, "cheavy");
    status = lua_pcall(L, 0, 0, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (status != 0) fail("cheavy failed");
    {
        LARGE_INTEGER freq;
        double total_line_ms = 0.0;
        uint32_t timed_lines = 0;
        QueryPerformanceFrequency(&freq);
        if (!frame.line_count) fail("no line samples with line capture on");
        for (i = 0; i < frame.line_count; i++) {
            if (frame.lines[i].qpc > 0) timed_lines++;
            if (freq.QuadPart)
                total_line_ms += (double)frame.lines[i].qpc * 1000.0 /
                                 (double)freq.QuadPart;
        }
        if (!timed_lines)
            fail("no line carries a time budget (line qpc never attributed)");
        /* Line time is a slice of the same clock as lua_cpu, so it can never
           add up to more than lua_cpu -- that would mean double counting. */
        if (total_line_ms > frame.lua_cpu_ms + 0.2) {
            fprintf(stderr,
                    "[FAIL] line time %.3f exceeds lua_cpu %.3f\n",
                    total_line_ms, frame.lua_cpu_ms);
            g_failures++;
        }
    }

    if (!g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_CALL] ||
        !g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_RETURN] ||
        !g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_TAIL_RETURN] ||
        !g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_RESUME] ||
        !g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_SUSPEND] ||
        !g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_FRAME_BEGIN] ||
        !g_event_counts[COCOS_DEBUG_IPC_LUA_EVENT_FRAME_END])
        fail("raw Lua event stream is incomplete");

    cocos_debug_lua_profiler_set_trace(0);
    cocos_debug_lua_profiler_set_line_capture(0);
    run_chunk(L, "function cached_leaf() return 1 end "
                 "function cached_driver() for i=1,1000 do cached_leaf() end end");
    lua_getglobal(L, "cached_driver");
    status = lua_pcall(L, 0, 0, 0); /* Populate the weak function cache. */
    if (status) fail("cache warmup failed");
    {
        uint32_t before = g_name_reads;
        int top = lua_gettop(L);
        cocos_debug_lua_profiler_frame_begin(9);
        lua_getglobal(L, "cached_driver");
        status = lua_pcall(L, 0, 0, 0);
        cocos_debug_lua_profiler_frame_end(&frame);
        if (status) fail("cached driver failed");
        if (g_name_reads != before) fail("warm calls still resolve symbolic names");
        if (lua_gettop(L) != top) fail("profiler changed the Lua value stack");
        if (frame.hook_events != 2002) fail("warm calls lost CALL/RET events");
    }

    lua_pushcfunction(L, other_c);
    lua_setglobal(L, "other_c");
    run_chunk(L, "function binding_driver(f) f() end");
    cocos_debug_lua_profiler_frame_begin(10);
    run_chunk(L, "binding_driver(busy_c); binding_driver(other_c)");
    cocos_debug_lua_profiler_frame_end(&frame);
    {
        uint32_t bindings = 0;
        for (i = 0; i < frame.method_count; i++) {
            const char *key = g_keys[frame.methods[i].method_id - 1];
            if (frame.methods[i].kind == COCOS_DEBUG_IPC_LUA_METHOD_C &&
                strcmp(key, "[C]:<vm>") != 0) bindings++;
        }
        if (bindings != 2) fail("distinct C functions with the same name were merged");
    }

    {
        const char *a = "@root_a/identical_long_directory_name/another_identical_directory_name/same.lua";
        const char *b = "@root_b/identical_long_directory_name/another_identical_directory_name/same.lua";
        uint32_t mains = 0;
        if (luaL_loadbuffer(L, "return 1", 8, a)) fail("path A compile failed");
        lua_setglobal(L, "path_a");
        if (luaL_loadbuffer(L, "return 1", 8, b)) fail("path B compile failed");
        lua_setglobal(L, "path_b");
        cocos_debug_lua_profiler_frame_begin(62);
        lua_getglobal(L, "path_a");
        if (lua_pcall(L, 0, 0, 0)) fail("path A call failed");
        lua_getglobal(L, "path_b");
        if (lua_pcall(L, 0, 0, 0)) fail("path B call failed");
        cocos_debug_lua_profiler_frame_end(&frame);
        for (i = 0; i < frame.method_count; i++)
            if (frame.methods[i].kind == COCOS_DEBUG_IPC_LUA_METHOD_MAIN) mains++;
        if (mains != 2) fail("truncated source paths merged distinct chunks");
    }

    lua_pushcfunction(L, other_c);
    lua_setglobal(L, "fresh_anon_c");
    run_chunk(L, "function get_anon() return fresh_anon_c end "
                 "function anon_a() get_anon()() end "
                 "function anon_b() get_anon()() end "
                 "function anon_driver() anon_a(); anon_b() end");
    lua_getglobal(L, "anon_driver");
    if (lua_pcall(L, 0, 0, 0)) fail("anonymous C warmup failed");
    {
        uint32_t before = g_name_reads;
        uint32_t anonymous = 0;
        cocos_debug_lua_profiler_frame_begin(61);
        lua_getglobal(L, "anon_driver");
        if (lua_pcall(L, 0, 0, 0)) fail("anonymous C driver failed");
        cocos_debug_lua_profiler_frame_end(&frame);
        if (g_name_reads != before) fail("anonymous C calls missed their cache");
        for (i = 0; i < frame.method_count; i++) {
            const char *key = g_keys[frame.methods[i].method_id - 1];
            if (strstr(key, "[C]:<anonymous>@")) anonymous++;
        }
        if (anonymous != 2) fail("anonymous C callers were merged");
    }

    /* Weak references must allow GC, and all bulk hook updates must skip a
       collected coroutine before touching its old address. */
    g_dead_thread = lua_newthread(L);
    if (g_last_tracked != g_dead_thread) fail("new coroutine was not tracked");
    g_dead_slot = g_last_slot;
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_gc(L, LUA_GCCOLLECT, 0);
    if (cocos_debug_lua_profiler_vm_thread_alive(g_dead_thread, g_dead_slot))
        fail("profiler kept an unreachable coroutine alive");
    cocos_debug_lua_profiler_set_line_capture(1);
    cocos_debug_lua_profiler_set_line_capture(0);
    cocos_debug_lua_profiler_stop();
    g_dead_thread = NULL;

    /* Restart without mutating the root stack or recreating the adapter. */
    lua_pushlightuserdata(L, L);
    status = lua_gettop(L);
    cocos_debug_lua_profiler_start();
    cocos_debug_lua_profiler_register_thread(L);
    if (lua_gettop(L) != status || lua_touserdata(L, -1) != L)
        fail("profiler restart changed the host value stack");
    lua_pop(L, 1);
    /* More than THREAD_CAP coroutines over time must recycle profiler slots. */
    for (i = 0; i < 12; i++) {
        int j;
        cocos_debug_lua_profiler_frame_begin(20 + i);
        for (j = 0; j < 128; j++) {
            lua_newthread(L);
            lua_pop(L, 1);
        }
        cocos_debug_lua_profiler_frame_end(&frame);
        if (frame.flags & COCOS_DEBUG_IPC_FRAME_THREAD_LIMITED)
            fail("collected coroutine slots were not recycled");
        lua_gc(L, LUA_GCCOLLECT, 0);
    }

    /* A cold observer hook must not attempt any Lua allocation at all. */
    lua_pushcfunction(L, other_c);
    lua_setglobal(L, "allocation_failure_target");
    lua_getglobal(L, "allocation_failure_target");
    cocos_debug_lua_profiler_frame_begin(63);
    g_original_alloc = lua_getallocf(L, &g_original_alloc_data);
    lua_setallocf(L, failing_alloc, NULL);
    g_fail_next_allocation = 1;
    status = lua_pcall(L, 0, 0, 0);
    lua_setallocf(L, g_original_alloc, g_original_alloc_data);
    if (status || g_fail_next_allocation != 1)
        fail("cold observer hook attempted a Lua allocation");
    g_fail_next_allocation = 0;
    lua_getglobal(L, "allocation_failure_target");
    if (lua_pcall(L, 0, 0, 0)) fail("allocation target failed");
    {
        uint32_t before = g_name_reads;
        lua_getglobal(L, "allocation_failure_target");
        if (lua_pcall(L, 0, 0, 0)) fail("cached allocation target failed");
        if (g_name_reads != before) fail("cold hook did not populate the cache");
    }
    cocos_debug_lua_profiler_frame_end(&frame);
    if (frame.hook_events != 6) fail("allocation test lost function events");

    /* Give symbolic metadata an artificial cost. No part of it may leak
       into function self/inclusive, even on a cold cache miss. */
    cocos_debug_lua_profiler_shutdown();
    start_vm_adapter(L);
    api.clock_now = test_clock;
    api.qpc_frequency = 1000;
    cocos_debug_lua_profiler_init(&api);
    cocos_debug_lua_profiler_start();
    cocos_debug_lua_profiler_register_thread(L);
    lua_pushcfunction(L, clock_work);
    lua_setglobal(L, "clock_work");
    status = luaL_loadstring(L, "clock_work()");
    if (status) fail("clock test compile failed");
    g_test_clock = 100;
    g_charge_metadata = 1;
    cocos_debug_lua_profiler_frame_begin(40);
    if (lua_pcall(L, 0, 0, 0)) fail("clock work failed");
    cocos_debug_lua_profiler_frame_end(&frame);
    g_charge_metadata = 0;
    if (fabs(frame.lua_cpu_ms - 10) > 0.001)
        fail("symbolic metadata cost leaked into function self time");
    for (i = 0; i < frame.method_count; i++) {
        if (frame.methods[i].inclusive_ms > 10.001)
            fail("symbolic metadata cost leaked into inclusive time");
    }

    /* Collection must not discard time already accrued between windows. */
    co = lua_newthread(L);
    if (luaL_loadstring(co, "clock_work(); coroutine.yield()"))
        fail("outside coroutine compile failed");
    g_test_clock = 200;
    if (lua_resume(co, 0) != LUA_YIELD) fail("outside coroutine did not yield");
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT, 0);
    lua_gc(L, LUA_GCCOLLECT, 0);
    cocos_debug_lua_profiler_frame_begin(64);
    cocos_debug_lua_profiler_frame_end(&frame);
    if (fabs(frame.lua_outside_ms - 10) > 0.001)
        fail("GC sweep dropped previously accrued outside time");
    if (frame.lua_cpu_ms != 0) fail("outside time leaked into the next frame");

    /* A new C binding still contributes to the correct total when it cannot
       obtain a method ID. Existing dictionary entries remain available. */
    lua_pushcfunction(L, clock_work);
    lua_setglobal(L, "unseen_clock_work");
    if (luaL_loadstring(L, "unseen_clock_work()"))
        fail("dictionary overflow test compile failed");
    else {
        int found = 0;
        g_dictionary_full = 1;
        g_test_clock = 300;
        cocos_debug_lua_profiler_frame_begin(65);
        if (lua_pcall(L, 0, 0, 0)) fail("work failed when dictionary was full");
        cocos_debug_lua_profiler_frame_end(&frame);
        g_dictionary_full = 0;
        for (i = 0; i < frame.method_count; i++) {
            const CocosDebugIpcMethodSample *m = &frame.methods[i];
            if (m->method_id == COCOS_DEBUG_IPC_METHOD_UNATTRIBUTED_C &&
                fabs(m->self_ms - 10) < 0.001 && !m->calls_started)
                found = 1;
        }
        if (!(frame.flags & COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL) || !found ||
            fabs(frame.lua_cpu_ms - 10) > 0.001)
            fail("dictionary overflow lost the C self budget or its reason");
    }

    if (argc > 1 && strcmp(argv[1], "--benchmark") == 0) {
        cocos_debug_lua_profiler_stop();
        run_chunk(L, "function bench_leaf(x) return x+1 end "
                     "function bench_driver() local n=0 "
                     "for i=1,100000 do n=bench_leaf(n) end end");
        api.clock_now = NULL;
        api.qpc_frequency = 0;
        benchmark_calls(L, &api, 0);
        benchmark_calls(L, &api, 1);
    }

    cocos_debug_lua_profiler_stop();
    cocos_debug_lua_api_hooks_remove();
    cocos_debug_lua_profiler_shutdown();
    lua_close(L);
    if (g_failures) {
        fprintf(stderr, "[FAIL] %d Lua 5.1 integration assertions\n",
                g_failures);
        return 1;
    }
    printf("[OK] Lua 5.1 profiler integration\n");
    return 0;
}
