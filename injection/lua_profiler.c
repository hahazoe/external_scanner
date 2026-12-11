#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "lua_profiler.h"

#define LP_THREAD_HASH_CAP 2048
#define LP_METHOD_META_CAP COCOS_DEBUG_IPC_METHOD_DICT_CAP
#define LP_METHOD_HASH_CAP (LP_METHOD_META_CAP * 2u)
#define LP_LOCAL_ACC_CAP COCOS_DEBUG_IPC_METHOD_DICT_CAP
#define LP_LOCAL_INTERVAL_CAP 4096
#define LP_LOCAL_LINE_CAP 64
#define LP_LINE_HASH_CAP 128
#define LP_PCALL_CAP COCOS_DEBUG_LUA_PROFILER_STACK_CAP

typedef struct LpStackEntry {
    uint32_t method_id;
    uint16_t kind;
    uint16_t flags;
    uint64_t frame_logical_start;
    uint64_t frame_self_qpc;
} LpStackEntry;

typedef struct LpLocalAcc {
    uint32_t method_id;
    uint16_t kind;
    uint16_t flags;
    uint32_t calls_started;
    uint32_t calls_completed;
    uint32_t active_at_end;
    uint64_t self_qpc;
    uint64_t inclusive_qpc;
    uint64_t max_self_qpc;
    uint64_t max_inclusive_qpc;
} LpLocalAcc;

typedef struct LpLineAcc {
    uint32_t source_id;
    uint32_t function_id;
    int32_t line;
    uint32_t samples;
    /* Wall time spent on this line: every slice accounted while this entry
       was the thread's open line.  This is what turns the line view from an
       instruction-count histogram into a time profile, and it is the only
       way a line whose whole cost is a C call (instruction counter frozen)
       ever shows up. */
    uint64_t qpc;
} LpLineAcc;

typedef struct LpInterval {
    uint64_t begin;
    uint64_t end;
} LpInterval;

typedef struct LpThreadStorage {
    LpLocalAcc *accs;
    uint32_t acc_capacity;
    LpInterval intervals[LP_LOCAL_INTERVAL_CAP];
    LpLineAcc lines[LP_LOCAL_LINE_CAP];
    uint16_t line_hash[LP_LINE_HASH_CAP];
    uint16_t acc_slot[LP_LOCAL_ACC_CAP + 1]; /* method_id -> acc index + 1 */
} LpThreadStorage;

typedef struct LpPcallBase {
    uint32_t token;
    int32_t stack_top;
    int32_t overflow_depth;
    int32_t c_api_depth;
} LpPcallBase;

typedef struct LpThread {
    lua_State *L;
    uint32_t id;
    DWORD owner_os_thread;
    int running;
    int resume_depth;
    uint32_t suspended_parent_id;
    /* Set while this thread has yielded the OS thread to a lua_resume child
       so empty-stack C-API depth does not keep attributing the child's time
       to the parent. */
    int paused;
    int stack_top;
    int overflow_depth;
    uint64_t logical_qpc;
    uint64_t last_account_qpc;
    uint64_t busy_start_qpc;
    int busy_open;
    uint64_t script_qpc;
    uint64_t c_qpc;
    /* Nesting of lua_pcall / lua_call / lua_resume on this thread.  Empty
       stack with c_api_depth > 0 is VM overhead and counts as C. */
    int c_api_depth;
    /* Lua time spent while no frame window was open (between frame_end and
       the next frame_begin).  Kept out of script_qpc/c_qpc and out of every
       method accumulator on purpose: the window owns those, and mixing the
       two would break sum(method self) == lua_cpu == script + c. */
    uint64_t outside_qpc;
    uint64_t outside_last_qpc;
    int outside_open;
    /* Thread's currently executing line (index into storage->lines + 1);
       0 when line capture is off or nothing has been sampled yet. */
    uint32_t open_line;
    uint32_t hook_events;
    uint32_t acc_count;
    uint32_t interval_count;
    uint32_t line_count;
    int pcall_depth;
    LpPcallBase pcall_base[LP_PCALL_CAP];
    CRITICAL_SECTION lock;
    int lock_ready;
    LpThreadStorage *storage;
} LpThread;

typedef struct LpMethodMeta {
    uint32_t hash;
    uint32_t method_id;
    uint16_t kind;
    uint16_t flags;
    char key[COCOS_DEBUG_IPC_METHOD_KEY];
} LpMethodMeta;

typedef struct LpFrameState {
    int active;
    uint64_t sequence;
    uint64_t begin_qpc;
    volatile LONG hook_events;
    volatile LONG flags;
} LpFrameState;

static CocosDebugLuaProfilerApi g_api;
static double g_qpc_ms;
static CRITICAL_SECTION g_lock;
static int g_initialized;
static int g_recording;
static int g_line_capture;
static int g_trace_enabled;
static int g_suspend_depth;
static DWORD g_tls_guard = TLS_OUT_OF_INDEXES;
static volatile LONG g_frame_closing;

static LpThread g_threads[COCOS_DEBUG_LUA_PROFILER_THREAD_CAP];
static LpStackEntry g_stacks[COCOS_DEBUG_LUA_PROFILER_THREAD_CAP][COCOS_DEBUG_LUA_PROFILER_STACK_CAP];
static uint16_t g_thread_hash[LP_THREAD_HASH_CAP];
static uint32_t g_thread_count;

static LpMethodMeta g_method_meta[LP_METHOD_META_CAP];
static uint16_t g_method_hash[LP_METHOD_HASH_CAP];
static uint32_t g_method_meta_count;
static LpMethodMeta *g_method_by_id[COCOS_DEBUG_IPC_METHOD_DICT_CAP + 1];

/* Handed out to each protected call so its leave can prove the depth it
   recorded is still the one on top (the shadow stacks can be wiped wholesale
   between enter and leave, e.g. by a viewer restart command). */
static uint32_t g_pcall_token = 1u;
static uint32_t g_vm_method_id;

static LpFrameState g_frame;

/* Outside-window Lua time collected during the gap that led into the frame
   currently being recorded.  frame_begin harvests it, frame_end publishes it:
   the gap after frame N belongs to frame N+1, which is the frame that pays
   for it. */
static uint64_t g_pending_outside_qpc;

/* method_id -> out->methods index + 1, valid during frame_end merge only
   (frame_end holds g_lock). Avoids the O(accs x out_methods) linear merge. */
static uint16_t g_merge_method_slot[COCOS_DEBUG_IPC_METHOD_DICT_CAP + 1];

static void lp_install_thread_hook(lua_State *L, int enable);

static int lp_vm_access_allowed(void) {
    return !g_api.on_owner_thread || g_api.on_owner_thread();
}

static int lp_vm_callback_allowed(lua_State *L) {
    return g_initialized && g_recording && L && lp_vm_access_allowed() &&
           !TlsGetValue(g_tls_guard);
}

static uint64_t lp_now(void) {
    LARGE_INTEGER qpc;
    if (g_api.clock_now)
        return g_api.clock_now(g_api.clock_userdata);
    QueryPerformanceCounter(&qpc);
    return (uint64_t)qpc.QuadPart;
}

static void lp_or_flag(uint32_t bit) {
    LONG old;
    LONG neu;
    do {
        old = InterlockedCompareExchange((LONG *)&g_frame.flags, 0, 0);
        neu = old | (LONG)bit;
        if (neu == old) return;
    } while (InterlockedCompareExchange((LONG *)&g_frame.flags, neu, old) != old);
}

static uint32_t lp_hash_bytes(const char *text) {
    const unsigned char *p = (const unsigned char *)(text ? text : "");
    uint32_t hash = 2166136261u;
    while (*p) {
        hash ^= *p++;
        hash *= 16777619u;
    }
    return hash ? hash : 1u;
}

static uint32_t lp_hash_pointer(const void *p) {
    uintptr_t v = (uintptr_t)p;
    v >>= 3;
    v ^= v >> 16;
    return (uint32_t)(v * 2654435761u);
}

static uint64_t lp_hash_identity(const char *source, const char *name) {
    uint64_t hash = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)(source ? source : "");
    while (*p) hash = (hash ^ *p++) * 1099511628211ULL;
    hash *= 1099511628211ULL;
    p = (const unsigned char *)(name ? name : "");
    while (*p) hash = (hash ^ *p++) * 1099511628211ULL;
    return hash;
}

static int lp_source_is_internal(const char *source) {
    if (!source) return 0;
    return strstr(source, "cocos_debug_performance") != NULL ||
           strstr(source, "inject.lua") != NULL ||
           strstr(source, "lua_hook.lua") != NULL ||
           strstr(source, "bootstrap.lua") != NULL ||
           strstr(source, "COCOS_DEBUG") != NULL;
}

static void lp_teardown_thread(LpThread *thread) {
    if (!thread) return;
    if (thread->lock_ready) {
        DeleteCriticalSection(&thread->lock);
        thread->lock_ready = 0;
    }
    if (thread->storage) free(thread->storage->accs);
    free(thread->storage);
    thread->storage = NULL;
}

static void lp_reset_local_methods(LpThread *thread) {
    uint32_t i;
    for (i = 0; i < thread->acc_count; i++)
        thread->storage->acc_slot[thread->storage->accs[i].method_id] = 0;
    thread->acc_count = 0;
}

static int lp_setup_thread(LpThread *thread) {
    if (!thread) return 0;
    thread->storage = (LpThreadStorage *)malloc(sizeof(LpThreadStorage));
    if (!thread->storage) return 0;
    memset(thread->storage, 0, sizeof(*thread->storage));
    InitializeCriticalSection(&thread->lock);
    thread->lock_ready = 1;
    return 1;
}

static void lp_reset_all_threads(void) {
    uint32_t i;
    for (i = 0; i < g_thread_count; i++)
        lp_teardown_thread(&g_threads[i]);
    memset(g_threads, 0, sizeof(g_threads));
    memset(g_stacks, 0, sizeof(g_stacks));
    memset(g_thread_hash, 0, sizeof(g_thread_hash));
    g_thread_count = 0;
}

static LpThread *lp_find_thread_locked(lua_State *L) {
    uint32_t start;
    uint32_t i;
    if (!L) return NULL;
    start = lp_hash_pointer(L) % LP_THREAD_HASH_CAP;
    for (i = 0; i < LP_THREAD_HASH_CAP; i++) {
        uint32_t slot = (start + i) % LP_THREAD_HASH_CAP;
        uint16_t value = g_thread_hash[slot];
        if (!value) return NULL;
        if (g_threads[value - 1].L == L) return &g_threads[value - 1];
    }
    return NULL;
}

static int lp_track_thread_locked(lua_State *L, uint32_t id) {
    LPVOID guard;
    int result;
    if (!g_api.track_thread) return 1;
    guard = TlsGetValue(g_tls_guard);
    TlsSetValue(g_tls_guard, (LPVOID)1);
    result = g_api.track_thread(L, id);
    TlsSetValue(g_tls_guard, guard);
    return result;
}

static LpThread *lp_add_thread_locked(lua_State *L) {
    LpThread *thread;
    uint32_t start;
    uint32_t i;
    if (!L) return NULL;
    thread = lp_find_thread_locked(L);
    if (thread) {
        /* lua_newthread may reuse an address before the next frame sweep.
           Keep already collected samples, but discard the old VM's stack. */
        if (g_api.thread_alive && !g_api.thread_alive(L, thread->id)) {
            thread->running = thread->paused = thread->resume_depth = 0;
            thread->stack_top = thread->overflow_depth = thread->c_api_depth = 0;
            thread->pcall_depth = 0;
            thread->suspended_parent_id = 0;
            thread->last_account_qpc = 0;
            thread->outside_open = thread->busy_open = 0;
            thread->open_line = 0;
            memset(g_stacks[thread->id - 1], 0, sizeof(g_stacks[0]));
            if (!lp_track_thread_locked(L, thread->id)) return NULL;
            lp_install_thread_hook(L, 1);
        }
        return thread;
    }
    for (i = 0; i < g_thread_count; i++)
        if (!g_threads[i].L) break;
    if (i >= COCOS_DEBUG_LUA_PROFILER_THREAD_CAP) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_THREAD_LIMITED);
        return NULL;
    }
    thread = &g_threads[i];
    {
        uint32_t id = i + 1;
        if (i == g_thread_count) g_thread_count++;
        memset(thread, 0, sizeof(*thread));
        thread->id = id;
    }
    if (!lp_setup_thread(thread)) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_THREAD_LIMITED);
        return NULL;
    }
    thread->L = L;
    if (!lp_track_thread_locked(L, thread->id)) {
        lp_teardown_thread(thread);
        memset(thread, 0, sizeof(*thread));
        return NULL;
    }
    start = lp_hash_pointer(L) % LP_THREAD_HASH_CAP;
    for (i = 0; i < LP_THREAD_HASH_CAP; i++) {
        uint32_t slot = (start + i) % LP_THREAD_HASH_CAP;
        if (!g_thread_hash[slot]) {
            g_thread_hash[slot] = (uint16_t)thread->id;
            /* Existing coroutines are discovered on their first resume/call,
               without walking private GC objects or changing GC behavior. */
            lp_install_thread_hook(L, 1);
            return thread;
        }
    }
    lp_teardown_thread(thread);
    memset(thread, 0, sizeof(*thread));
    lp_or_flag(COCOS_DEBUG_IPC_FRAME_THREAD_LIMITED);
    return NULL;
}

/* Only called between frame windows. Collected coroutines keep neither a
   dangling lua_State pointer nor a permanently occupied profiler slot. */
static uint64_t lp_prune_threads_locked(void) {
    uint32_t i;
    uint64_t outside = 0;
    if (!g_api.thread_alive || !lp_vm_access_allowed()) return 0;
    memset(g_thread_hash, 0, sizeof(g_thread_hash));
    for (i = 0; i < g_thread_count; i++) {
        LpThread *thread = &g_threads[i];
        uint32_t slot;
        if (!thread->L) continue;
        if (!g_api.thread_alive(thread->L, thread->id)) {
            outside += thread->outside_qpc;
            lp_teardown_thread(thread);
            memset(thread, 0, sizeof(*thread));
            memset(g_stacks[i], 0, sizeof(g_stacks[i]));
            continue;
        }
        slot = lp_hash_pointer(thread->L) % LP_THREAD_HASH_CAP;
        while (g_thread_hash[slot]) slot = (slot + 1) % LP_THREAD_HASH_CAP;
        g_thread_hash[slot] = (uint16_t)thread->id;
    }
    while (g_thread_count && !g_threads[g_thread_count - 1].L)
        g_thread_count--;
    return outside;
}

/* An anonymous C function (lua_pushcclosure of a C function Lua never gave a
   name to -- for iterators, `for ... in` generators, and every tolua-bound
   binding reached through a table) is reported as "<anonymous>" no matter who
   called it.  With 600+ hits a frame that single bucket was the largest C
   cost in the profile and completely unactionable, so its key is qualified
   with the calling method id: the cost lands on the Lua function that drove
   it, which is the one you can actually go edit. */
static int lp_is_anonymous_c(lua_Debug *ar) {
    const char *what = ar && ar->what ? ar->what : "Lua";
    if (strcmp(what, "C") != 0) return 0;
    return !ar->name || !ar->name[0] || strcmp(ar->name, "?") == 0;
}

static void lp_make_method_key(lua_Debug *ar, char *out, size_t cap,
                               uint16_t *kind, uint16_t *flags,
                               uint32_t caller_method_id,
                               const void *c_function) {
    const char *source = ar && ar->short_src ? ar->short_src : "?";
    const char *name = ar && ar->name ? ar->name : "<anonymous>";
    const char *what = ar && ar->what ? ar->what : "Lua";
    *flags = lp_source_is_internal(source)
        ? COCOS_DEBUG_IPC_LUA_METHOD_INTERNAL : 0u;
    if (strcmp(what, "C") == 0) {
        *kind = COCOS_DEBUG_IPC_LUA_METHOD_C;
        if (lp_is_anonymous_c(ar) && caller_method_id)
            _snprintf(out, cap, "[C]:<anonymous>@%u#%p", caller_method_id, c_function);
        else
            _snprintf(out, cap, "[C]:%.220s#%p", name, c_function);
        return;
    }
    *kind = strcmp(what, "main") == 0
        ? COCOS_DEBUG_IPC_LUA_METHOD_MAIN : COCOS_DEBUG_IPC_LUA_METHOD_LUA;
    if (source[0] == '@') source++;
    {
        /* short_src and display names can be truncated. Keep the full source
           identity so different long paths/chunks cannot silently coalesce. */
        uint64_t identity = lp_hash_identity(ar ? ar->source : source, name);
        identity ^= (uint32_t)(ar ? ar->lastlinedefined : 0);
        _snprintf(out, cap, "%s:%d:%s:%.128s#%08x%08x",
                  source, ar ? ar->linedefined : 0, what, name,
                  (uint32_t)(identity >> 32), (uint32_t)identity);
    }
}

static uint32_t lp_method_id_locked(lua_Debug *ar, uint16_t *kind,
                                    uint16_t *flags,
                                    uint32_t caller_method_id,
                                    const void *c_function) {
    char key[COCOS_DEBUG_IPC_METHOD_KEY];
    uint32_t hash;
    uint32_t start;
    uint32_t i;
    lp_make_method_key(ar, key, sizeof(key), kind, flags, caller_method_id, c_function);
    key[sizeof(key) - 1] = 0;
    hash = lp_hash_bytes(key);
    start = hash % LP_METHOD_HASH_CAP;
    for (i = 0; i < LP_METHOD_HASH_CAP; i++) {
        uint32_t slot = (start + i) % LP_METHOD_HASH_CAP;
        uint16_t value = g_method_hash[slot];
        if (value) {
            LpMethodMeta *meta = &g_method_meta[value - 1];
            if (meta->hash == hash &&
                strncmp(meta->key, key, sizeof(meta->key)) == 0) {
                *kind = meta->kind;
                *flags = meta->flags;
                return meta->method_id;
            }
            continue;
        }
        if (g_method_meta_count >= LP_METHOD_META_CAP) {
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL);
            return 0;
        }
        {
            LpMethodMeta *meta = &g_method_meta[g_method_meta_count];
            memset(meta, 0, sizeof(*meta));
            meta->hash = hash;
            meta->kind = *kind;
            meta->flags = *flags;
            strncpy(meta->key, key, sizeof(meta->key) - 1);
            meta->method_id = g_api.intern_method
                ? g_api.intern_method(meta->key) : g_method_meta_count + 1;
            if (!meta->method_id ||
                meta->method_id > COCOS_DEBUG_IPC_METHOD_DICT_CAP) {
                lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL);
                return 0;
            }
            g_method_hash[slot] = (uint16_t)(g_method_meta_count + 1);
            g_method_meta_count++;
            g_method_by_id[meta->method_id] = meta;
            return meta->method_id;
        }
    }
    lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL);
    return 0;
}

static uint32_t lp_resolve_method_locked(lua_State *L, lua_Debug *ar,
                                         uint32_t caller_method_id,
                                         uint16_t *kind, uint16_t *flags) {
    const void *c_function = NULL;
    uint32_t id = g_api.lookup_function
        ? g_api.lookup_function(L, ar, caller_method_id, &c_function) : 0;
    if (id && id <= COCOS_DEBUG_IPC_METHOD_DICT_CAP && g_method_by_id[id]) {
        *kind = g_method_by_id[id]->kind;
        *flags = g_method_by_id[id]->flags;
        return id;
    }
    if (!g_api.getinfo(L, "nS", ar)) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_UNRESOLVED);
        return 0;
    }
    id = lp_method_id_locked(ar, kind, flags, caller_method_id, c_function);
    if (id && g_api.cache_function) {
        LPVOID guard = TlsGetValue(g_tls_guard);
        TlsSetValue(g_tls_guard, (LPVOID)1);
        g_api.cache_function(L, ar, id,
                             lp_is_anonymous_c(ar) ? caller_method_id + 1 : 0);
        TlsSetValue(g_tls_guard, guard);
    }
    return id;
}

static uint32_t lp_intern_key_locked(const char *key_in, uint16_t kind,
                                     uint16_t flags) {
    char key[COCOS_DEBUG_IPC_METHOD_KEY];
    uint32_t hash;
    uint32_t start;
    uint32_t i;
    if (!key_in || !key_in[0]) return 0;
    strncpy(key, key_in, sizeof(key) - 1);
    key[sizeof(key) - 1] = 0;
    hash = lp_hash_bytes(key);
    start = hash % LP_METHOD_HASH_CAP;
    for (i = 0; i < LP_METHOD_HASH_CAP; i++) {
        uint32_t slot = (start + i) % LP_METHOD_HASH_CAP;
        uint16_t value = g_method_hash[slot];
        if (value) {
            LpMethodMeta *meta = &g_method_meta[value - 1];
            if (meta->hash == hash &&
                strncmp(meta->key, key, sizeof(meta->key)) == 0)
                return meta->method_id;
            continue;
        }
        if (g_method_meta_count >= LP_METHOD_META_CAP) {
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL);
            return 0;
        }
        {
            LpMethodMeta *meta = &g_method_meta[g_method_meta_count];
            memset(meta, 0, sizeof(*meta));
            meta->hash = hash;
            meta->kind = kind;
            meta->flags = flags;
            strncpy(meta->key, key, sizeof(meta->key) - 1);
            meta->method_id = g_api.intern_method
                ? g_api.intern_method(meta->key) : g_method_meta_count + 1;
            if (!meta->method_id ||
                meta->method_id > COCOS_DEBUG_IPC_METHOD_DICT_CAP) {
                lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL);
                return 0;
            }
            g_method_hash[slot] = (uint16_t)(g_method_meta_count + 1);
            g_method_meta_count++;
            g_method_by_id[meta->method_id] = meta;
            return meta->method_id;
        }
    }
    lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_DICT_FULL);
    return 0;
}

static uint32_t lp_vm_method_id_locked(void) {
    if (g_vm_method_id) return g_vm_method_id;
    /* Core tests pass method ids explicitly and have no intern callback.
       Keep the VM bucket off that id space. */
    if (g_api.intern_method) {
        g_vm_method_id = lp_intern_key_locked(
            "[C]:<vm>", COCOS_DEBUG_IPC_LUA_METHOD_C, 0);
        return g_vm_method_id;
    }
    g_vm_method_id = COCOS_DEBUG_IPC_METHOD_DICT_CAP;
    return g_vm_method_id;
}

static LpLocalAcc *lp_touch_local(LpThread *thread, uint32_t method_id,
                                  uint16_t kind, uint16_t flags) {
    uint16_t value;
    LpLocalAcc *acc;
    if (!thread || !thread->storage || !method_id) return NULL;
    if (method_id > LP_LOCAL_ACC_CAP) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_UNRESOLVED);
        return NULL;
    }
    value = thread->storage->acc_slot[method_id];
    if (value) return &thread->storage->accs[value - 1];
    if (thread->acc_count == thread->storage->acc_capacity) {
        uint32_t capacity = thread->storage->acc_capacity
            ? thread->storage->acc_capacity * 2 : 64;
        LpLocalAcc *grown;
        if (capacity > LP_LOCAL_ACC_CAP) capacity = LP_LOCAL_ACC_CAP;
        grown = (LpLocalAcc *)realloc(thread->storage->accs,
                                      capacity * sizeof(*grown));
        if (!grown) {
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_STORAGE_FAILED);
            return NULL;
        }
        thread->storage->accs = grown;
        thread->storage->acc_capacity = capacity;
    }
    acc = &thread->storage->accs[thread->acc_count++];
    memset(acc, 0, sizeof(*acc));
    acc->method_id = method_id;
    acc->kind = kind;
    acc->flags = flags;
    thread->storage->acc_slot[method_id] = (uint16_t)thread->acc_count;
    return acc;
}

static void lp_settle_entry_locked(LpThread *thread, LpStackEntry *entry,
                                   int completed) {
    LpLocalAcc *acc;
    uint64_t inclusive;
    if (!g_frame.active) return;
    inclusive = thread->logical_qpc - entry->frame_logical_start;
    acc = lp_touch_local(thread, entry->method_id, entry->kind, entry->flags);
    if (!acc) return;
    acc->inclusive_qpc += inclusive;
    if (inclusive > acc->max_inclusive_qpc) acc->max_inclusive_qpc = inclusive;
    if (entry->frame_self_qpc > acc->max_self_qpc)
        acc->max_self_qpc = entry->frame_self_qpc;
    if (completed) acc->calls_completed++;
}

/* Discard shadow frames Lua has already dropped without emitting RET hooks.
   Frames can only ever pile up on top of the real ones, so truncating to the
   depth recorded at the protected-call boundary restores exact alignment.

   Each slice stays on the method that owned the stack top when it was
   accounted -- including C vs Lua kind -- so script/c totals still match
   the method table after an error unwind. */
static void lp_drop_frames_locked(LpThread *thread, int target_top) {
    int old_top;
    if (!thread) return;
    if (target_top < 0) target_top = 0;
    old_top = thread->stack_top;
    if (target_top >= old_top) return;
    {
        int i;
        for (i = target_top; i < old_top; i++)
            lp_settle_entry_locked(thread, &g_stacks[thread->id - 1][i], 0);
    }
    memset(&g_stacks[thread->id - 1][target_top], 0,
           (size_t)(old_top - target_top) * sizeof(LpStackEntry));
    thread->stack_top = target_top;
}

static void lp_rebuild_stack_locked(LpThread *thread) {
    lua_Debug frames[COCOS_DEBUG_LUA_PROFILER_STACK_CAP];
    int count = 0;
    int level;
    if (!thread || !g_api.getstack || !g_api.getinfo ||
        thread->stack_top > 0 || thread->overflow_depth > 0)
        return;
    while (count < COCOS_DEBUG_LUA_PROFILER_STACK_CAP &&
           g_api.getstack(thread->L, count, &frames[count]))
        count++;
    if (count == COCOS_DEBUG_LUA_PROFILER_STACK_CAP) {
        lua_Debug extra;
        if (g_api.getstack(thread->L, count, &extra))
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_STACK_LIMITED);
    }
    uint32_t caller_method_id = 0;
    for (level = count - 1; level >= 0; level--) {
        uint16_t kind = COCOS_DEBUG_IPC_LUA_METHOD_LUA;
        uint16_t flags = 0;
        uint32_t method_id = 0;
        LpStackEntry *entry;
        method_id = lp_resolve_method_locked(thread->L, &frames[level],
                                             caller_method_id, &kind, &flags);
        /* Outermost first, so the frame just built is the caller of the next
           one -- which is what an anonymous C entry needs to be split by. */
        caller_method_id = method_id;
        entry = &g_stacks[thread->id - 1][thread->stack_top++];
        memset(entry, 0, sizeof(*entry));
        entry->method_id = method_id;
        entry->kind = kind;
        entry->flags = flags;
        entry->frame_logical_start = thread->logical_qpc;
    }
}

static void lp_append_local_interval(LpThread *thread, uint64_t begin, uint64_t end) {
    LpInterval *interval;
    if (!g_frame.active || !thread || !thread->storage || end <= begin) return;
    if (begin < g_frame.begin_qpc) begin = g_frame.begin_qpc;
    if (end <= begin) return;
    if (thread->interval_count > 0) {
        LpInterval *last = &thread->storage->intervals[thread->interval_count - 1];
        if (begin <= last->end) {
            if (end > last->end) last->end = end;
            return;
        }
    }
    if (thread->interval_count >= LP_LOCAL_INTERVAL_CAP) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_INTERVAL_LIMITED);
        return;
    }
    interval = &thread->storage->intervals[thread->interval_count++];
    interval->begin = begin;
    interval->end = end;
}

static LpStackEntry *lp_top_entry(LpThread *thread) {
    if (!thread || thread->stack_top <= 0 ||
        thread->stack_top > COCOS_DEBUG_LUA_PROFILER_STACK_CAP)
        return NULL;
    return &g_stacks[thread->id - 1][thread->stack_top - 1];
}

static int lp_thread_in_lua(const LpThread *thread) {
    return thread && !thread->paused &&
           (thread->running || thread->c_api_depth > 0);
}

static LpLocalAcc *lp_add_self_locked(LpThread *thread, uint32_t method_id,
                               uint16_t kind, uint16_t flags, uint64_t delta) {
    LpLocalAcc *acc;
    if (!thread || !delta) return NULL;
    if (kind == COCOS_DEBUG_IPC_LUA_METHOD_C)
        thread->c_qpc += delta;
    else
        thread->script_qpc += delta;
    acc = lp_touch_local(thread, method_id, kind, flags);
    if (acc)
        acc->self_qpc += delta;
    return acc;
}

static void lp_account_until_locked(LpThread *thread, uint64_t now) {
    uint64_t start;
    uint64_t delta;
    LpStackEntry *top;
    if (g_suspend_depth > 0 || !thread) return;
    if (!g_frame.active) {
        if (!thread->outside_open) return;
        start = thread->outside_last_qpc;
        if (now > start) {
            thread->outside_qpc += now - start;
            thread->outside_last_qpc = now;
        }
        return;
    }
    if (!lp_thread_in_lua(thread)) return;
    start = thread->last_account_qpc
        ? thread->last_account_qpc : g_frame.begin_qpc;
    if (now <= start) return;
    delta = now - start;
    thread->last_account_qpc = now;
    thread->logical_qpc += delta;
    if (thread->open_line && thread->storage &&
        thread->open_line <= LP_LOCAL_LINE_CAP)
        thread->storage->lines[thread->open_line - 1].qpc += delta;
    top = lp_top_entry(thread);
    if (top) {
        top->frame_self_qpc += delta;
        lp_add_self_locked(thread, top->method_id, top->kind, top->flags,
                           delta);
        return;
    }
    if (thread->c_api_depth > 0) {
        LpLocalAcc *acc = lp_add_self_locked(thread, g_vm_method_id,
                                             COCOS_DEBUG_IPC_LUA_METHOD_C, 0, delta);
        if (acc) {
            /* VM is a synthetic bucket with no nested calls of its own. */
            acc->inclusive_qpc += delta;
            if (delta > acc->max_self_qpc) acc->max_self_qpc = delta;
            if (delta > acc->max_inclusive_qpc) acc->max_inclusive_qpc = delta;
        }
        return;
    }
    lp_or_flag(COCOS_DEBUG_IPC_FRAME_STACK_DESYNC);
}

static void lp_sync_busy_locked(LpThread *thread, uint64_t now) {
    int should;
    if (!thread) return;
    should = g_frame.active && g_suspend_depth <= 0 &&
             lp_thread_in_lua(thread);
    if (should) {
        if (!thread->busy_open) {
            thread->busy_start_qpc = now;
            thread->busy_open = 1;
        }
        return;
    }
    if (!thread->busy_open) return;
    lp_append_local_interval(thread, thread->busy_start_qpc, now);
    thread->busy_start_qpc = 0;
    thread->busy_open = 0;
}

static void lp_arm_account_locked(LpThread *thread, uint64_t now) {
    int active;
    if (!thread) return;
    active = lp_thread_in_lua(thread) && g_suspend_depth == 0;
    thread->last_account_qpc = (active && g_frame.active) ? now : 0;
    thread->outside_open = active && !g_frame.active;
    if (thread->outside_open) thread->outside_last_qpc = now;
    lp_sync_busy_locked(thread, now);
}

static void lp_emit_locked(uint8_t type, LpThread *thread,
                           uint32_t method_id, int depth, uint64_t qpc) {
    CocosDebugIpcLuaEvent event;
    if (!g_trace_enabled || !g_api.emit_event) return;
    memset(&event, 0, sizeof(event));
    event.qpc = qpc;
    event.frame_sequence = g_frame.active ? g_frame.sequence : 0;
    event.lua_thread_id = thread ? thread->id : 0;
    event.os_thread_id = GetCurrentThreadId();
    event.method_id = method_id;
    event.depth = (int16_t)(depth > 32767 ? 32767 : depth);
    event.type = type;
    g_api.emit_event(&event);
}

static uint32_t lp_line_hash(uint32_t source_id, uint32_t function_id, int32_t line) {
    uint32_t hash = source_id * 16777619u;
    hash ^= function_id;
    hash *= 16777619u;
    hash ^= (uint32_t)line;
    return hash ? hash : 1u;
}

static void lp_sample_line_local(lua_State *L, lua_Debug *ar, LpThread *thread) {
    const char *source;
    uint32_t source_id;
    uint32_t function_id = 0;
    uint32_t start;
    uint32_t i;
    LpStackEntry *top;
    if (!g_line_capture || !thread || !thread->storage || !g_api.getinfo ||
        !g_api.getinfo(L, "Sl", ar))
        return;
    if (!ar->what ||
        (strcmp(ar->what, "Lua") != 0 && strcmp(ar->what, "main") != 0) ||
        ar->currentline <= 0)
        return;
    source = ar->source && ar->source[0] ? ar->source : ar->short_src;
    if (!source || !source[0] || lp_source_is_internal(source)) return;
    /* Intern the short display source, not the complete loadstring text. */
    {
        char source_key[COCOS_DEBUG_IPC_METHOD_KEY];
        _snprintf(source_key, sizeof(source_key), "@src:%s",
                  ar->short_src[0] ? ar->short_src : source);
        source_key[sizeof(source_key) - 1] = 0;
        source_id = g_api.intern_method ? g_api.intern_method(source_key) : 0;
    }
    if (!source_id) {
        thread->open_line = 0;
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_LINE_LIMITED);
        return;
    }
    top = lp_top_entry(thread);
    if (top) function_id = top->method_id;
    start = lp_line_hash(source_id, function_id, ar->currentline) % LP_LINE_HASH_CAP;
    for (i = 0; i < LP_LINE_HASH_CAP; i++) {
        uint32_t slot = (start + i) % LP_LINE_HASH_CAP;
        uint16_t value = thread->storage->line_hash[slot];
        LpLineAcc *line;
        if (!value) break;
        line = &thread->storage->lines[value - 1];
        if (line->source_id == source_id &&
            line->function_id == function_id &&
            line->line == ar->currentline) {
            line->samples++;
            /* From here until the next hook event, wall time belongs to this
               line.  This is what makes a line that spends its whole slice
               inside a C call show up at all: the instruction counter never
               ticks there, but the clock does. */
            thread->open_line = value;
            return;
        }
    }
    if (thread->line_count >= LP_LOCAL_LINE_CAP) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_LINE_LIMITED);
        return;
    }
    thread->storage->lines[thread->line_count].source_id = source_id;
    thread->storage->lines[thread->line_count].function_id = function_id;
    thread->storage->lines[thread->line_count].line = ar->currentline;
    thread->storage->lines[thread->line_count].samples = 1;
    thread->storage->lines[thread->line_count].qpc = 0;
    for (i = 0; i < LP_LINE_HASH_CAP; i++) {
        uint32_t slot = (start + i) % LP_LINE_HASH_CAP;
        if (!thread->storage->line_hash[slot]) {
            thread->storage->line_hash[slot] = (uint16_t)(thread->line_count + 1);
            break;
        }
    }
    thread->open_line = thread->line_count + 1;
    thread->line_count++;
    lp_or_flag(COCOS_DEBUG_IPC_FRAME_LINE_CAPTURED);
}

static void lp_profile_hook(lua_State *L, lua_Debug *ar) {
    uint64_t entry_qpc;
    uint64_t exit_qpc;
    DWORD os_thread;
    LpThread *thread;
    LpStackEntry *entry;
    LpLocalAcc *acc;
    uint32_t event_method = 0;
    uint16_t kind = COCOS_DEBUG_IPC_LUA_METHOD_LUA;
    uint16_t flags = 0;
    int is_call;

    if (!ar || !lp_vm_callback_allowed(L)) return;
    TlsSetValue(g_tls_guard, (LPVOID)1);

    entry_qpc = lp_now();
    is_call = (g_suspend_depth <= 0 && ar->event == LUA_HOOKCALL);
    os_thread = GetCurrentThreadId();

    EnterCriticalSection(&g_lock);
    thread = g_recording ? lp_find_thread_locked(L) : NULL;
    if (!thread && g_recording) thread = lp_add_thread_locked(L);
    if (!thread) {
        LeaveCriticalSection(&g_lock);
        TlsSetValue(g_tls_guard, NULL);
        return;
    }
    EnterCriticalSection(&thread->lock);
    if (is_call) {
        /* Qualify an anonymous C callee with whoever is calling it, so the
           cost lands on the Lua function that drove it. */
        uint32_t caller_method_id = 0;
        LpStackEntry *caller_top = lp_top_entry(thread);
        if (caller_top) caller_method_id = caller_top->method_id;
        event_method = lp_resolve_method_locked(L, ar, caller_method_id,
                                                &kind, &flags);
    }
    if (thread->running && thread->owner_os_thread &&
        thread->owner_os_thread != os_thread)
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_STATE_CONCURRENT);
    thread->owner_os_thread = os_thread;
    lp_account_until_locked(thread, entry_qpc);
    if (g_frame.active) {
        thread->hook_events++;
        InterlockedIncrement(&g_frame.hook_events);
    }

    if (is_call) {
        /* One monotonic logical clock per frame, shared by every root call. */
        if (thread->stack_top < COCOS_DEBUG_LUA_PROFILER_STACK_CAP) {
            entry = &g_stacks[thread->id - 1][thread->stack_top++];
            memset(entry, 0, sizeof(*entry));
            entry->method_id = event_method;
            entry->kind = kind;
            entry->flags = flags;
            entry->frame_logical_start = thread->logical_qpc;
            if (g_frame.active) {
                acc = lp_touch_local(thread, event_method, kind, flags);
                if (acc) acc->calls_started++;
            }
        } else {
            thread->overflow_depth++;
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_STACK_LIMITED);
        }
        thread->running = 1;
        lp_emit_locked(COCOS_DEBUG_IPC_LUA_EVENT_CALL, thread, event_method,
                       thread->stack_top + thread->overflow_depth, entry_qpc);
    } else if (g_suspend_depth <= 0 &&
               (ar->event == LUA_HOOKRET ||
                ar->event == LUA_HOOKTAILRET)) {
        if (thread->overflow_depth > 0) {
            thread->overflow_depth--;
        } else if (thread->stack_top > 0) {
            entry = &g_stacks[thread->id - 1][thread->stack_top - 1];
            event_method = entry->method_id;
            lp_settle_entry_locked(thread, entry, 1);
            memset(entry, 0, sizeof(*entry));
            thread->stack_top--;
        } else {
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_STACK_DESYNC);
        }
        lp_emit_locked(ar->event == LUA_HOOKTAILRET
                           ? COCOS_DEBUG_IPC_LUA_EVENT_TAIL_RETURN
                           : COCOS_DEBUG_IPC_LUA_EVENT_RETURN,
                       thread, event_method,
                       thread->stack_top + thread->overflow_depth, entry_qpc);
        if (thread->stack_top <= 0 && thread->overflow_depth <= 0)
            thread->running = 0;
    } else if (g_suspend_depth <= 0 &&
               (ar->event == LUA_HOOKCOUNT || ar->event == LUA_HOOKLINE)) {
        lp_sample_line_local(L, ar, thread);
    }

    /* Arm after the hook work so profiler bookkeeping is not charged to the
       next Lua method slice. */
    exit_qpc = lp_now();
    lp_arm_account_locked(thread, exit_qpc);
    LeaveCriticalSection(&thread->lock);
    LeaveCriticalSection(&g_lock);
    TlsSetValue(g_tls_guard, NULL);
}

static void lp_install_thread_hook(lua_State *L, int enable) {
    int mask;
    int count;
    if (!L || !g_api.sethook) return;
    if (!enable) {
        g_api.sethook(L, NULL, 0, 0);
        return;
    }
    mask = LUA_MASKCALL | LUA_MASKRET;
    count = 0;
    if (g_line_capture) {
        mask |= LUA_MASKCOUNT;
        count = COCOS_DEBUG_LUA_PROFILER_LINE_COUNT;
    }
    g_api.sethook(L, lp_profile_hook, mask, count);
}

static uint64_t lp_union_thread_intervals(uint64_t frame_end) {
    uint32_t index[COCOS_DEBUG_LUA_PROFILER_THREAD_CAP];
    uint32_t heap[COCOS_DEBUG_LUA_PROFILER_THREAD_CAP];
    uint32_t heap_size = 0;
    uint64_t total = 0;
    uint64_t begin = 0;
    uint64_t end = 0;
    uint32_t i;
    if (!g_thread_count) return 0;
    memset(index, 0, g_thread_count * sizeof(uint32_t));
    for (i = 0; i < g_thread_count; i++) {
        uint32_t pos;
        if (!g_threads[i].storage || !g_threads[i].interval_count) continue;
        pos = heap_size++;
        while (pos > 0) {
            uint32_t parent = (pos - 1) / 2;
            if (g_threads[heap[parent]].storage->intervals[index[heap[parent]]].begin
                <= g_threads[i].storage->intervals[0].begin) break;
            heap[pos] = heap[parent];
            pos = parent;
        }
        heap[pos] = i;
    }
    while (heap_size > 0) {
        uint32_t best = heap[0];
        LpThread *thread = &g_threads[best];
        LpInterval *current = &thread->storage->intervals[index[best]];
        uint64_t current_begin = current->begin;
        uint64_t current_end = current->end > frame_end ? frame_end : current->end;
        uint32_t pos = 0;

        index[best]++;
        if (index[best] == thread->interval_count)
            heap[0] = heap[--heap_size];
        while (pos < heap_size) {
            uint32_t child = pos * 2 + 1;
            uint32_t item = heap[pos];
            if (child >= heap_size) break;
            if (child + 1 < heap_size &&
                g_threads[heap[child + 1]].storage->intervals[index[heap[child + 1]]].begin <
                g_threads[heap[child]].storage->intervals[index[heap[child]]].begin)
                child++;
            if (g_threads[item].storage->intervals[index[item]].begin <=
                g_threads[heap[child]].storage->intervals[index[heap[child]]].begin)
                break;
            heap[pos] = heap[child];
            heap[child] = item;
            pos = child;
        }
        if (current_end <= current_begin) continue;
        if (begin == end) {
            begin = current_begin;
            end = current_end;
        } else if (current_begin <= end) {
            if (current_end > end) end = current_end;
        } else {
            total += end - begin;
            begin = current_begin;
            end = current_end;
        }
    }
    total += end - begin;
    return total;
}

static double lp_qpc_to_ms(uint64_t value) {
    return (double)value * g_qpc_ms;
}

static int lp_merge_method(CocosDebugLuaProfilerFrame *out, const LpLocalAcc *src) {
    CocosDebugIpcMethodSample *dst;
    uint32_t slot = g_merge_method_slot[src->method_id];
    float max_self, max_inclusive;
    if (slot) {
        dst = &out->methods[slot - 1];
    } else {
        if (out->method_count >= COCOS_DEBUG_IPC_NAMED_METHOD_CAP) {
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_FRAME_FULL);
            return 0;
        }
        dst = &out->methods[out->method_count++];
        memset(dst, 0, sizeof(*dst));
        dst->method_id = src->method_id;
        dst->kind = src->kind;
        dst->flags = src->flags;
        g_merge_method_slot[src->method_id] = (uint16_t)out->method_count;
    }
    dst->self_ms += (float)lp_qpc_to_ms(src->self_qpc);
    dst->inclusive_ms += (float)lp_qpc_to_ms(src->inclusive_qpc);
    max_self = (float)lp_qpc_to_ms(src->max_self_qpc);
    max_inclusive = (float)lp_qpc_to_ms(src->max_inclusive_qpc);
    if (max_self > dst->max_self_ms) dst->max_self_ms = max_self;
    if (max_inclusive > dst->max_inclusive_ms) dst->max_inclusive_ms = max_inclusive;
    dst->calls_started += src->calls_started;
    dst->calls_completed += src->calls_completed;
    dst->active_at_end += src->active_at_end;
    return 1;
}

static void lp_append_unattributed(CocosDebugLuaProfilerFrame *out, uint32_t id,
                                   uint16_t kind, uint64_t qpc) {
    CocosDebugIpcMethodSample *dst;
    if (!qpc) return;
    dst = &out->methods[out->method_count++];
    memset(dst, 0, sizeof(*dst));
    dst->method_id = id;
    dst->kind = kind;
    dst->self_ms = dst->inclusive_ms = (float)lp_qpc_to_ms(qpc);
}

static void lp_merge_line(CocosDebugLuaProfilerFrame *out, const LpLineAcc *src) {
    uint32_t i;
    if (!out || !src) return;
    for (i = 0; i < out->line_count; i++) {
        if (out->lines[i].source_id == src->source_id &&
            out->lines[i].function_id == src->function_id &&
            out->lines[i].line == src->line) {
            out->lines[i].samples += src->samples;
            out->lines[i].qpc += src->qpc;
            return;
        }
    }
    if (out->line_count >= COCOS_DEBUG_IPC_LINE_CAP) {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_LINE_LIMITED);
        return;
    }
    out->lines[out->line_count].source_id = src->source_id;
    out->lines[out->line_count].function_id = src->function_id;
    out->lines[out->line_count].line = src->line;
    out->lines[out->line_count].samples = src->samples;
    out->lines[out->line_count].qpc = src->qpc;
    out->line_count++;
}

int cocos_debug_lua_profiler_init(const CocosDebugLuaProfilerApi *api) {
    if (!api || !api->sethook || !api->getinfo || !api->getstack) return 0;
    if (!!api->track_thread != !!api->thread_alive) return 0;
    if (g_initialized) return 1;
    memset(&g_api, 0, sizeof(g_api));
    g_api = *api;
    if (api->qpc_frequency) {
        g_qpc_ms = 1000.0 / (double)api->qpc_frequency;
    } else {
        LARGE_INTEGER frequency;
        g_qpc_ms = QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0
            ? 1000.0 / (double)frequency.QuadPart : 0.0;
    }
    InitializeCriticalSection(&g_lock);
    g_tls_guard = TlsAlloc();
    if (g_tls_guard == TLS_OUT_OF_INDEXES) {
        DeleteCriticalSection(&g_lock);
        memset(&g_api, 0, sizeof(g_api));
        return 0;
    }
    g_initialized = 1;
    return 1;
}

void cocos_debug_lua_profiler_shutdown(void) {
    if (!g_initialized) return;
    cocos_debug_lua_profiler_stop();
    EnterCriticalSection(&g_lock);
    lp_reset_all_threads();
    g_vm_method_id = 0;
    memset(g_method_meta, 0, sizeof(g_method_meta));
    memset(g_method_hash, 0, sizeof(g_method_hash));
    memset(g_method_by_id, 0, sizeof(g_method_by_id));
    g_method_meta_count = 0;
    LeaveCriticalSection(&g_lock);
    if (g_tls_guard != TLS_OUT_OF_INDEXES) {
        TlsFree(g_tls_guard);
        g_tls_guard = TLS_OUT_OF_INDEXES;
    }
    DeleteCriticalSection(&g_lock);
    memset(&g_api, 0, sizeof(g_api));
    g_initialized = 0;
}

void cocos_debug_lua_profiler_clear(void) {
    uint32_t i;
    if (!g_initialized) return;
    EnterCriticalSection(&g_lock);
    memset(&g_frame, 0, sizeof(g_frame));
    g_pending_outside_qpc = 0;
    for (i = 0; i < g_thread_count; i++) {
        LpThread *thread = &g_threads[i];
        int si;
        if (!thread->L) continue;
        EnterCriticalSection(&thread->lock);
        thread->logical_qpc = 0;
        thread->last_account_qpc = 0;
        thread->busy_start_qpc = 0;
        thread->busy_open = 0;
        thread->script_qpc = 0;
        thread->c_qpc = 0;
        thread->outside_qpc = 0;
        thread->outside_open = 0;
        thread->outside_last_qpc = 0;
        thread->open_line = 0;
        thread->hook_events = 0;
        lp_reset_local_methods(thread);
        thread->interval_count = 0;
        thread->line_count = 0;
        if (thread->storage) {
            memset(thread->storage->line_hash, 0, sizeof(thread->storage->line_hash));
        }
        for (si = 0; si < thread->stack_top; si++) {
            g_stacks[i][si].frame_logical_start = 0;
            g_stacks[i][si].frame_self_qpc = 0;
        }
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_start(void) {
    if (!g_initialized || g_recording) return;
    EnterCriticalSection(&g_lock);
    lp_reset_all_threads();
    memset(&g_frame, 0, sizeof(g_frame));
    g_pending_outside_qpc = 0;
    g_suspend_depth = 0;
    g_recording = 1;
    lp_vm_method_id_locked();
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_stop(void) {
    uint32_t i;
    if (!g_initialized || !g_recording) return;
    EnterCriticalSection(&g_lock);
    g_recording = 0;
    g_frame.active = 0;
    if (lp_vm_access_allowed()) {
        lp_prune_threads_locked();
        for (i = 0; i < g_thread_count; i++)
            lp_install_thread_hook(g_threads[i].L, 0);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_register_thread(lua_State *L) {
    LpThread *thread;
    if (!lp_vm_callback_allowed(L)) return;
    EnterCriticalSection(&g_lock);
    thread = lp_add_thread_locked(L);
    if (thread && g_recording) {
        EnterCriticalSection(&thread->lock);
        lp_rebuild_stack_locked(thread);
        lp_install_thread_hook(L, 1);
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_resume_enter(lua_State *L) {
    uint64_t trace_qpc;
    uint64_t start_qpc;
    LpThread *thread;
    DWORD os_thread;
    if (!lp_vm_callback_allowed(L)) return;
    trace_qpc = lp_now();
    os_thread = GetCurrentThreadId();
    EnterCriticalSection(&g_lock);
    thread = lp_add_thread_locked(L);
    if (thread) {
        uint32_t i;
        LpThread *parent = NULL;
        for (i = 0; i < g_thread_count; i++) {
            LpThread *candidate = &g_threads[i];
            if (candidate->L && candidate != thread && lp_thread_in_lua(candidate) &&
                candidate->owner_os_thread == os_thread) {
                parent = candidate;
                break;
            }
        }
        if (parent) {
            EnterCriticalSection(&parent->lock);
            lp_account_until_locked(parent, trace_qpc);
            parent->paused = 1;
            lp_arm_account_locked(parent, trace_qpc);
            LeaveCriticalSection(&parent->lock);
            thread->suspended_parent_id = parent->id;
        } else {
            thread->suspended_parent_id = 0;
        }
        EnterCriticalSection(&thread->lock);
        lp_rebuild_stack_locked(thread);
        if (thread->running && thread->owner_os_thread &&
            thread->owner_os_thread != os_thread)
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_STATE_CONCURRENT);
        thread->owner_os_thread = os_thread;
        thread->resume_depth++;
        thread->c_api_depth++;
        thread->paused = 0;
        lp_emit_locked(COCOS_DEBUG_IPC_LUA_EVENT_RESUME, thread, 0,
                       thread->stack_top + thread->overflow_depth, trace_qpc);
        start_qpc = lp_now();
        thread->running = 1;
        lp_arm_account_locked(thread, start_qpc);
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_resume_leave(lua_State *L, int status) {
    uint64_t now;
    LpThread *thread;
    if (!lp_vm_callback_allowed(L)) return;
    now = lp_now();
    EnterCriticalSection(&g_lock);
    thread = lp_find_thread_locked(L);
    if (thread) {
        LpThread *parent = NULL;
        uint64_t restart_qpc;
        EnterCriticalSection(&thread->lock);
        lp_account_until_locked(thread, now);
        if (thread->resume_depth > 0) thread->resume_depth--;
        if (thread->c_api_depth > 0) thread->c_api_depth--;
        thread->running = 0;
        thread->paused = 1;
        /* A coroutine that comes back with an error is dead: Lua unwound
           every frame in it without emitting RET hooks, and it can never be
           resumed again.  Clear the leftovers so the thread is not left
           permanently holding a stack it will never pop. */
        if (status != 0 && status != LUA_YIELD) {
            lp_drop_frames_locked(thread, 0);
            thread->overflow_depth = 0;
        }
        lp_emit_locked(COCOS_DEBUG_IPC_LUA_EVENT_SUSPEND, thread, 0,
                       thread->stack_top + thread->overflow_depth, now);
        lp_arm_account_locked(thread, now);
        LeaveCriticalSection(&thread->lock);
        if (thread->suspended_parent_id > 0 &&
            thread->suspended_parent_id <= g_thread_count)
            parent = &g_threads[thread->suspended_parent_id - 1];
        thread->suspended_parent_id = 0;
        if (parent) {
            EnterCriticalSection(&parent->lock);
            restart_qpc = lp_now();
            parent->paused = 0;
            parent->owner_os_thread = GetCurrentThreadId();
            lp_arm_account_locked(parent, restart_qpc);
            LeaveCriticalSection(&parent->lock);
        }
    }
    LeaveCriticalSection(&g_lock);
}

int cocos_debug_lua_profiler_protected_enter(lua_State *L) {
    LpThread *thread;
    LpPcallBase *base;
    int tracked = 0;
    uint64_t now;
    if (!lp_vm_callback_allowed(L)) return 0;
    now = lp_now();
    EnterCriticalSection(&g_lock);
    thread = lp_add_thread_locked(L);
    if (thread) {
        EnterCriticalSection(&thread->lock);
        lp_account_until_locked(thread, now);
        if (thread->pcall_depth < LP_PCALL_CAP) {
            thread->owner_os_thread = GetCurrentThreadId();
            if (++g_pcall_token == 0) g_pcall_token = 1;
            base = &thread->pcall_base[thread->pcall_depth++];
            base->token = g_pcall_token;
            base->stack_top = thread->stack_top;
            base->overflow_depth = thread->overflow_depth;
            base->c_api_depth = thread->c_api_depth;
            thread->c_api_depth++;
            tracked = (int)base->token;
        } else lp_or_flag(COCOS_DEBUG_IPC_FRAME_STACK_DESYNC);
        lp_arm_account_locked(thread, lp_now());
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
    return tracked;
}

void cocos_debug_lua_profiler_protected_leave(lua_State *L, int tracked,
                                              int status) {
    LpThread *thread;
    LpPcallBase base;
    uint64_t now;
    int failed;
    if (!tracked || !lp_vm_callback_allowed(L)) return;
    failed = (status != 0 && status != LUA_YIELD);
    now = lp_now();
    EnterCriticalSection(&g_lock);
    thread = lp_find_thread_locked(L);
    if (!thread || thread->pcall_depth <= 0) {
        LeaveCriticalSection(&g_lock);
        return;
    }
    EnterCriticalSection(&thread->lock);
    base = thread->pcall_base[thread->pcall_depth - 1];
    if (base.token != (uint32_t)tracked) {
        /* Our record is gone: the shadow stacks were wiped under this call,
           so the depth we saved says nothing about the stack we have now.
           Leave the (newer) record alone and report the desync. */
        if (failed) lp_or_flag(COCOS_DEBUG_IPC_FRAME_STACK_DESYNC);
        LeaveCriticalSection(&thread->lock);
        LeaveCriticalSection(&g_lock);
        return;
    }
    thread->pcall_depth--;
    memset(&thread->pcall_base[thread->pcall_depth], 0, sizeof(base));
    lp_account_until_locked(thread, now);
    if (failed) {
        lp_drop_frames_locked(thread, base.stack_top);
        thread->overflow_depth = base.overflow_depth;
        thread->c_api_depth = base.c_api_depth;
        if (thread->stack_top <= 0 && thread->overflow_depth <= 0)
            thread->running = 0;
    } else if (thread->c_api_depth > 0) {
        thread->c_api_depth--;
    }
    lp_arm_account_locked(thread, lp_now());
    LeaveCriticalSection(&thread->lock);
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_call_enter(lua_State *L) {
    LpThread *thread;
    uint64_t now;
    if (!lp_vm_callback_allowed(L)) return;
    now = lp_now();
    EnterCriticalSection(&g_lock);
    thread = lp_add_thread_locked(L);
    if (thread) {
        EnterCriticalSection(&thread->lock);
        lp_account_until_locked(thread, now);
        thread->owner_os_thread = GetCurrentThreadId();
        thread->c_api_depth++;
        lp_arm_account_locked(thread, lp_now());
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_call_leave(lua_State *L) {
    LpThread *thread;
    uint64_t now;
    if (!lp_vm_callback_allowed(L)) return;
    now = lp_now();
    EnterCriticalSection(&g_lock);
    thread = lp_find_thread_locked(L);
    if (thread) {
        EnterCriticalSection(&thread->lock);
        lp_account_until_locked(thread, now);
        if (thread->c_api_depth > 0) thread->c_api_depth--;
        lp_arm_account_locked(thread, lp_now());
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_set_line_capture(int enabled) {
    uint32_t i;
    if (!g_initialized) return;
    EnterCriticalSection(&g_lock);
    enabled = enabled ? 1 : 0;
    if (g_line_capture == enabled) {
        LeaveCriticalSection(&g_lock);
        return;
    }
    g_line_capture = enabled;
    if (g_recording && lp_vm_access_allowed()) {
        for (i = 0; i < g_thread_count; i++) {
            LpThread *thread = &g_threads[i];
            if (!thread->L) continue;
            if (g_api.thread_alive && !g_api.thread_alive(thread->L, thread->id))
                continue;
            lp_install_thread_hook(thread->L, 1);
            if (!enabled) thread->open_line = 0;
        }
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_set_trace(int enabled) {
    g_trace_enabled = enabled ? 1 : 0;
}

int cocos_debug_lua_profiler_trace_enabled(void) {
    return g_trace_enabled;
}

void cocos_debug_lua_profiler_frame_begin(uint64_t frame_sequence) {
    uint32_t i;
    uint64_t marker_qpc;
    uint64_t begin_qpc;
    uint64_t carried_outside = 0;
    if (!g_initialized || !g_recording) return;
    EnterCriticalSection(&g_lock);
    marker_qpc = lp_now();
    memset(&g_frame, 0, sizeof(g_frame));
    g_frame.sequence = frame_sequence;
    carried_outside = lp_prune_threads_locked();
    for (i = 0; i < g_thread_count; i++) {
        LpThread *thread = &g_threads[i];
        int si;
        if (!thread->L) continue;
        EnterCriticalSection(&thread->lock);
        /* The gap since the previous frame ended belongs to the frame that is
           starting now -- it is the Lua this frame has to make room for. */
        lp_account_until_locked(thread, marker_qpc);
        carried_outside += thread->outside_qpc;
        thread->outside_qpc = 0;
        thread->outside_open = 0;
        thread->outside_last_qpc = 0;
        thread->open_line = 0;
        thread->logical_qpc = 0;
        thread->last_account_qpc = 0;
        thread->busy_start_qpc = 0;
        thread->busy_open = 0;
        thread->script_qpc = 0;
        thread->c_qpc = 0;
        thread->hook_events = 0;
        lp_reset_local_methods(thread);
        thread->interval_count = 0;
        thread->line_count = 0;
        if (thread->storage) {
            memset(thread->storage->line_hash, 0, sizeof(thread->storage->line_hash));
        }
        for (si = 0; si < thread->stack_top; si++) {
            g_stacks[i][si].frame_logical_start = 0;
            g_stacks[i][si].frame_self_qpc = 0;
        }
        LeaveCriticalSection(&thread->lock);
    }
    g_pending_outside_qpc = carried_outside;
    g_frame.active = 1;
    lp_emit_locked(COCOS_DEBUG_IPC_LUA_EVENT_FRAME_BEGIN, NULL, 0, 0, marker_qpc);
    begin_qpc = lp_now();
    g_frame.begin_qpc = begin_qpc;
    for (i = 0; i < g_thread_count; i++) {
        LpThread *thread = &g_threads[i];
        if (!thread->L) continue;
        EnterCriticalSection(&thread->lock);
        if (lp_thread_in_lua(thread))
            lp_arm_account_locked(thread, begin_qpc);
        LeaveCriticalSection(&thread->lock);
    }
    LeaveCriticalSection(&g_lock);
}

int cocos_debug_lua_profiler_frame_end(CocosDebugLuaProfilerFrame *out) {
    uint64_t end_qpc;
    uint64_t wall_qpc;
    uint64_t script_qpc = 0;
    uint64_t c_qpc = 0;
    uint64_t named_script_qpc = 0;
    uint64_t named_c_qpc = 0;
    uint32_t i;
    if (!out) return 0;
    memset(out, 0, offsetof(CocosDebugLuaProfilerFrame, methods));
    if (!g_initialized || !g_recording) return 0;
    InterlockedExchange(&g_frame_closing, 1);
    end_qpc = lp_now();
    EnterCriticalSection(&g_lock);
    if (!g_frame.active) {
        LeaveCriticalSection(&g_lock);
        InterlockedExchange(&g_frame_closing, 0);
        return 0;
    }
    for (i = 0; i < g_thread_count; i++) {
        LpThread *thread = &g_threads[i];
        int si;
        if (!thread->L) continue;
        EnterCriticalSection(&thread->lock);
        if (lp_thread_in_lua(thread)) {
            lp_account_until_locked(thread, end_qpc);
            /* Still in Lua as the window closes: hand the ongoing slice over
               to the outside-window clock so the gap is not lost. */
            thread->outside_open = g_suspend_depth == 0;
            thread->outside_last_qpc = end_qpc;
        }
        if (thread->busy_open) {
            lp_append_local_interval(thread, thread->busy_start_qpc, end_qpc);
            thread->busy_start_qpc = 0;
            thread->busy_open = 0;
        }
        for (si = 0; si < thread->stack_top; si++) {
            LpStackEntry *entry = &g_stacks[i][si];
            LpLocalAcc *acc;
            lp_settle_entry_locked(thread, entry, 0);
            acc = lp_touch_local(thread, entry->method_id,
                                 entry->kind, entry->flags);
            if (!acc) continue;
            acc->active_at_end++;
        }
        script_qpc += thread->script_qpc;
        c_qpc += thread->c_qpc;
        thread->last_account_qpc = 0;
        LeaveCriticalSection(&thread->lock);
    }
    lp_emit_locked(COCOS_DEBUG_IPC_LUA_EVENT_FRAME_END, NULL, 0, 0, end_qpc);
    wall_qpc = lp_union_thread_intervals(end_qpc);

    memset(g_merge_method_slot, 0, sizeof(g_merge_method_slot));
    for (i = 0; i < g_thread_count; i++) {
        LpThread *thread = &g_threads[i];
        uint32_t n;
        if (!thread->L) continue;
        EnterCriticalSection(&thread->lock);
        for (n = 0; n < thread->acc_count; n++) {
            const LpLocalAcc *acc = &thread->storage->accs[n];
            if (!lp_merge_method(out, acc)) continue;
            if (acc->kind == COCOS_DEBUG_IPC_LUA_METHOD_C)
                named_c_qpc += acc->self_qpc;
            else
                named_script_qpc += acc->self_qpc;
        }
        for (n = 0; n < thread->line_count; n++)
            lp_merge_line(out, &thread->storage->lines[n]);
        LeaveCriticalSection(&thread->lock);
    }

    /* Totals and named self use the same clock slices, so this is disjoint. */
    if (script_qpc > named_script_qpc || c_qpc > named_c_qpc) {
        if (!(g_frame.flags & COCOS_DEBUG_IPC_FRAME_METHOD_REASON_MASK))
            lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_UNRESOLVED);
        if (script_qpc > named_script_qpc)
            lp_append_unattributed(out, COCOS_DEBUG_IPC_METHOD_UNATTRIBUTED_LUA,
                                   COCOS_DEBUG_IPC_LUA_METHOD_LUA, script_qpc - named_script_qpc);
        if (c_qpc > named_c_qpc)
            lp_append_unattributed(out, COCOS_DEBUG_IPC_METHOD_UNATTRIBUTED_C,
                                   COCOS_DEBUG_IPC_LUA_METHOD_C, c_qpc - named_c_qpc);
    }

    out->frame_sequence = g_frame.sequence;
    out->begin_qpc = g_frame.begin_qpc;
    out->end_qpc = end_qpc;
    out->body_ms = lp_qpc_to_ms(end_qpc - g_frame.begin_qpc);
    out->lua_wall_ms = lp_qpc_to_ms(wall_qpc);
    out->lua_cpu_ms = lp_qpc_to_ms(script_qpc + c_qpc);
    out->lua_script_self_ms = lp_qpc_to_ms(script_qpc);
    out->lua_c_self_ms = lp_qpc_to_ms(c_qpc);
    out->lua_outside_ms = lp_qpc_to_ms(g_pending_outside_qpc);
    out->hook_events = (uint32_t)g_frame.hook_events;
    out->flags = (uint32_t)g_frame.flags;
    g_frame.active = 0;
    LeaveCriticalSection(&g_lock);
    InterlockedExchange(&g_frame_closing, 0);
    return 1;
}

void cocos_debug_lua_profiler_frame_abort(void) {
    uint32_t i;
    if (!g_initialized) return;
    EnterCriticalSection(&g_lock);
    g_frame.active = 0;
    for (i = 0; i < g_thread_count; i++) {
        if (!g_threads[i].L) continue;
        EnterCriticalSection(&g_threads[i].lock);
        g_threads[i].last_account_qpc = 0;
        g_threads[i].busy_start_qpc = 0;
        g_threads[i].busy_open = 0;
        LeaveCriticalSection(&g_threads[i].lock);
    }
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_pause_accounting(void) {
    uint64_t now;
    uint32_t i;
    if (!g_initialized || !g_recording) return;
    now = lp_now();
    EnterCriticalSection(&g_lock);
    if (g_suspend_depth == 0) {
        /* Settle the old window first, then disarm both clocks. */
        for (i = 0; i < g_thread_count; i++) {
            if (!g_threads[i].L) continue;
            EnterCriticalSection(&g_threads[i].lock);
            lp_account_until_locked(&g_threads[i], now);
            LeaveCriticalSection(&g_threads[i].lock);
        }
        g_suspend_depth = 1;
        for (i = 0; i < g_thread_count; i++) {
            if (!g_threads[i].L) continue;
            EnterCriticalSection(&g_threads[i].lock);
            lp_arm_account_locked(&g_threads[i], now);
            LeaveCriticalSection(&g_threads[i].lock);
        }
    } else g_suspend_depth++;
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_resume_accounting(void) {
    uint64_t now;
    uint32_t i;
    if (!g_initialized || !g_recording) return;
    EnterCriticalSection(&g_lock);
    if (g_suspend_depth > 0 && --g_suspend_depth == 0) {
        now = lp_now();
        for (i = 0; i < g_thread_count; i++) {
            if (!g_threads[i].L) continue;
            EnterCriticalSection(&g_threads[i].lock);
            lp_arm_account_locked(&g_threads[i], now);
            LeaveCriticalSection(&g_threads[i].lock);
        }
    }
    LeaveCriticalSection(&g_lock);
}

#ifdef COCOS_DEBUG_LUA_PROFILER_TESTING
void cocos_debug_lua_profiler_test_call(lua_State *L, uint32_t method_id,
                                 uint16_t kind, uint16_t flags) {
    uint64_t now = lp_now();
    LpThread *thread;
    LpStackEntry *entry;
    LpLocalAcc *acc;
    EnterCriticalSection(&g_lock);
    thread = lp_add_thread_locked(L);
    if (!thread) {
        LeaveCriticalSection(&g_lock);
        return;
    }
    EnterCriticalSection(&thread->lock);
    thread->owner_os_thread = GetCurrentThreadId();
    lp_account_until_locked(thread, now);
    if (g_frame.active) {
        thread->hook_events++;
        InterlockedIncrement(&g_frame.hook_events);
    }
    if (thread->stack_top < COCOS_DEBUG_LUA_PROFILER_STACK_CAP) {
        entry = &g_stacks[thread->id - 1][thread->stack_top++];
        memset(entry, 0, sizeof(*entry));
        entry->method_id = method_id;
        entry->kind = kind;
        entry->flags = flags;
        entry->frame_logical_start = thread->logical_qpc;
        if (g_frame.active) {
            acc = lp_touch_local(thread, method_id, kind, flags);
            if (acc) acc->calls_started++;
        }
    } else {
        thread->overflow_depth++;
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_METHOD_LIMITED | COCOS_DEBUG_IPC_FRAME_METHOD_STACK_LIMITED);
    }
    thread->running = 1;
    lp_arm_account_locked(thread, now);
    LeaveCriticalSection(&thread->lock);
    LeaveCriticalSection(&g_lock);
}

void cocos_debug_lua_profiler_test_return(lua_State *L, int tail_return) {
    uint64_t now = lp_now();
    LpThread *thread;
    LpStackEntry *entry;
    (void)tail_return;
    EnterCriticalSection(&g_lock);
    thread = lp_find_thread_locked(L);
    if (!thread) {
        LeaveCriticalSection(&g_lock);
        return;
    }
    EnterCriticalSection(&thread->lock);
    lp_account_until_locked(thread, now);
    if (g_frame.active) {
        thread->hook_events++;
        InterlockedIncrement(&g_frame.hook_events);
    }
    if (thread->overflow_depth > 0) {
        thread->overflow_depth--;
    } else if (thread->stack_top > 0) {
        entry = &g_stacks[thread->id - 1][thread->stack_top - 1];
        lp_settle_entry_locked(thread, entry, 1);
        memset(entry, 0, sizeof(*entry));
        thread->stack_top--;
    } else {
        lp_or_flag(COCOS_DEBUG_IPC_FRAME_STACK_DESYNC);
    }
    if (thread->stack_top <= 0 && thread->overflow_depth <= 0)
        thread->running = 0;
    lp_arm_account_locked(thread, now);
    LeaveCriticalSection(&thread->lock);
    LeaveCriticalSection(&g_lock);
}
#endif
