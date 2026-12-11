#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../injection/lua_profiler.h"

static uint64_t g_clock;
static int g_failures;

static uint64_t fake_clock(void *userdata) {
    (void)userdata;
    return g_clock;
}

static int __cdecl fake_sethook(lua_State *L, lua_Hook hook,
                                int mask, int count) {
    (void)L;
    (void)hook;
    (void)mask;
    (void)count;
    return 0;
}

static int __cdecl fake_getinfo(lua_State *L, const char *what,
                                lua_Debug *ar) {
    (void)L;
    (void)what;
    (void)ar;
    return 0;
}

static int __cdecl fake_getstack(lua_State *L, int level, lua_Debug *ar) {
    (void)L;
    (void)level;
    (void)ar;
    return 0;
}

static void expect_close(const char *name, double actual, double expected) {
    if (fabs(actual - expected) > 0.001) {
        fprintf(stderr, "[FAIL] %s: got %.6f expected %.6f\n",
                name, actual, expected);
        g_failures++;
    }
}

static void expect_u32(const char *name, uint32_t actual,
                       uint32_t expected) {
    if (actual != expected) {
        fprintf(stderr, "[FAIL] %s: got %u expected %u\n",
                name, actual, expected);
        g_failures++;
    }
}

static const CocosDebugIpcMethodSample *find_method(
    const CocosDebugLuaProfilerFrame *frame, uint32_t method_id) {
    uint32_t i;
    for (i = 0; i < frame->method_count; i++) {
        if (frame->methods[i].method_id == method_id)
            return &frame->methods[i];
    }
    return NULL;
}

static void expect_identity(const char *name,
                            const CocosDebugLuaProfilerFrame *frame) {
    char label[128];
    double script_sum = 0.0;
    double c_sum = 0.0;
    double all = 0.0;
    uint32_t i;
    _snprintf(label, sizeof(label), "%s.cpu=script+c", name);
    expect_close(label, frame->lua_cpu_ms,
                 frame->lua_script_self_ms + frame->lua_c_self_ms);
    for (i = 0; i < frame->method_count; i++) {
        all += frame->methods[i].self_ms;
        if (frame->methods[i].kind == COCOS_DEBUG_IPC_LUA_METHOD_C)
            c_sum += frame->methods[i].self_ms;
        else
            script_sum += frame->methods[i].self_ms;
    }
    _snprintf(label, sizeof(label), "%s.method self sum", name);
    expect_close(label, all, frame->lua_cpu_ms);
    _snprintf(label, sizeof(label), "%s.lua method self", name);
    expect_close(label, script_sum, frame->lua_script_self_ms);
    _snprintf(label, sizeof(label), "%s.c method self", name);
    expect_close(label, c_sum, frame->lua_c_self_ms);
}

static void reset_profiler(void) {
    cocos_debug_lua_profiler_stop();
    cocos_debug_lua_profiler_start();
}

static void test_nested_calls(void) {
    lua_State *L = (lua_State *)(uintptr_t)0x10000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *a;
    const CocosDebugIpcMethodSample *b;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 1000;
    cocos_debug_lua_profiler_frame_begin(1);
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 1010;
    cocos_debug_lua_profiler_test_call(
        L, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 1030;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 1040;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 1050;
    cocos_debug_lua_profiler_frame_end(&frame);
    a = find_method(&frame, 1);
    b = find_method(&frame, 2);
    expect_close("nested.body", frame.body_ms, 50.0);
    expect_close("nested.wall", frame.lua_wall_ms, 40.0);
    expect_close("nested.cpu", frame.lua_cpu_ms, 40.0);
    expect_close("nested.script", frame.lua_script_self_ms, 40.0);
    expect_close("nested.c", frame.lua_c_self_ms, 0.0);
    expect_identity("nested", &frame);
    if (!a || !b) {
        fprintf(stderr, "[FAIL] nested methods missing\n");
        g_failures++;
        return;
    }
    expect_close("A.self", a->self_ms, 20.0);
    expect_close("A.inclusive", a->inclusive_ms, 40.0);
    expect_close("B.self", b->self_ms, 20.0);
    expect_close("B.inclusive", b->inclusive_ms, 20.0);
    expect_u32("A.started", a->calls_started, 1);
    expect_u32("A.completed", a->calls_completed, 1);
}

static void test_lua_and_c_split(void) {
    lua_State *L = (lua_State *)(uintptr_t)0x20000;
    CocosDebugLuaProfilerFrame frame;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 2000;
    cocos_debug_lua_profiler_frame_begin(2);
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 2010;
    cocos_debug_lua_profiler_test_call(
        L, 3, COCOS_DEBUG_IPC_LUA_METHOD_C, 0);
    g_clock = 2040;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 2050;
    cocos_debug_lua_profiler_test_return(L, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("split.cpu", frame.lua_cpu_ms, 50.0);
    expect_close("split.script", frame.lua_script_self_ms, 20.0);
    expect_close("split.c", frame.lua_c_self_ms, 30.0);
    expect_close("split.wall", frame.lua_wall_ms, 50.0);
    expect_identity("split", &frame);
}

static void test_yield_and_cross_frame(void) {
    lua_State *L = (lua_State *)(uintptr_t)0x30000;
    CocosDebugLuaProfilerFrame first;
    CocosDebugLuaProfilerFrame second;
    const CocosDebugIpcMethodSample *a;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 3000;
    cocos_debug_lua_profiler_frame_begin(3);
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 3010;
    cocos_debug_lua_profiler_resume_leave(L, LUA_YIELD);
    g_clock = 3030;
    cocos_debug_lua_profiler_frame_end(&first);
    a = find_method(&first, 1);
    expect_close("yield.first.wall", first.lua_wall_ms, 10.0);
    expect_close("yield.first.cpu", first.lua_cpu_ms, 10.0);
    expect_identity("yield.first", &first);
    if (!a) {
        fprintf(stderr, "[FAIL] yield first method missing\n");
        g_failures++;
    } else {
        expect_close("yield.first.inclusive", a->inclusive_ms, 10.0);
        expect_u32("yield.first.active", a->active_at_end, 1);
    }

    g_clock = 3040;
    cocos_debug_lua_profiler_frame_begin(4);
    g_clock = 3050;
    cocos_debug_lua_profiler_resume_enter(L);
    g_clock = 3070;
    cocos_debug_lua_profiler_frame_end(&second);
    a = find_method(&second, 1);
    expect_close("yield.second.wall", second.lua_wall_ms, 20.0);
    expect_close("yield.second.cpu", second.lua_cpu_ms, 20.0);
    expect_identity("yield.second", &second);
    if (!a) {
        fprintf(stderr, "[FAIL] yield second method missing\n");
        g_failures++;
    } else {
        expect_close("yield.second.inclusive", a->inclusive_ms, 20.0);
        expect_u32("yield.second.started", a->calls_started, 0);
        expect_u32("yield.second.active", a->active_at_end, 1);
    }
}

static void test_concurrent_union(void) {
    lua_State *L1 = (lua_State *)(uintptr_t)0x40000;
    lua_State *L2 = (lua_State *)(uintptr_t)0x50000;
    CocosDebugLuaProfilerFrame frame;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L1);
    cocos_debug_lua_profiler_register_thread(L2);
    g_clock = 4000;
    cocos_debug_lua_profiler_frame_begin(5);
    cocos_debug_lua_profiler_test_call(
        L1, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 4010;
    cocos_debug_lua_profiler_test_call(
        L2, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 4050;
    cocos_debug_lua_profiler_test_return(L1, 0);
    g_clock = 4070;
    cocos_debug_lua_profiler_test_return(L2, 0);
    g_clock = 4100;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("union.wall", frame.lua_wall_ms, 70.0);
    expect_close("union.cpu", frame.lua_cpu_ms, 110.0);
    expect_close("union.script", frame.lua_script_self_ms, 110.0);
    expect_identity("union", &frame);
}

static void test_many_thread_intervals(void) {
    lua_State *a = (lua_State *)(uintptr_t)0x110000;
    lua_State *b = (lua_State *)(uintptr_t)0x120000;
    lua_State *c = (lua_State *)(uintptr_t)0x130000;
    CocosDebugLuaProfilerFrame frame;
    int i;
    reset_profiler();
    for (i = 0; i < 32; i++)
        cocos_debug_lua_profiler_register_thread(
            (lua_State *)(uintptr_t)(0x110000 + i * 0x10000));
    g_clock = 20000;
    cocos_debug_lua_profiler_frame_begin(6);
    g_clock = 20010;
    cocos_debug_lua_profiler_test_call(a, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 20020;
    cocos_debug_lua_profiler_test_call(b, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 20030;
    cocos_debug_lua_profiler_test_return(a, 0);
    g_clock = 20050;
    cocos_debug_lua_profiler_test_return(b, 0);
    g_clock = 20055;
    cocos_debug_lua_profiler_test_call(c, 3, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 20065;
    cocos_debug_lua_profiler_test_return(c, 0);
    g_clock = 20070;
    cocos_debug_lua_profiler_test_call(a, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 20080;
    cocos_debug_lua_profiler_test_call(b, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 20090;
    cocos_debug_lua_profiler_test_return(a, 0);
    g_clock = 20100;
    cocos_debug_lua_profiler_test_return(b, 0);
    g_clock = 20110;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("many intervals.wall", frame.lua_wall_ms, 80.0);
    expect_close("many intervals.cpu", frame.lua_cpu_ms, 100.0);
    expect_identity("many intervals", &frame);
}

static void test_frame_outside_excluded(void) {
    lua_State *L = (lua_State *)(uintptr_t)0x60000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *a;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 5000;
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 5010;
    cocos_debug_lua_profiler_frame_begin(6);
    g_clock = 5030;
    cocos_debug_lua_profiler_frame_end(&frame);
    a = find_method(&frame, 1);
    expect_close("outside.wall", frame.lua_wall_ms, 20.0);
    expect_close("outside.carry", frame.lua_outside_ms, 10.0);
    expect_close("outside.cpu", frame.lua_cpu_ms, 20.0);
    expect_identity("outside", &frame);
    if (!a) {
        fprintf(stderr, "[FAIL] outside method missing\n");
        g_failures++;
    } else {
        expect_u32("outside.started", a->calls_started, 0);
        expect_u32("outside.completed", a->calls_completed, 0);
        expect_u32("outside.active", a->active_at_end, 1);
    }
}

static void test_gap_spans_pause_and_frame_boundary(void) {
    lua_State *L = (lua_State *)(uintptr_t)0x66000;
    CocosDebugLuaProfilerFrame frame;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 0;
    cocos_debug_lua_profiler_frame_begin(1);
    cocos_debug_lua_profiler_test_call(L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 10;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("zero-origin.wall", frame.lua_wall_ms, 10);
    g_clock = 15;
    cocos_debug_lua_profiler_pause_accounting();
    g_clock = 18;
    cocos_debug_lua_profiler_pause_accounting();
    g_clock = 22;
    cocos_debug_lua_profiler_resume_accounting();
    g_clock = 30;
    cocos_debug_lua_profiler_resume_accounting();
    g_clock = 40;
    cocos_debug_lua_profiler_frame_begin(2);
    g_clock = 45;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 55;
    cocos_debug_lua_profiler_frame_end(&frame);
    /* Outside: [10,15) + [30,40). Inside: [40,45). */
    expect_close("gap.outside", frame.lua_outside_ms, 15);
    expect_close("gap.cpu", frame.lua_cpu_ms, 5);
    expect_close("gap.wall", frame.lua_wall_ms, 5);
    expect_identity("gap", &frame);
}

static void test_vm_only_parent(int protected_call) {
    lua_State *parent = (lua_State *)(uintptr_t)0x88000;
    lua_State *child = (lua_State *)(uintptr_t)0x89000;
    CocosDebugLuaProfilerFrame frame;
    int token = 0;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(parent);
    cocos_debug_lua_profiler_register_thread(child);
    g_clock = 100;
    cocos_debug_lua_profiler_frame_begin(1);
    if (protected_call)
        token = cocos_debug_lua_profiler_protected_enter(parent);
    else
        cocos_debug_lua_profiler_call_enter(parent);
    g_clock = 110;
    cocos_debug_lua_profiler_resume_enter(child);
    cocos_debug_lua_profiler_test_call(child, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 140;
    cocos_debug_lua_profiler_test_return(child, 0);
    cocos_debug_lua_profiler_resume_leave(child, 0);
    g_clock = 150;
    if (protected_call)
        cocos_debug_lua_profiler_protected_leave(parent, token, 0);
    else
        cocos_debug_lua_profiler_call_leave(parent);
    g_clock = 190;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("vm-parent.script", frame.lua_script_self_ms, 30);
    expect_close("vm-parent.c", frame.lua_c_self_ms, 20);
    expect_close("vm-parent.wall", frame.lua_wall_ms, 50);
    expect_identity("vm-parent", &frame);
}

static void test_resume_does_not_double_count_parent(void) {
    lua_State *parent = (lua_State *)(uintptr_t)0x70000;
    lua_State *child = (lua_State *)(uintptr_t)0x80000;
    CocosDebugLuaProfilerFrame frame;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(parent);
    cocos_debug_lua_profiler_register_thread(child);
    g_clock = 6000;
    cocos_debug_lua_profiler_frame_begin(7);
    cocos_debug_lua_profiler_test_call(
        parent, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 6010;
    cocos_debug_lua_profiler_test_call(
        parent, 3, COCOS_DEBUG_IPC_LUA_METHOD_C, 0);
    g_clock = 6020;
    cocos_debug_lua_profiler_resume_enter(child);
    cocos_debug_lua_profiler_test_call(
        child, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 6050;
    cocos_debug_lua_profiler_test_return(child, 0);
    cocos_debug_lua_profiler_resume_leave(child, 0);
    g_clock = 6060;
    cocos_debug_lua_profiler_test_return(parent, 0);
    g_clock = 6070;
    cocos_debug_lua_profiler_test_return(parent, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("resume-parent.wall", frame.lua_wall_ms, 70.0);
    expect_close("resume-parent.cpu", frame.lua_cpu_ms, 70.0);
    expect_close("resume-parent.script", frame.lua_script_self_ms, 50.0);
    expect_close("resume-parent.c", frame.lua_c_self_ms, 20.0);
    expect_identity("resume-parent", &frame);
}

/* Regression: two root calls in one frame.  The second used to latch the
   first call's leftover logical clock as its start, so its inclusive time
   came out as 0 (now - stale_start underflowed to the clamp). */
static void test_two_root_calls_in_one_frame(void) {
    lua_State *L = (lua_State *)(uintptr_t)0x90000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *a;
    const CocosDebugIpcMethodSample *b;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 7000;
    cocos_debug_lua_profiler_frame_begin(8);
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 7010;
    cocos_debug_lua_profiler_test_return(L, 0);
    cocos_debug_lua_profiler_test_call(
        L, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 7040;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 7050;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("root2.body", frame.body_ms, 50.0);
    expect_close("root2.wall", frame.lua_wall_ms, 40.0);
    expect_close("root2.cpu", frame.lua_cpu_ms, 40.0);
    expect_close("root2.script", frame.lua_script_self_ms, 40.0);
    expect_identity("root2", &frame);
    a = find_method(&frame, 1);
    b = find_method(&frame, 2);
    if (!a || !b) {
        fprintf(stderr, "[FAIL] root2 methods missing\n");
        g_failures++;
        return;
    }
    expect_close("root2.first.inclusive", a->inclusive_ms, 10.0);
    expect_close("root2.first.self", a->self_ms, 10.0);
    expect_close("root2.second.inclusive", b->inclusive_ms, 30.0);
    expect_close("root2.second.self", b->self_ms, 30.0);
    expect_u32("root2.second.completed", b->calls_completed, 1);
}

/* Regression: an error caught by a protected call.  Lua longjmps out of the
   failing chain, so no RET hooks arrive for the frames in between; before the
   fix they stayed on the shadow stack forever and swallowed the attribution
   of everything that ran afterwards. */
static void test_protected_error_unwind(void) {
    lua_State *L = (lua_State *)(uintptr_t)0xa0000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *pcall_method;
    const CocosDebugIpcMethodSample *chain_root;
    const CocosDebugIpcMethodSample *dead_inner;
    const CocosDebugIpcMethodSample *after;
    int tracked;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 8000;
    cocos_debug_lua_profiler_frame_begin(9);
    /* pcall(chunk): the Lua builtin shows up as a C frame. */
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_C, 0);
    g_clock = 8010;
    tracked = cocos_debug_lua_profiler_protected_enter(L);
    if (!tracked) {
        fprintf(stderr, "[FAIL] protected_enter refused\n");
        g_failures++;
        return;
    }
    cocos_debug_lua_profiler_test_call(
        L, 2, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 8030;
    cocos_debug_lua_profiler_test_call(
        L, 3, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 8060;
    /* error() longjmps away: frames 2 and 3 never emit a return hook. */
    cocos_debug_lua_profiler_protected_leave(L, tracked, LUA_ERRRUN);
    g_clock = 8070;
    cocos_debug_lua_profiler_test_return(L, 0); /* pcall returns the error */
    g_clock = 8080;
    /* The caller carries on.  This root call is the real regression check:
       with leaked frames its inclusive collapsed and its self time landed on
       a ghost entry. */
    cocos_debug_lua_profiler_test_call(
        L, 4, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 8100;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 8110;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("unwind.body", frame.body_ms, 110.0);
    expect_close("unwind.wall", frame.lua_wall_ms, 90.0);
    expect_close("unwind.cpu", frame.lua_cpu_ms, 90.0);
    expect_close("unwind.script", frame.lua_script_self_ms, 70.0);
    expect_close("unwind.c", frame.lua_c_self_ms, 20.0);
    expect_identity("unwind", &frame);
    pcall_method = find_method(&frame, 1);
    chain_root = find_method(&frame, 2);
    dead_inner = find_method(&frame, 3);
    after = find_method(&frame, 4);
    if (!pcall_method || !chain_root || !after) {
        fprintf(stderr, "[FAIL] unwind methods missing\n");
        g_failures++;
        return;
    }
    expect_close("unwind.pcall.self", pcall_method->self_ms, 20.0);
    expect_close("unwind.pcall.inclusive", pcall_method->inclusive_ms, 70.0);
    expect_u32("unwind.pcall.completed", pcall_method->calls_completed, 1);
    /* Each dead frame keeps the time it actually ran; we no longer fold
       inner self into the outer method (that mixed C vs Lua). */
    expect_close("unwind.chain.self", chain_root->self_ms, 20.0);
    expect_close("unwind.chain.inclusive", chain_root->inclusive_ms, 50.0);
    expect_u32("unwind.chain.started", chain_root->calls_started, 1);
    expect_u32("unwind.chain.completed", chain_root->calls_completed, 0);
    if (!dead_inner) {
        fprintf(stderr, "[FAIL] unwind inner method missing\n");
        g_failures++;
    } else {
        expect_close("unwind.inner.self", dead_inner->self_ms, 30.0);
        expect_close("unwind.inner.inclusive", dead_inner->inclusive_ms, 30.0);
    }
    expect_close("unwind.after.inclusive", after->inclusive_ms, 20.0);
    expect_close("unwind.after.self", after->self_ms, 20.0);
    expect_u32("unwind.after.completed", after->calls_completed, 1);
}

/* Regression: Lua running in the gap between frame_end and the next
   frame_begin used to be dropped entirely -- the window owns the method
   accumulators, so nothing could be attributed.  It is now kept as a
   thread-level counter, harvested by the frame_begin that has to make room
   for it, and published as lua_outside_ms.  It must stay OUT of lua_cpu
   (sum(method self) == lua_cpu has to keep holding). */
static void test_outside_window_lua(void) {
    lua_State *L = (lua_State *)(uintptr_t)0xb0000;
    CocosDebugLuaProfilerFrame first;
    CocosDebugLuaProfilerFrame second;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 9000;
    cocos_debug_lua_profiler_frame_begin(10);
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 9020;
    /* Still running as the window closes. */
    cocos_debug_lua_profiler_frame_end(&first);
    expect_close("outside.first.cpu", first.lua_cpu_ms, 20.0);
    expect_close("outside.first.outside", first.lua_outside_ms, 0.0);
    expect_identity("outside.first", &first);

    g_clock = 9040;
    /* The Lua run finishes in the gap: 20 ticks with no window open. */
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 9050;
    cocos_debug_lua_profiler_frame_begin(11);
    g_clock = 9060;
    cocos_debug_lua_profiler_frame_end(&second);
    /* The gap Lua is reported, and only reported. */
    expect_close("outside.second.outside", second.lua_outside_ms, 20.0);
    expect_close("outside.second.cpu", second.lua_cpu_ms, 0.0);
    expect_u32("outside.second.methods", second.method_count, 0);
    expect_close("outside.second.body", second.body_ms, 10.0);
    expect_identity("outside.second", &second);
}

static void test_empty_stack_vm_is_c(void) {
    lua_State *L = (lua_State *)(uintptr_t)0xc0000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *lua_fn;
    const CocosDebugIpcMethodSample *vm;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 10000;
    cocos_debug_lua_profiler_frame_begin(12);
    cocos_debug_lua_profiler_call_enter(L);
    g_clock = 10020;
    cocos_debug_lua_profiler_test_call(
        L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock = 10050;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock = 10060;
    cocos_debug_lua_profiler_call_leave(L);
    g_clock = 10070;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("vm.body", frame.body_ms, 70.0);
    expect_close("vm.cpu", frame.lua_cpu_ms, 60.0);
    expect_close("vm.script", frame.lua_script_self_ms, 30.0);
    expect_close("vm.c", frame.lua_c_self_ms, 30.0);
    expect_close("vm.wall", frame.lua_wall_ms, 60.0);
    expect_identity("vm", &frame);
    lua_fn = find_method(&frame, 1);
    vm = find_method(&frame, COCOS_DEBUG_IPC_METHOD_DICT_CAP);
    if (!lua_fn || !vm) {
        fprintf(stderr, "[FAIL] vm methods missing lua=%p vm=%p\n",
                (const void *)lua_fn, (const void *)vm);
        g_failures++;
        return;
    }
    expect_close("vm.lua.self", lua_fn->self_ms, 30.0);
    expect_close("vm.bucket.self", vm->self_ms, 30.0);
    expect_close("vm.bucket.inclusive", vm->inclusive_ms, 30.0);
    expect_u32("vm.bucket.kind", vm->kind, COCOS_DEBUG_IPC_LUA_METHOD_C);
}

static void test_many_methods(void) {
    lua_State *L = (lua_State *)(uintptr_t)0xd0000;
    CocosDebugLuaProfilerFrame frame;
    uint32_t i;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 11000;
    cocos_debug_lua_profiler_frame_begin(13);
    for (i = 1; i <= COCOS_DEBUG_IPC_NAMED_METHOD_CAP; i++) {
        cocos_debug_lua_profiler_test_call(L, i, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
        g_clock++;
        cocos_debug_lua_profiler_test_return(L, 0);
    }
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_u32("many-methods.count", frame.method_count, COCOS_DEBUG_IPC_NAMED_METHOD_CAP);
    expect_u32("many-methods.limited",
               frame.flags & COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED, 0);
    expect_identity("many-methods", &frame);
    /* Reused accumulator slots must not carry totals into the next frame. */
    cocos_debug_lua_profiler_frame_begin(14);
    cocos_debug_lua_profiler_test_call(L, COCOS_DEBUG_IPC_NAMED_METHOD_CAP,
                                      COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock += 3;
    cocos_debug_lua_profiler_test_return(L, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_u32("many-methods.next.count", frame.method_count, 1);
    expect_close("many-methods.next.cpu", frame.lua_cpu_ms, 3);
    expect_identity("many-methods.next", &frame);
}

static void test_method_overflow(void) {
    lua_State *a = (lua_State *)(uintptr_t)0xe0000;
    lua_State *b = (lua_State *)(uintptr_t)0xf0000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *lua, *c, *named;
    uint32_t i;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(a);
    cocos_debug_lua_profiler_register_thread(b);
    g_clock = 25000;
    cocos_debug_lua_profiler_frame_begin(15);
    for (i = 1; i <= COCOS_DEBUG_IPC_NAMED_METHOD_CAP; i++) {
        cocos_debug_lua_profiler_test_call(a, i, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
        g_clock++;
        cocos_debug_lua_profiler_test_return(a, 0);
    }
    cocos_debug_lua_profiler_test_call(b, COCOS_DEBUG_IPC_NAMED_METHOD_CAP + 1,
                                      COCOS_DEBUG_IPC_LUA_METHOD_C, 0);
    g_clock += 7;
    cocos_debug_lua_profiler_test_return(b, 0);
    cocos_debug_lua_profiler_test_call(b, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock += 3;
    cocos_debug_lua_profiler_test_return(b, 0);
    /* Method ID zero represents a call whose name could not be interned. */
    cocos_debug_lua_profiler_test_call(b, 0, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock += 11;
    cocos_debug_lua_profiler_test_return(b, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_u32("overflow.count", frame.method_count, COCOS_DEBUG_IPC_METHOD_CAP);
    expect_u32("overflow.reason", frame.flags & COCOS_DEBUG_IPC_FRAME_METHOD_REASON_MASK,
               COCOS_DEBUG_IPC_FRAME_METHOD_FRAME_FULL);
    expect_identity("overflow", &frame);
    named = find_method(&frame, 1);
    lua = find_method(&frame, COCOS_DEBUG_IPC_METHOD_UNATTRIBUTED_LUA);
    c = find_method(&frame, COCOS_DEBUG_IPC_METHOD_UNATTRIBUTED_C);
    if (!named || !lua || !c) {
        g_failures++;
        return;
    }
    expect_close("overflow.existing self", named->self_ms, 4);
    expect_u32("overflow.existing calls", named->calls_started, 2);
    expect_close("overflow Lua self", lua->self_ms, 11);
    expect_close("overflow C self", c->self_ms, 7);
    expect_u32("overflow no fabricated calls", lua->calls_started + c->calls_started, 0);

    cocos_debug_lua_profiler_frame_begin(16);
    cocos_debug_lua_profiler_test_call(b, 0, COCOS_DEBUG_IPC_LUA_METHOD_C, 0);
    g_clock += 13;
    cocos_debug_lua_profiler_test_return(b, 0);
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_u32("unresolved.count", frame.method_count, 1);
    expect_u32("unresolved.reason", frame.flags & COCOS_DEBUG_IPC_FRAME_METHOD_REASON_MASK,
               COCOS_DEBUG_IPC_FRAME_METHOD_UNRESOLVED);
    expect_identity("unresolved", &frame);
}

static void test_clear_keeps_call_boundaries(void) {
    lua_State *L = (lua_State *)(uintptr_t)0xe0000;
    CocosDebugLuaProfilerFrame frame;
    const CocosDebugIpcMethodSample *method;
    int token;
    reset_profiler();
    cocos_debug_lua_profiler_register_thread(L);
    g_clock = 14000;
    token = cocos_debug_lua_profiler_protected_enter(L);
    cocos_debug_lua_profiler_frame_begin(15);
    cocos_debug_lua_profiler_test_call(L, 1, COCOS_DEBUG_IPC_LUA_METHOD_LUA, 0);
    g_clock += 10;
    cocos_debug_lua_profiler_clear();
    cocos_debug_lua_profiler_frame_begin(16);
    g_clock += 7;
    cocos_debug_lua_profiler_test_return(L, 0);
    g_clock += 3;
    cocos_debug_lua_profiler_protected_leave(L, token, 0);
    g_clock += 5;
    cocos_debug_lua_profiler_frame_end(&frame);
    expect_close("clear.cpu", frame.lua_cpu_ms, 10);
    expect_identity("clear", &frame);
    method = find_method(&frame, 1);
    if (!method) g_failures++;
    else expect_close("clear.inclusive", method->inclusive_ms, 7);
}

int main(void) {
    CocosDebugLuaProfilerApi api;
    memset(&api, 0, sizeof(api));
    api.sethook = fake_sethook;
    api.getinfo = fake_getinfo;
    api.getstack = fake_getstack;
    api.clock_now = fake_clock;
    api.qpc_frequency = 1000;
    if (!cocos_debug_lua_profiler_init(&api)) {
        fprintf(stderr, "[FAIL] profiler init\n");
        return 1;
    }
    test_nested_calls();
    test_lua_and_c_split();
    test_yield_and_cross_frame();
    test_concurrent_union();
    test_many_thread_intervals();
    test_frame_outside_excluded();
    test_gap_spans_pause_and_frame_boundary();
    test_vm_only_parent(0);
    test_vm_only_parent(1);
    test_resume_does_not_double_count_parent();
    test_two_root_calls_in_one_frame();
    test_protected_error_unwind();
    test_outside_window_lua();
    test_empty_stack_vm_is_c();
    test_many_methods();
    test_method_overflow();
    test_clear_keeps_call_boundaries();
    cocos_debug_lua_profiler_shutdown();
    if (g_failures) {
        fprintf(stderr, "[FAIL] %d assertions\n", g_failures);
        return 1;
    }
    printf("[OK] precise Lua profiler core\n");
    return 0;
}
