/*
 * Load E:\YZST\liblua.dll and try luaL_loadbuffer on source vs luac32 bytecode.
 * 32-bit only (game DLL is x86). Build: see run_probe_liblua_load.bat
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <windows.h>

typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State *L);

typedef lua_State *(*fn_luaL_newstate)(void);
typedef void (*fn_lua_close)(lua_State *L);
typedef void (*fn_luaL_openlibs)(lua_State *L);
typedef int (*fn_luaL_loadbuffer)(lua_State *L, const char *buff, size_t sz,
                                 const char *name);
typedef int (*fn_lua_pcall)(lua_State *L, int nargs, int nresults, int errfunc);
typedef int (*fn_lua_gettop)(lua_State *L);
typedef void (*fn_lua_settop)(lua_State *L, int idx);
typedef const char *(*fn_lua_tolstring)(lua_State *L, int idx, size_t *len);
typedef int (*fn_lua_type)(lua_State *L, int idx);
typedef int (*lua_Writer)(lua_State *L, const void *p, size_t sz, void *ud);
typedef int (*fn_lua_dump)(lua_State *L, lua_Writer writer, void *data);

static fn_luaL_newstate p_luaL_newstate;
static fn_lua_close p_lua_close;
static fn_luaL_openlibs p_luaL_openlibs;
static fn_luaL_loadbuffer p_luaL_loadbuffer;
static fn_lua_pcall p_lua_pcall;
static fn_lua_gettop p_lua_gettop;
static fn_lua_settop p_lua_settop;
static fn_lua_tolstring p_lua_tolstring;
static fn_lua_type p_lua_type;
static fn_lua_dump p_lua_dump;

typedef struct {
  unsigned char *buf;
  size_t len;
  size_t cap;
} DumpBuf;

static int dump_writer(lua_State *L, const void *p, size_t sz, void *ud) {
  DumpBuf *d = (DumpBuf *)ud;
  (void)L;
  if (d->len + sz > d->cap) {
    size_t ncap = d->cap ? d->cap * 2 : 256;
    unsigned char *nb;
    while (ncap < d->len + sz)
      ncap *= 2;
    nb = (unsigned char *)realloc(d->buf, ncap);
    if (!nb)
      return 1;
    d->buf = nb;
    d->cap = ncap;
  }
  memcpy(d->buf + d->len, p, sz);
  d->len += sz;
  return 0;
}

static FILE *g_log;

static void plog(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
  if (g_log) {
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log);
  }
}

static int load_api(HMODULE h) {
#define NEED(name, var)                                                        \
  do {                                                                         \
    var = (void *)GetProcAddress(h, name);                                     \
    if (!var) {                                                                \
      plog("ERROR: GetProcAddress %s failed\n", name);                         \
      return 0;                                                                \
    }                                                                          \
  } while (0)

  NEED("luaL_newstate", p_luaL_newstate);
  NEED("lua_close", p_lua_close);
  NEED("luaL_openlibs", p_luaL_openlibs);
  NEED("luaL_loadbuffer", p_luaL_loadbuffer);
  NEED("lua_pcall", p_lua_pcall);
  NEED("lua_gettop", p_lua_gettop);
  NEED("lua_settop", p_lua_settop);
  NEED("lua_tolstring", p_lua_tolstring);
  NEED("lua_type", p_lua_type);
  NEED("lua_dump", p_lua_dump);
#undef NEED
  return 1;
}

static unsigned char *read_file(const char *path, size_t *out_len) {
  FILE *fp;
  long sz;
  unsigned char *buf;
  *out_len = 0;
  fp = fopen(path, "rb");
  if (!fp) {
    plog("  [io] fopen failed: %s\n", path);
    return NULL;
  }
  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return NULL;
  }
  sz = ftell(fp);
  if (sz < 0) {
    fclose(fp);
    return NULL;
  }
  rewind(fp);
  buf = (unsigned char *)malloc((size_t)sz + 1);
  if (!buf) {
    fclose(fp);
    return NULL;
  }
  if (sz > 0 && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
    free(buf);
    fclose(fp);
    plog("  [io] fread short: %s\n", path);
    return NULL;
  }
  buf[sz] = 0;
  fclose(fp);
  *out_len = (size_t)sz;
  return buf;
}

static const char *kind_of(const unsigned char *buf, size_t n) {
  if (n >= 4 && buf[0] == 0x1b && buf[1] == 'L' && buf[2] == 'u' &&
      buf[3] == 'a')
    return "bytecode(\\x1bLua)";
  if (n >= 10 && memcmp(buf, "YSZTMB2CP!", 10) == 0)
    return "encrypted(SIGN)";
  return "text/other";
}

static void hex_preview(const unsigned char *buf, size_t n) {
  size_t i, m = n < 16 ? n : 16;
  plog("  head:");
  for (i = 0; i < m; i++)
    plog(" %02X", buf[i]);
  plog("\n");
}

/* Try load; optionally pcall. Returns load status. */
static int try_chunk(lua_State *L, const char *label, const unsigned char *buf,
                     size_t n, const char *chunkname, int do_pcall) {
  int rc;
  const char *err;

  plog("\n=== %s ===\n", label);
  plog("  bytes=%u kind=%s name=%s\n", (unsigned)n, kind_of(buf, n),
       chunkname ? chunkname : "?");
  hex_preview(buf, n);

  p_lua_settop(L, 0);
  rc = p_luaL_loadbuffer(L, (const char *)buf, n, chunkname);
  if (rc != 0) {
    err = p_lua_tolstring(L, -1, NULL);
    plog("  LOAD FAIL rc=%d\n", rc);
    plog("  ERR: %s\n", err ? err : "(null)");
    p_lua_settop(L, 0);
    return rc;
  }
  plog("  LOAD OK\n");

  if (do_pcall) {
    rc = p_lua_pcall(L, 0, 0, 0);
    if (rc != 0) {
      err = p_lua_tolstring(L, -1, NULL);
      plog("  PCALL FAIL rc=%d\n", rc);
      plog("  ERR: %s\n", err ? err : "(null)");
      p_lua_settop(L, 0);
      return rc;
    }
    plog("  PCALL OK\n");
  } else {
    p_lua_settop(L, 0);
    plog("  (skip pcall)\n");
  }
  return 0;
}

static int try_file(lua_State *L, const char *label, const char *path,
                    int do_pcall) {
  size_t n = 0;
  unsigned char *buf = read_file(path, &n);
  int rc;
  if (!buf)
    return -1;
  rc = try_chunk(L, label, buf, n, path, do_pcall);
  free(buf);
  return rc;
}

int main(int argc, char **argv) {
  const char *dll_path =
      argc > 1 ? argv[1] : "E:\\YZST\\liblua.dll";
  const char *log_path =
      argc > 2 ? argv[2]
               : "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\"
                 "build\\generated\\liblua_load_probe.log";
  HMODULE h;
  lua_State *L;

  g_log = fopen(log_path, "w");
  if (!g_log)
    fprintf(stderr, "warn: cannot open log %s\n", log_path);

  plog("probe_liblua_load\n");
  plog("dll=%s\n", dll_path);
  plog("log=%s\n", log_path);

  h = LoadLibraryA(dll_path);
  if (!h) {
    plog("ERROR: LoadLibrary failed GetLastError=%lu\n", GetLastError());
    if (g_log)
      fclose(g_log);
    return 1;
  }
  plog("LoadLibrary OK\n");

  if (!load_api(h)) {
    FreeLibrary(h);
    if (g_log)
      fclose(g_log);
    return 1;
  }

  L = p_luaL_newstate();
  if (!L) {
    plog("ERROR: luaL_newstate returned NULL\n");
    FreeLibrary(h);
    if (g_log)
      fclose(g_log);
    return 1;
  }
  p_luaL_openlibs(L);
  plog("lua state ready (openlibs)\n");

  /* 1) trivial source */
  {
    const char *src = "local a=1; return a+2";
    try_chunk(L, "trivial SOURCE", (const unsigned char *)src, strlen(src),
              "trivial.lua", 1);
  }

  /* 1b) ask GAME liblua to dump its own bytecode header */
  {
    const char *src = "local a=1; return a+2";
    DumpBuf db;
    int rc;
    size_t i;
    memset(&db, 0, sizeof(db));
    plog("\n=== game lua_dump header (from trivial source) ===\n");
    p_lua_settop(L, 0);
    rc = p_luaL_loadbuffer(L, src, strlen(src), "dumpme.lua");
    if (rc != 0) {
      plog("  reload for dump failed rc=%d\n", rc);
    } else {
      rc = p_lua_dump(L, dump_writer, &db);
      plog("  lua_dump rc=%d bytes=%u\n", rc, (unsigned)db.len);
      if (db.len > 0) {
        plog("  game header:");
        for (i = 0; i < db.len && i < 20; i++)
          plog(" %02X", db.buf[i]);
        plog("\n");
        plog("  our luac32 header: 1B 4C 75 61 51 00 01 04 04 04 08 00\n");
        if (db.len >= 12) {
          plog("  parse game: ver=%02X fmt=%u endian=%u int=%u size_t=%u "
               "Instr=%u Number=%u integral=%u",
               db.buf[4], db.buf[5], db.buf[6], db.buf[7], db.buf[8], db.buf[9],
               db.buf[10], db.buf[11]);
          if (db.len >= 13)
            plog(" IntegerSize=%u", db.buf[12]);
          plog("\n");
        }
        /* round-trip: load the dump back */
        try_chunk(L, "game-dumped BYTECODE roundtrip", db.buf, db.len,
                  "game_dump.luac", 1);
      }
    }
    free(db.buf);
    p_lua_settop(L, 0);
  }

  /* 2) trivial bytecode from our luac32 */
  try_file(L, "trivial BYTECODE (luac32)",
           "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\build\\"
           "generated\\_luac_probe\\t.luac",
           1);

  /* 3) official decrypted-like: read game encrypted, but we need decrypted.
     Use E:\\YZST_lua_decrypted source. */
  try_file(L, "official SOURCE tbx/achieves.lua",
           "E:\\YZST_lua_decrypted\\src\\tbx\\achieves.lua", 0);

  /* 4) our compiled bytecode for same module if present */
  try_file(L, "our BYTECODE tbx/achieves.luac",
           "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\build\\"
           "generated\\yzst_luac32\\tbx\\achieves.luac",
           0);

  /* 5) Config sample */
  try_file(L, "official SOURCE Config/AIConfig.lua",
           "E:\\YZST_lua_decrypted\\src\\Config\\AIConfig.lua", 0);
  try_file(L, "our BYTECODE Config/AIConfig.luac",
           "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\build\\"
           "generated\\yzst_luac32\\Config\\AIConfig.luac",
           0);

  /* 6) ProtoLua */
  try_file(L, "official SOURCE ProtoLua/protobuf.lua",
           "E:\\YZST_lua_decrypted\\src\\app\\net\\ProtoLua\\protobuf.lua", 0);
  try_file(L, "our BYTECODE ProtoLua/protobuf.luac",
           "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\build\\"
           "generated\\yzst_luac32\\app\\net\\ProtoLua\\protobuf.luac",
           0);

  /* 7) main */
  try_file(L, "official SOURCE main.lua", "E:\\YZST_lua_decrypted\\src\\main.lua",
           0);
  try_file(L, "our BYTECODE main.luac",
           "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\build\\"
           "generated\\yzst_luac32\\main.luac",
           0);

  /* 8) game on-disk encrypted file (should fail as raw buffer: SIGN garbage) */
  try_file(L, "game ENCRYPTED on-disk Patch tbx/achieves.luac (raw, expect fail)",
           "E:\\YZST\\config\\Patch\\src\\tbx\\achieves.luac", 0);

  plog("\n=== done ===\n");
  p_lua_close(L);
  FreeLibrary(h);
  if (g_log) {
    fclose(g_log);
    g_log = NULL;
  }
  return 0;
}
