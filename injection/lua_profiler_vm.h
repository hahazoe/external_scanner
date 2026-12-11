#ifndef COCOS_DEBUG_LUA_PROFILER_VM_H
#define COCOS_DEBUG_LUA_PROFILER_VM_H

#include "lua_profiler.h"

/* Public Lua 5.1 APIs only: also works with LuaJIT's different GC layout. */
typedef struct CocosDebugLuaProfilerVmApi {
    void (__cdecl *settop)(lua_State *, int);
    lua_State *(__cdecl *newthread)(lua_State *);
    void *(__cdecl *newuserdata)(lua_State *, size_t);
    void (__cdecl *xmove)(lua_State *, lua_State *, int);
    void (__cdecl *pushlightuserdata)(lua_State *, void *);
    int (__cdecl *pushthread)(lua_State *);
    void (__cdecl *pushvalue)(lua_State *, int);
    void (__cdecl *pushcclosure)(lua_State *, lua_CFunction, int);
    void (__cdecl *createtable)(lua_State *, int, int);
    void (__cdecl *pushstring)(lua_State *, const char *);
    void (__cdecl *setfield)(lua_State *, int, const char *);
    int (__cdecl *setmetatable)(lua_State *, int);
    void (__cdecl *rawset)(lua_State *, int);
    void (__cdecl *rawgeti)(lua_State *, int, int);
    void (__cdecl *rawseti)(lua_State *, int, int);
    lua_State *(__cdecl *tothread)(lua_State *, int);
    const void *(__cdecl *topointer)(lua_State *, int);
    lua_CFunction (__cdecl *tocfunction)(lua_State *, int);
    int (__cdecl *type)(lua_State *, int);
    void *(__cdecl *touserdata)(lua_State *, int);
    CocosDebugLuaGetInfoFn getinfo;
} CocosDebugLuaProfilerVmApi;

/* Prepare once inside a protected C call on the Lua owner thread. */
int cocos_debug_lua_profiler_vm_prepare(const CocosDebugLuaProfilerVmApi *api,
                                      lua_State *root);
int cocos_debug_lua_profiler_vm_on_owner_thread(void);
int cocos_debug_lua_profiler_vm_track_thread(lua_State *L, uint32_t slot);
int cocos_debug_lua_profiler_vm_thread_alive(lua_State *L, uint32_t slot);
uint32_t cocos_debug_lua_profiler_vm_lookup_function(lua_State *L, lua_Debug *ar,
                                                   uint32_t caller_method_id,
                                                   const void **c_function);
void cocos_debug_lua_profiler_vm_cache_function(lua_State *L, lua_Debug *ar,
                                              uint32_t method_id, uint32_t caller_slot);

#endif
