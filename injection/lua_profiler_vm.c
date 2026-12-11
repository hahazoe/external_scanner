#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "lua_profiler_vm.h"

enum {
    VM_ROOT = 1,
    VM_THREADS,
    VM_FUNCTIONS,
    VM_FUNCTION_CAP = 8192,
    VM_CALLER_CAP = 4
};

typedef struct VmMethod {
    uint32_t caller_slot;
    uint32_t id;
} VmMethod;

typedef struct VmFunction {
    VmMethod methods[VM_CALLER_CAP];
    uint32_t next;
} VmFunction;

static CocosDebugLuaProfilerVmApi g_vm;
static lua_State *g_scratch;
static lua_State *g_root;
static volatile LONG g_vm_owner;
static const void *g_registry;
static void *g_lifetime;
static char g_scratch_key;
static VmFunction g_functions[VM_FUNCTION_CAP];

static void vm_push_weak_array(lua_State *L, int capacity) {
    g_vm.createtable(L, capacity, 0);
    g_vm.createtable(L, 0, 1);
    g_vm.pushstring(L, "v");
    g_vm.setfield(L, -2, "__mode");
    g_vm.setmetatable(L, -2);
}

static int __cdecl vm_on_close(lua_State *L) {
    if (g_vm.touserdata(L, 1) == g_lifetime)
        InterlockedExchange(&g_vm_owner, 0);
    return 0;
}

int cocos_debug_lua_profiler_vm_prepare(const CocosDebugLuaProfilerVmApi *api,
                                      lua_State *root) {
    lua_State *scratch;
    void *lifetime;
    if (!root || !api || !api->settop || !api->newthread || !api->newuserdata ||
        !api->xmove || !api->pushlightuserdata || !api->pushthread || !api->pushvalue ||
        !api->pushcclosure || !api->createtable || !api->pushstring ||
        !api->setfield || !api->setmetatable || !api->rawset ||
        !api->rawgeti || !api->rawseti || !api->tothread ||
        !api->topointer || !api->tocfunction || !api->type ||
        !api->touserdata || !api->getinfo)
        return 0;
    g_vm = *api;
    g_vm.pushlightuserdata(root, &g_scratch_key);
    scratch = g_vm.newthread(root);
    g_vm.pushthread(root);
    vm_push_weak_array(root, COCOS_DEBUG_LUA_PROFILER_THREAD_CAP);
    vm_push_weak_array(root, VM_FUNCTION_CAP);
    lifetime = g_vm.newuserdata(root, 1);
    g_vm.createtable(root, 0, 1);
    g_vm.pushcclosure(root, vm_on_close, 0);
    g_vm.setfield(root, -2, "__gc");
    g_vm.setmetatable(root, -2);
    /* Pin the selected state, arrays, and lifetime marker in a private stack.
       Frame commands never need to push anything on the game's root stack. */
    g_vm.xmove(root, scratch, 4);
    g_vm.rawset(root, LUA_REGISTRYINDEX);
    g_scratch = scratch;
    g_root = root;
    g_registry = g_vm.topointer(root, LUA_REGISTRYINDEX);
    g_lifetime = lifetime;
    memset(g_functions, 0, sizeof(g_functions));
    InterlockedExchange(&g_vm_owner, (LONG)GetCurrentThreadId());
    return 1;
}

int cocos_debug_lua_profiler_vm_on_owner_thread(void) {
    /* The close sentinel clears the owner before the scratch state is freed. */
    return (DWORD)g_vm_owner == GetCurrentThreadId();
}

int cocos_debug_lua_profiler_vm_track_thread(lua_State *L, uint32_t slot) {
    if (!cocos_debug_lua_profiler_vm_on_owner_thread() ||
        L == g_scratch || !slot || slot > COCOS_DEBUG_LUA_PROFILER_THREAD_CAP ||
        g_vm.topointer(L, LUA_REGISTRYINDEX) != g_registry)
        return 0;
    /* Both arrays are pre-sized. These raw assignments cannot grow a table,
       run Lua code or trigger an allocation/GC step in the host's hook. */
    if (L == g_root) {
        g_vm.pushvalue(g_scratch, VM_ROOT);
    } else {
        g_vm.pushthread(L);
        g_vm.xmove(L, g_scratch, 1);
    }
    g_vm.rawseti(g_scratch, VM_THREADS, (int)slot);
    return 1;
}

int cocos_debug_lua_profiler_vm_thread_alive(lua_State *L, uint32_t slot) {
    int alive;
    if (!cocos_debug_lua_profiler_vm_on_owner_thread() ||
        !slot || slot > COCOS_DEBUG_LUA_PROFILER_THREAD_CAP)
        return 0;
    g_vm.rawgeti(g_scratch, VM_THREADS, (int)slot);
    alive = g_vm.tothread(g_scratch, -1) == L;
    g_vm.settop(g_scratch, -2);
    return alive;
}

static uint32_t vm_function_slot(const void *closure) {
    uint32_t hash = (uint32_t)(uintptr_t)closure;
    hash ^= hash >> 16;
    hash *= 0x7feb352du;
    hash ^= hash >> 15;
    return hash & (VM_FUNCTION_CAP - 1);
}

static int vm_push_function(lua_State *L, lua_Debug *ar) {
    if (!g_vm.getinfo(L, "f", ar)) return 0;
    if (g_vm.type(L, -1) == LUA_TFUNCTION) return 1;
    g_vm.settop(L, -2);
    return 0;
}

static int vm_function_matches(uint32_t index, const void *closure) {
    int matches;
    g_vm.rawgeti(g_scratch, VM_FUNCTIONS, (int)index + 1);
    matches = g_vm.topointer(g_scratch, -1) == closure;
    g_vm.settop(g_scratch, -2);
    return matches;
}

uint32_t cocos_debug_lua_profiler_vm_lookup_function(lua_State *L, lua_Debug *ar,
                                                   uint32_t caller_method_id,
                                                   const void **c_function) {
    const void *closure;
    uint32_t index;
    uint32_t id = 0;
    unsigned i;
    *c_function = NULL;
    if (!cocos_debug_lua_profiler_vm_on_owner_thread() || !vm_push_function(L, ar))
        return 0;
    closure = g_vm.topointer(L, -1);
    index = vm_function_slot(closure);
    if (closure && vm_function_matches(index, closure)) {
        for (i = 0; i < VM_CALLER_CAP; i++) {
            const VmMethod *method = &g_functions[index].methods[i];
            if (method->id && (!method->caller_slot ||
                               method->caller_slot == caller_method_id + 1)) {
                id = method->id;
                break;
            }
        }
    }
    if (!id) *c_function = (const void *)g_vm.tocfunction(L, -1);
    g_vm.settop(L, -2);
    return id;
}

void cocos_debug_lua_profiler_vm_cache_function(lua_State *L, lua_Debug *ar,
                                              uint32_t method_id, uint32_t caller_slot) {
    const void *closure;
    uint32_t index;
    VmFunction *function;
    VmMethod *method;
    if (!cocos_debug_lua_profiler_vm_on_owner_thread() || !vm_push_function(L, ar))
        return;
    closure = g_vm.topointer(L, -1);
    if (!closure) {
        g_vm.settop(L, -2);
        return;
    }
    index = vm_function_slot(closure);
    function = &g_functions[index];
    if (!vm_function_matches(index, closure)) {
        memset(function, 0, sizeof(*function));
        g_vm.xmove(L, g_scratch, 1);
        g_vm.rawseti(g_scratch, VM_FUNCTIONS, (int)index + 1);
    } else {
        g_vm.settop(L, -2);
    }
    method = &function->methods[function->next++ % VM_CALLER_CAP];
    method->caller_slot = caller_slot;
    method->id = method_id;
}
