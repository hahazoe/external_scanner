/*
 * Startup C++ probes for sealapp VersionManager post-Lua gap.
 * Loaded via package.loadlib from Lua just before onHotUpdateFinished returns.
 *
 * Hooks (RVA from preferred image base 0x400000):
 *   0x16FF30  cpp.postHotUpdate.apply      (0x56ff30)
 *   0x175B30  cpp.postHotUpdate.cond       (0x575b30)
 *   0x508A00  cpp.postHotUpdate.sub908a00  (0x908a00)
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../common/x86_insn.h"

#ifndef LUA_GLOBALSINDEX
#define LUA_GLOBALSINDEX (-10002)
#endif

typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State *L);
typedef int (__cdecl *lua_gettop_fn)(lua_State *);
typedef void (__cdecl *lua_settop_fn)(lua_State *, int);
typedef void (__cdecl *lua_getfield_fn)(lua_State *, int, const char *);
typedef void (__cdecl *lua_pushstring_fn)(lua_State *, const char *);
typedef void (__cdecl *lua_pushnil_fn)(lua_State *);
typedef void (__cdecl *lua_pushvalue_fn)(lua_State *, int);
typedef int (__cdecl *lua_type_fn)(lua_State *, int);
typedef int (__cdecl *lua_pcall_fn)(lua_State *, int, int, int);
typedef void (__cdecl *lua_getglobal_fn)(lua_State *, const char *);

#define HOOK_MAX 8
#define NAME_LEN 64
#define PATCH_MAX 16

typedef struct {
    char name[NAME_LEN];
    uint32_t orig;
    uint8_t *stub;
    uint8_t *site;
    uint8_t orig_bytes[PATCH_MAX];
    int stolen;
    int installed;
    double t0;
    int depth;
    uint32_t ret_stack[4];
} ProbeHook;

static ProbeHook g_hooks[HOOK_MAX];
static int g_hook_count = 0;
static int g_installed = 0;
static lua_State *g_L = NULL;
static CRITICAL_SECTION g_lock;
static int g_lock_inited = 0;

static lua_gettop_fn g_gettop;
static lua_settop_fn g_settop;
static lua_getfield_fn g_getfield;
static lua_pushstring_fn g_pushstring;
static lua_pushnil_fn g_pushnil;
static lua_pushvalue_fn g_pushvalue;
static lua_type_fn g_type;
static lua_pcall_fn g_pcall;
static lua_getglobal_fn g_getglobal;

static double qpc_now_ms(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static FARPROC resolve_lua(const char *name) {
    HMODULE m = GetModuleHandleA("liblua.dll");
    FARPROC p;
    char und[96];
    if (!m) m = LoadLibraryA("liblua.dll");
    if (!m) return NULL;
    p = GetProcAddress(m, name);
    if (p) return p;
    _snprintf(und, sizeof(und), "_%s", name);
    return GetProcAddress(m, und);
}

static int resolve_lua_apis(void) {
    g_gettop = (lua_gettop_fn)resolve_lua("lua_gettop");
    g_settop = (lua_settop_fn)resolve_lua("lua_settop");
    g_getfield = (lua_getfield_fn)resolve_lua("lua_getfield");
    g_pushstring = (lua_pushstring_fn)resolve_lua("lua_pushstring");
    g_pushnil = (lua_pushnil_fn)resolve_lua("lua_pushnil");
    g_pushvalue = (lua_pushvalue_fn)resolve_lua("lua_pushvalue");
    g_type = (lua_type_fn)resolve_lua("lua_type");
    g_pcall = (lua_pcall_fn)resolve_lua("lua_pcall");
    g_getglobal = (lua_getglobal_fn)resolve_lua("lua_getglobal");
    if (!g_getglobal && g_getfield) {
        /* 5.1 may only expose getfield; emulate getglobal */
    }
    return g_gettop && g_settop && g_getfield && g_pushstring && g_pushnil &&
           g_pushvalue && g_type && g_pcall;
}

static void lua_mark(const char *name, const char *extra) {
    int top;
    if (!g_L || !g_gettop || !g_settop || !g_getfield || !g_pcall) return;
    top = g_gettop(g_L);
    if (g_getglobal) g_getglobal(g_L, "g_StartupProfiler");
    else {
        g_getfield(g_L, LUA_GLOBALSINDEX, "g_StartupProfiler");
    }
    if (g_type(g_L, -1) != 5) { /* LUA_TTABLE=5 */
        g_settop(g_L, top);
        return;
    }
    g_getfield(g_L, -1, "mark");
    if (g_type(g_L, -1) != 6) { /* LUA_TFUNCTION=6 */
        g_settop(g_L, top);
        return;
    }
    g_pushvalue(g_L, -2); /* self */
    g_pushstring(g_L, name);
    if (extra && extra[0]) g_pushstring(g_L, extra);
    else g_pushnil(g_L);
    g_pcall(g_L, 3, 0, 0);
    g_settop(g_L, top);
}

static void __attribute__((cdecl)) probe_begin(int id, uint32_t ret) {
    char buf[96];
    if (id < 0 || id >= g_hook_count) return;
    EnterCriticalSection(&g_lock);
    if (g_hooks[id].depth < 4)
        g_hooks[id].ret_stack[g_hooks[id].depth] = ret;
    if (g_hooks[id].depth == 0)
        g_hooks[id].t0 = qpc_now_ms();
    g_hooks[id].depth++;
    LeaveCriticalSection(&g_lock);
    _snprintf(buf, sizeof(buf), "%s.begin", g_hooks[id].name);
    lua_mark(buf, NULL);
}

static uint32_t __attribute__((cdecl)) probe_end(int id) {
    char buf[96];
    char extra[64];
    double dt = 0;
    uint32_t ret = 0;
    if (id < 0 || id >= g_hook_count) return 0;
    EnterCriticalSection(&g_lock);
    if (g_hooks[id].depth > 0) {
        g_hooks[id].depth--;
        ret = g_hooks[id].ret_stack[g_hooks[id].depth];
        if (g_hooks[id].depth == 0)
            dt = qpc_now_ms() - g_hooks[id].t0;
    }
    LeaveCriticalSection(&g_lock);
    _snprintf(extra, sizeof(extra), "cost=%.0fms", dt < 0 ? 0 : dt);
    _snprintf(buf, sizeof(buf), "%s.end", g_hooks[id].name);
    lua_mark(buf, extra);
    return ret;
}

static int build_stub(ProbeHook *h, int id, uint32_t resume_addr) {
    uint8_t *s;
    uint32_t begin_addr = (uint32_t)(uintptr_t)probe_begin;
    uint32_t end_addr = (uint32_t)(uintptr_t)probe_end;
    uint32_t epilog;
    uint32_t id32 = (uint32_t)id;
    int i = 0;
    int epilog_slot;
    int32_t rel;

    if (!h->stub) {
        h->stub = (uint8_t *)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE,
                                          PAGE_EXECUTE_READWRITE);
        if (!h->stub) return 0;
    }
    s = h->stub;

    /*
     * Entry ESP: [ret][args...]
     * cdecl begin(id, ret); overwrite ret with epilog; jmp trampoline.
     */
    s[i++] = 0x51; /* push ecx (this) */
    /* stack: [ecx][ret]... → push ret at +4 */
    s[i++] = 0xFF; s[i++] = 0x74; s[i++] = 0x24; s[i++] = 0x04; /* push [esp+4]=ret */
    s[i++] = 0x68;
    memcpy(s + i, &id32, 4); i += 4; /* push id */
    s[i++] = 0xE8;
    rel = (int32_t)(begin_addr - ((uint32_t)(uintptr_t)(s + i + 4)));
    memcpy(s + i, &rel, 4); i += 4;
    s[i++] = 0x83; s[i++] = 0xC4; s[i++] = 0x08; /* add esp,8 */
    s[i++] = 0x59; /* pop ecx */
    s[i++] = 0xC7; s[i++] = 0x04; s[i++] = 0x24; /* mov dword [esp], epilog */
    epilog_slot = i;
    i += 4;
    s[i++] = 0xE9;
    rel = (int32_t)(resume_addr - ((uint32_t)(uintptr_t)(s + i + 4)));
    memcpy(s + i, &rel, 4); i += 4;

    epilog = (uint32_t)(uintptr_t)(s + i);
    memcpy(s + epilog_slot, &epilog, 4);

    /* epilog: preserve eax/edx/ecx, call end(id)->orig_ret in eax, jmp orig_ret */
    s[i++] = 0x50;
    s[i++] = 0x52;
    s[i++] = 0x51;
    s[i++] = 0x68;
    memcpy(s + i, &id32, 4); i += 4;
    s[i++] = 0xE8;
    rel = (int32_t)(end_addr - ((uint32_t)(uintptr_t)(s + i + 4)));
    memcpy(s + i, &rel, 4); i += 4;
    s[i++] = 0x83; s[i++] = 0xC4; s[i++] = 0x04;
    s[i++] = 0x89; s[i++] = 0xC1; /* mov ecx, eax (=orig ret) */
    s[i++] = 0x8B; s[i++] = 0x44; s[i++] = 0x24; s[i++] = 0x08; /* eax saved */
    s[i++] = 0x8B; s[i++] = 0x54; s[i++] = 0x24; s[i++] = 0x04; /* edx saved */
    s[i++] = 0x83; s[i++] = 0xC4; s[i++] = 0x0C; /* pop ecx,edx,eax slots */
    s[i++] = 0xFF; s[i++] = 0xE1; /* jmp orig ret */
    return i;
}

static int install_hook(ProbeHook *h, int id) {
    uint8_t *orig = (uint8_t *)(uintptr_t)h->orig;
    uint8_t *tramp;
    DWORD old_protect;
    int stolen, i;
    int32_t rel;

    stolen = x86_measure_stolen(orig, PATCH_MAX);
    if (stolen < 5) return 0;
    h->stub = (uint8_t *)VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE,
                                      PAGE_EXECUTE_READWRITE);
    if (!h->stub) return 0;
    tramp = h->stub + 128;
    if (x86_reloc_copy(tramp, orig, stolen, orig, tramp) != stolen) {
        VirtualFree(h->stub, 0, MEM_RELEASE);
        h->stub = NULL;
        return 0;
    }
    tramp[stolen] = 0xE9;
    rel = (int32_t)((orig + stolen) - (tramp + stolen + 5));
    memcpy(tramp + stolen + 1, &rel, 4);

    if (!build_stub(h, id, (uint32_t)(uintptr_t)tramp)) {
        VirtualFree(h->stub, 0, MEM_RELEASE);
        h->stub = NULL;
        return 0;
    }

    memcpy(h->orig_bytes, orig, stolen);
    if (!VirtualProtect(orig, stolen, PAGE_EXECUTE_READWRITE, &old_protect)) {
        VirtualFree(h->stub, 0, MEM_RELEASE);
        h->stub = NULL;
        return 0;
    }
    orig[0] = 0xE9;
    rel = (int32_t)(h->stub - (orig + 5));
    memcpy(orig + 1, &rel, 4);
    for (i = 5; i < stolen; i++) orig[i] = 0x90;
    VirtualProtect(orig, stolen, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), orig, stolen);
    FlushInstructionCache(GetCurrentProcess(), h->stub, 256);
    h->stolen = stolen;
    h->site = orig;
    h->installed = 1;
    return 1;
}

static int add_hook(const char *name, uint32_t addr) {
    ProbeHook *h;
    if (g_hook_count >= HOOK_MAX || addr < 0x10000) return -1;
    h = &g_hooks[g_hook_count];
    memset(h, 0, sizeof(*h));
    strncpy(h->name, name, NAME_LEN - 1);
    h->orig = addr;
    return g_hook_count++;
}

static uint32_t module_base(void) {
    return (uint32_t)(uintptr_t)GetModuleHandleA(NULL);
}

__declspec(dllexport) int startup_cpp_probe_install(lua_State *L) {
    uint32_t base;
    int i, n = 0;
    if (g_installed) return 0;
    if (!g_lock_inited) {
        InitializeCriticalSection(&g_lock);
        g_lock_inited = 1;
    }
    g_L = L;
    if (!resolve_lua_apis()) {
        lua_mark("cpp.postHotUpdate.hooks_fail", "lua_api");
        return 0;
    }
    base = module_base();
    /* Preferred image base 0x400000; rebase by actual base. */
    add_hook("cpp.postHotUpdate.apply", base + 0x16FF30u);
    add_hook("cpp.postHotUpdate.cond", base + 0x175B30u);
    add_hook("cpp.postHotUpdate.sub908a00", base + 0x508A00u);

    for (i = 0; i < g_hook_count; i++) {
        if (install_hook(&g_hooks[i], i)) n++;
    }
    g_installed = n > 0;
    {
        char extra[64];
        _snprintf(extra, sizeof(extra), "ok=%d/%d base=0x%08X", n, g_hook_count, base);
        lua_mark("cpp.postHotUpdate.hooks_installed", extra);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved) {
    (void)h;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(h);
    return TRUE;
}
