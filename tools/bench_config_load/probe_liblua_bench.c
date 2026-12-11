/*
 * Time luaL_loadbuffer via a given liblua.dll against one file tree.
 * Modes: source (*.lua) or bytecode (*.luac). 32-bit.
 * Usage:
 *   probe_liblua_bench.exe <dll> <tree_root> <source|bytecode> <log> [label]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <windows.h>

typedef struct lua_State lua_State;
typedef lua_State *(*fn_luaL_newstate)(void);
typedef void (*fn_lua_close)(lua_State *L);
typedef int (*fn_luaL_loadbuffer)(lua_State *L, const char *buff, size_t sz,
                                 const char *name);
typedef void (*fn_lua_settop)(lua_State *L, int idx);
typedef const char *(*fn_lua_tolstring)(lua_State *L, int idx, size_t *len);

static fn_luaL_newstate p_new;
static fn_lua_close p_close;
static fn_luaL_loadbuffer p_load;
static fn_lua_settop p_settop;
static fn_lua_tolstring p_tol;
static FILE *g_log;
static LARGE_INTEGER g_freq;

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

static double now_ms(void) {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (1000.0 * (double)t.QuadPart) / (double)g_freq.QuadPart;
}

static unsigned char *read_file(const char *path, size_t *out_n) {
  FILE *fp = fopen(path, "rb");
  long sz;
  unsigned char *buf;
  *out_n = 0;
  if (!fp)
    return NULL;
  fseek(fp, 0, SEEK_END);
  sz = ftell(fp);
  rewind(fp);
  if (sz < 0) {
    fclose(fp);
    return NULL;
  }
  buf = (unsigned char *)malloc((size_t)sz + 1);
  if (!buf) {
    fclose(fp);
    return NULL;
  }
  if (sz && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
    free(buf);
    fclose(fp);
    return NULL;
  }
  buf[sz] = 0;
  fclose(fp);
  *out_n = (size_t)sz;
  return buf;
}

typedef struct {
  char path[MAX_PATH];
  unsigned char *buf;
  size_t n;
} FileBuf;

typedef struct {
  const char *tag;
  const char *rel_dir;
  int is_pb;
} Cat;

static int collect_dir(const char *dir, const char *pattern, int want_pb,
                       int is_bc, FileBuf **out, int *out_n) {
  char spec[MAX_PATH];
  WIN32_FIND_DATAA fd;
  HANDLE h;
  FileBuf *list = NULL;
  int n = 0, cap = 0;

  _snprintf(spec, MAX_PATH, "%s\\%s", dir, pattern);
  h = FindFirstFileA(spec, &fd);
  if (h == INVALID_HANDLE_VALUE)
    return 0;
  do {
    char full[MAX_PATH];
    size_t bn;
    unsigned char *buf;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      continue;
    if (want_pb) {
      size_t len = strlen(fd.cFileName);
      int ok;
      if (is_bc)
        ok = (len >= 8 && _stricmp(fd.cFileName + len - 8, "_pb.luac") == 0);
      else
        ok = (len >= 7 && _stricmp(fd.cFileName + len - 7, "_pb.lua") == 0);
      if (!ok)
        continue;
    }
    _snprintf(full, MAX_PATH, "%s\\%s", dir, fd.cFileName);
    buf = read_file(full, &bn);
    if (!buf)
      continue;
    if (n >= cap) {
      cap = cap ? cap * 2 : 64;
      list = (FileBuf *)realloc(list, cap * sizeof(FileBuf));
    }
    strncpy(list[n].path, full, MAX_PATH - 1);
    list[n].path[MAX_PATH - 1] = 0;
    list[n].buf = buf;
    list[n].n = bn;
    n++;
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  *out = list;
  *out_n = n;
  return n;
}

static void free_files(FileBuf *list, int n) {
  int i;
  for (i = 0; i < n; i++)
    free(list[i].buf);
  free(list);
}

typedef struct {
  double load_ms;
  int ok, err, n;
  size_t bytes;
} BenchRes;

static BenchRes bench_load(lua_State *L, FileBuf *files, int n) {
  BenchRes r;
  int i;
  double t0, t1, sum = 0;
  memset(&r, 0, sizeof(r));
  r.n = n;
  for (i = 0; i < n; i++) {
    int rc;
    r.bytes += files[i].n;
    p_settop(L, 0);
    t0 = now_ms();
    rc = p_load(L, (const char *)files[i].buf, files[i].n, files[i].path);
    t1 = now_ms();
    sum += (t1 - t0);
    if (rc == 0)
      r.ok++;
    else
      r.err++;
    p_settop(L, 0);
  }
  r.load_ms = sum;
  return r;
}

static int load_api(HMODULE h) {
  p_new = (fn_luaL_newstate)GetProcAddress(h, "luaL_newstate");
  p_close = (fn_lua_close)GetProcAddress(h, "lua_close");
  p_load = (fn_luaL_loadbuffer)GetProcAddress(h, "luaL_loadbuffer");
  p_settop = (fn_lua_settop)GetProcAddress(h, "lua_settop");
  p_tol = (fn_lua_tolstring)GetProcAddress(h, "lua_tolstring");
  return p_new && p_close && p_load && p_settop && p_tol;
}

int main(int argc, char **argv) {
  const char *dll = argc > 1 ? argv[1] : "E:\\YZST\\liblua.dll";
  const char *tree_root =
      argc > 2 ? argv[2] : "E:\\YZST_lua_decrypted\\src";
  const char *mode = argc > 3 ? argv[3] : "source";
  const char *log_path =
      argc > 4 ? argv[4]
               : "C:\\Users\\xuhao2\\Desktop\\lua_debug\\external_scanner\\"
                 "build\\generated\\bench_liblua_load.txt";
  const char *label = argc > 5 ? argv[5] : mode;
  const int NRUNS = 3;
  int is_bc;
  HMODULE h;
  lua_State *L;
  int pass, c;
  Cat cats[] = {
      {"tbx", "tbx", 0},
      {"xml", "xml", 0},
      {"Config", "Config", 0},
      {"ProtoLua", "app\\net\\ProtoLua", 0},
      {"ProtoMsg", "app\\net\\ProtoMsg", 1},
  };
  const int ncats = (int)(sizeof(cats) / sizeof(cats[0]));
  double sum_ms[8];
  int n_files[8], err_tot[8];
  size_t bytes[8];

  is_bc = (_stricmp(mode, "bytecode") == 0 || _stricmp(mode, "bc") == 0);
  if (!is_bc && _stricmp(mode, "source") != 0 && _stricmp(mode, "src") != 0) {
    fprintf(stderr, "mode must be source|bytecode, got: %s\n", mode);
    return 2;
  }

  QueryPerformanceFrequency(&g_freq);
  g_log = fopen(log_path, "w");
  memset(sum_ms, 0, sizeof(sum_ms));
  memset(n_files, 0, sizeof(n_files));
  memset(err_tot, 0, sizeof(err_tot));
  memset(bytes, 0, sizeof(bytes));

  plog("=== bench load-only (avg %d runs) ===\n", NRUNS);
  plog("label=%s\n", label);
  plog("dll=%s\n", dll);
  plog("tree_root=%s\n", tree_root);
  plog("mode=%s\n", is_bc ? "bytecode" : "source");
  plog("log=%s\n", log_path);

  h = LoadLibraryA(dll);
  if (!h || !load_api(h)) {
    plog("ERROR LoadLibrary/GetProcAddress\n");
    return 1;
  }
  L = p_new();
  if (!L) {
    plog("ERROR luaL_newstate\n");
    return 1;
  }

  for (pass = 0; pass < NRUNS; pass++) {
    plog("\n######## run %d/%d ########\n", pass + 1, NRUNS);
    for (c = 0; c < ncats; c++) {
      char dir[MAX_PATH];
      FileBuf *files = NULL;
      int n = 0;
      BenchRes r;
      const char *pat;

      if (cats[c].is_pb)
        pat = is_bc ? "*_pb.luac" : "*_pb.lua";
      else
        pat = is_bc ? "*.luac" : "*.lua";

      _snprintf(dir, MAX_PATH, "%s\\%s", tree_root, cats[c].rel_dir);
      collect_dir(dir, pat, cats[c].is_pb, is_bc, &files, &n);
      r = bench_load(L, files, n);

      plog("[%s] n=%d load=%.2f ms err=%d bytes=%u\n", cats[c].tag, r.n,
           r.load_ms, r.err, (unsigned)r.bytes);

      sum_ms[c] += r.load_ms;
      n_files[c] = r.n;
      err_tot[c] += r.err;
      bytes[c] = r.bytes;

      free_files(files, n);
    }
  }

  plog("\n======== AVG load time (%d runs) label=%s ========\n", NRUNS, label);
  plog("%-10s %8s %12s %10s %12s\n", "cat", "n", "load_ms", "err_tot",
       "bytes");
  {
    double grand = 0;
    int grand_err = 0;
    for (c = 0; c < ncats; c++) {
      double a = sum_ms[c] / NRUNS;
      plog("%-10s %8d %12.2f %10d %12u\n", cats[c].tag, n_files[c], a,
           err_tot[c], (unsigned)bytes[c]);
      plog("AVG\t%s\t%s\t%d\t%.4f\t%d\t%u\n", label, cats[c].tag, n_files[c],
           a, err_tot[c], (unsigned)bytes[c]);
      grand += a;
      grand_err += err_tot[c];
    }
    plog("%-10s %8s %12.2f %10d\n", "GRAND", "-", grand, grand_err);
    plog("AVG\t%s\tGRAND\t-\t%.4f\t%d\t0\n", label, grand, grand_err);
  }

  plog("\nNote: load-only (luaL_loadbuffer). Exec/pcall not included.\n");

  p_close(L);
  FreeLibrary(h);
  if (g_log)
    fclose(g_log);
  return 0;
}
