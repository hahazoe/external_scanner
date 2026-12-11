-- Standalone Lua 5.1.4 bench: source vs stripped bytecode load compare
-- read/parse from C (resetloadstats/loadstats); exec via os.clock
-- Usage: lua.exe bench_config_load.lua
-- Env: YZST_LUA_ROOT, YZST_LUAC_ROOT (default build/generated/yzst_luac)

assert(type(resetloadstats) == "function" and type(loadstats) == "function",
  "need C loadstats API: rebuild Lua_5_1_4/src/lua.exe")

local function dirname(path)
  local d = path:match("^(.*)[/\\]")
  if not d or d == "" then return "." end
  return d
end

local function abspath(path)
  local f = io.popen('cd /d "' .. path .. '" 2>nul & cd')
  if not f then return path end
  local abs = f:read("*l")
  f:close()
  if abs and abs ~= "" then return abs end
  return path
end

local script_path = (arg and arg[0]) or "bench_config_load.lua"
local script_dir = abspath(dirname(script_path))
local repo_root = abspath(script_dir .. "\\..\\..")
local report_dir = repo_root .. "\\build\\generated"
local report_path = report_dir .. "\\bench_config_load.txt"

local ROOT = os.getenv("YZST_LUA_ROOT") or "E:/YZST_lua_decrypted"
ROOT = ROOT:gsub("\\", "/")
local LUAC_ROOT = os.getenv("YZST_LUAC_ROOT")
  or ((repo_root .. "\\build\\generated\\yzst_luac"):gsub("\\", "/"))

local lines = {}
local function log(msg)
  print(msg)
  lines[#lines + 1] = msg
end

local function ensure_dir(path)
  os.execute('if not exist "' .. path .. '" mkdir "' .. path .. '"')
end

local function list_files(dir, pattern)
  local cmd = 'dir /b "' .. dir:gsub("/", "\\") .. "\\" .. pattern .. '" 2>nul'
  local f = io.popen(cmd)
  local names = {}
  if not f then return names end
  for name in f:lines() do
    if name and name ~= "" then names[#names + 1] = name end
  end
  f:close()
  table.sort(names)
  return names
end

local function ms(dt)
  return dt * 1000
end

local function c_stats()
  local read_ms, parse_ms, n, bytes = loadstats()
  return read_ms or 0, parse_ms or 0, n or 0, bytes or 0
end

local function new_result(name)
  return {
    name = name,
    read_ms = 0, parse_ms = 0, exec_ms = 0, ms = 0, bytes = 0, err = nil,
  }
end

local function finish_ms(r)
  r.ms = (r.read_ms or 0) + (r.parse_ms or 0) + (r.exec_ms or 0)
  return r
end

local function top_n(results, n, key)
  key = key or "ms"
  table.sort(results, function(a, b) return (a[key] or 0) > (b[key] or 0) end)
  local out = {}
  for i = 1, math.min(n, #results) do out[i] = results[i] end
  return out
end

local function print_top(label, results, n, key)
  local tops = top_n(results, n, key)
  log(string.format("--- %s top %d (by %s) ---", label, n, key))
  for i, r in ipairs(tops) do
    local extra = r.err and ("  ERR: " .. tostring(r.err)) or ""
    log(string.format(
      "  %2d. %8.2f ms  read=%7.2f  parse=%7.2f  exec=%7.2f  %6d KB  %s%s",
      i, r.ms or 0, r.read_ms or 0, r.parse_ms or 0, r.exec_ms or 0,
      math.floor(((r.bytes or 0) / 1024) + 0.5), r.name, extra))
  end
end

local function summarize(label, results, detail)
  local tot_read, tot_parse, tot_exec, tot = 0, 0, 0, 0
  local ok, errn = 0, 0
  for _, r in ipairs(results) do
    tot_read = tot_read + (r.read_ms or 0)
    tot_parse = tot_parse + (r.parse_ms or 0)
    tot_exec = tot_exec + (r.exec_ms or 0)
    tot = tot + (r.ms or 0)
    if r.err then errn = errn + 1 else ok = ok + 1 end
  end
  local n = #results
  local avg = (n > 0) and (tot / n) or 0
  local function pct(part)
    if tot <= 0 then return 0 end
    return 100 * part / tot
  end
  log(string.format(
    "%s: %d files | total %.2f ms (avg %.2f) | read %.2f (%.0f%%) | parse %.2f (%.0f%%) | exec %.2f (%.0f%%) | %d ok, %d err",
    label, n, tot, avg,
    tot_read, pct(tot_read),
    tot_parse, pct(tot_parse),
    tot_exec, pct(tot_exec),
    ok, errn))
  if detail then
    print_top(label, results, 15, "ms")
  end
  if errn > 0 then
    log(string.format("--- %s errors ---", label))
    for _, r in ipairs(results) do
      if r.err then log(string.format("  %s: %s", r.name, r.err)) end
    end
  end
  return {
    label = label, n = n, tot = tot,
    read = tot_read, parse = tot_parse, exec = tot_exec,
    ok = ok, errn = errn, results = results,
  }
end

local function load_file_timed(path, result)
  resetloadstats()
  local chunk, load_err = loadfile(path)
  local read_ms, parse_ms, _, bytes = c_stats()
  result.read_ms = result.read_ms + read_ms
  result.parse_ms = result.parse_ms + parse_ms
  result.bytes = (result.bytes or 0) + (bytes or 0)
  if not chunk then
    result.err = load_err
    return finish_ms(result)
  end
  local t0 = os.clock()
  local ok, run_err = pcall(chunk)
  result.exec_ms = result.exec_ms + ms(os.clock() - t0)
  if not ok then result.err = run_err end
  return finish_ms(result)
end

local function clear_proto_loaded()
  local doomed = {}
  for k in pairs(package.loaded) do
    if type(k) == "string" then
      if k == "protobuf" or k == "pb"
          or k:find("^wire_format") or k:find("^descriptor")
          or k:find("^type_checkers") or k:find("^encoder")
          or k:find("^decoder") or k:find("^listener")
          or k:find("^containers") or k:find("^text_format")
          or k:find("ProtoMsg") or k:find("ProtoLua") then
        doomed[#doomed + 1] = k
      end
    end
  end
  for _, k in ipairs(doomed) do
    package.loaded[k] = nil
  end
end

local function setup_paths(mode)
  local tree
  local ext
  if mode == "bytecode" then
    tree = LUAC_ROOT
    ext = "luac"
  else
    tree = ROOT .. "/src"
    ext = "lua"
  end
  -- Replace path entirely so bytecode pass cannot fall back to source .lua
  package.path = table.concat({
    script_dir .. "\\?.lua",
    tree .. "/?." .. ext,
    tree .. "/?/init." .. ext,
    tree .. "/app/net/ProtoLua/?." .. ext,
  }, ";")
  package.preload["pb"] = function()
    return assert(loadfile(script_dir .. "\\pb_stub.lua"))()
  end
  return tree, ext
end

local function bench_tbx(tree, ext)
  local dir = tree .. "/tbx"
  local names = list_files(dir, "*." .. ext)
  local results = {}
  for _, name in ipairs(names) do
    local r = new_result(name)
    load_file_timed(dir .. "/" .. name, r)
    results[#results + 1] = r
  end
  return results
end

local function bench_xml(tree, ext)
  xmlconfig = {}
  if type(cc) ~= "table" then cc = {} end
  if type(cc.exports) ~= "table" then cc.exports = {} end
  cc.exports.xmlconfig = xmlconfig

  local dir = tree .. "/xml"
  local names = list_files(dir, "*." .. ext)
  local results = {}
  for _, name in ipairs(names) do
    local r = new_result(name)
    load_file_timed(dir .. "/" .. name, r)
    results[#results + 1] = r
  end
  return results
end

local function module_name_from_pb(filename)
  local base = filename:match("^(.*)%.luac$") or filename:match("^(.*)%.lua$") or filename
  return "app/net/ProtoMsg/" .. base
end

local function bench_proto(tree, ext)
  clear_proto_loaded()
  local dir = tree .. "/app/net/ProtoMsg"
  local names = list_files(dir, "*_pb." .. ext)
  local results_by_name = {}
  local pending = {}
  for _, name in ipairs(names) do
    pending[#pending + 1] = name
    local r = new_result(name)
    r.err = "not loaded"
    results_by_name[name] = r
  end

  resetloadstats()
  local t_setup = os.clock()
  local setup_ok, setup_err = pcall(require, "protobuf")
  local setup_wall = ms(os.clock() - t_setup)
  local setup_read, setup_parse = c_stats()
  local setup_exec = setup_wall - setup_read - setup_parse
  if setup_exec < 0 then setup_exec = 0 end
  if not setup_ok then
    log("proto setup (require protobuf) FAILED: " .. tostring(setup_err))
  else
    log(string.format(
      "proto setup (require protobuf): wall %.2f ms | read %.2f | parse %.2f | exec~ %.2f",
      setup_wall, setup_read, setup_parse, setup_exec))
  end

  local max_rounds = 8
  for round = 1, max_rounds do
    if #pending == 0 then break end
    local next_pending = {}
    local progress = 0
    for _, name in ipairs(pending) do
      local mod = module_name_from_pb(name)
      local r = results_by_name[name]
      if package.loaded[mod] == nil or r.err then
        package.loaded[mod] = nil
      end
      r.read_ms, r.parse_ms, r.exec_ms, r.bytes = 0, 0, 0, 0
      resetloadstats()
      local t0 = os.clock()
      local ok, err = pcall(require, mod)
      local wall = ms(os.clock() - t0)
      local read_ms, parse_ms, _, bytes = c_stats()
      r.read_ms = read_ms
      r.parse_ms = parse_ms
      r.bytes = bytes or 0
      r.exec_ms = wall - read_ms - parse_ms
      if r.exec_ms < 0 then r.exec_ms = 0 end
      finish_ms(r)
      if ok then
        r.err = nil
        progress = progress + 1
      else
        r.err = err
        next_pending[#next_pending + 1] = name
      end
    end
    pending = next_pending
    log(string.format("proto round %d: loaded +%d, remaining %d", round, progress, #pending))
    if progress == 0 then break end
  end

  local results = {}
  for _, name in ipairs(names) do
    results[#results + 1] = results_by_name[name]
  end
  return results, {
    wall = setup_wall, read = setup_read, parse = setup_parse, exec = setup_exec,
  }
end

local function run_pass(mode, detail)
  local tree, ext = setup_paths(mode)
  log("")
  log(string.format("======== PASS: %s ========", mode))
  log("tree=" .. tree .. "  ext=." .. ext)

  collectgarbage("collect")

  local sums = {}
  local grand = 0
  local grand_read, grand_parse, grand_exec = 0, 0, 0

  log(">>> tbx")
  sums.tbx = summarize("tbx", bench_tbx(tree, ext), detail)
  grand = grand + sums.tbx.tot
  grand_read = grand_read + sums.tbx.read
  grand_parse = grand_parse + sums.tbx.parse
  grand_exec = grand_exec + sums.tbx.exec
  log("")

  log(">>> xml")
  sums.xml = summarize("xml", bench_xml(tree, ext), detail)
  grand = grand + sums.xml.tot
  grand_read = grand_read + sums.xml.read
  grand_parse = grand_parse + sums.xml.parse
  grand_exec = grand_exec + sums.xml.exec
  log("")

  log(">>> proto")
  local proto, setup = bench_proto(tree, ext)
  sums.proto = summarize("proto", proto, detail)
  sums.proto_setup = setup
  grand = grand + sums.proto.tot + (setup.wall or 0)
  grand_read = grand_read + sums.proto.read + (setup.read or 0)
  grand_parse = grand_parse + sums.proto.parse + (setup.parse or 0)
  grand_exec = grand_exec + sums.proto.exec + (setup.exec or 0)
  log("")

  sums.grand = {
    tot = grand, read = grand_read, parse = grand_parse, exec = grand_exec,
  }
  log(string.format(
    "GRAND [%s]: total %.2f ms | read %.2f (%.0f%%) | parse %.2f (%.0f%%) | exec %.2f (%.0f%%)",
    mode, grand,
    grand_read, (grand > 0) and (100 * grand_read / grand) or 0,
    grand_parse, (grand > 0) and (100 * grand_parse / grand) or 0,
    grand_exec, (grand > 0) and (100 * grand_exec / grand) or 0))
  return sums
end

local function empty_stat()
  return { tot = 0, read = 0, parse = 0, exec = 0 }
end

local function add_stat(dst, src)
  dst.tot = dst.tot + (src.tot or 0)
  dst.read = dst.read + (src.read or 0)
  dst.parse = dst.parse + (src.parse or 0)
  dst.exec = dst.exec + (src.exec or 0)
end

local function scale_stat(st, inv_n)
  return {
    tot = st.tot * inv_n,
    read = st.read * inv_n,
    parse = st.parse * inv_n,
    exec = st.exec * inv_n,
  }
end

local function average_runs(run_list)
  local n = #run_list
  local inv = (n > 0) and (1 / n) or 0
  local acc = {
    tbx = empty_stat(),
    xml = empty_stat(),
    proto = empty_stat(),
    grand = empty_stat(),
  }
  for _, sums in ipairs(run_list) do
    add_stat(acc.tbx, sums.tbx)
    add_stat(acc.xml, sums.xml)
    add_stat(acc.proto, sums.proto)
    add_stat(acc.grand, sums.grand)
  end
  return {
    tbx = scale_stat(acc.tbx, inv),
    xml = scale_stat(acc.xml, inv),
    proto = scale_stat(acc.proto, inv),
    grand = scale_stat(acc.grand, inv),
    runs = n,
  }
end

local function run_mode_averaged(mode, nruns)
  local list = {}
  for i = 1, nruns do
    log("")
    log(string.format("######## %s run %d/%d ########", mode, i, nruns))
    -- top-15 only on last run to keep report shorter
    list[#list + 1] = run_pass(mode, i == nruns)
  end
  local avg = average_runs(list)
  log("")
  log(string.format(
    "AVG [%s] over %d runs: total %.2f | read %.2f | parse %.2f | exec %.2f",
    mode, nruns, avg.grand.tot, avg.grand.read, avg.grand.parse, avg.grand.exec))
  return avg, list
end

local function delta_pct(newv, oldv)
  if not oldv or oldv == 0 then
    if (newv or 0) == 0 then return 0 end
    return 100
  end
  return 100 * (newv - oldv) / oldv
end

local function phase_of(s, phase)
  if phase == "read" then return s.read or 0 end
  if phase == "parse" then return s.parse or 0 end
  if phase == "exec" then return s.exec or 0 end
  return s.tot or 0
end

local function compare_category(tag, src_s, bc_s)
  log(string.format("--- %s ---", tag))
  log(string.format(
    "  %-6s  source=%10.2f ms   bytecode=%10.2f ms   delta=%+10.2f ms  (%+.1f%%)",
    "total", src_s.tot, bc_s.tot, bc_s.tot - src_s.tot, delta_pct(bc_s.tot, src_s.tot)))
  for _, phase in ipairs({ "read", "parse", "exec" }) do
    local a, b = phase_of(src_s, phase), phase_of(bc_s, phase)
    log(string.format(
      "  %-6s  source=%10.2f ms   bytecode=%10.2f ms   delta=%+10.2f ms  (%+.1f%%)",
      phase, a, b, b - a, delta_pct(b, a)))
  end
end

-- One table per phase across categories.
local function compare_phase_table(phase, rows)
  log(string.format("==== phase [%s] across categories ====", phase))
  log(string.format("  %-8s %12s %12s %12s %10s",
    "cat", "source_ms", "bytecode_ms", "delta_ms", "delta_%"))
  for _, row in ipairs(rows) do
    local a, b = phase_of(row.src, phase), phase_of(row.bc, phase)
    log(string.format("  %-8s %12.2f %12.2f %+12.2f %+9.1f%%",
      row.tag, a, b, b - a, delta_pct(b, a)))
  end
end

---------------------------------------------------------------- main
local NRUNS = tonumber(os.getenv("BENCH_RUNS") or "") or 3

log("=== bench_config_load (source vs bytecode, avg of N runs) ===")
log("ROOT=" .. ROOT)
log("LUAC_ROOT=" .. LUAC_ROOT)
log("lua: " .. (_VERSION or "?"))
log("script_dir=" .. script_dir)
log("report=" .. report_path)
log("BENCH_RUNS=" .. tostring(NRUNS))
log("phases: read/parse=C luaL_loadfile  exec=os.clock(pcall/require residual)")

local src_avg = run_mode_averaged("source", NRUNS)
local bc_avg = run_mode_averaged("bytecode", NRUNS)

local rows = {
  { tag = "tbx", src = src_avg.tbx, bc = bc_avg.tbx },
  { tag = "xml", src = src_avg.xml, bc = bc_avg.xml },
  { tag = "proto", src = src_avg.proto, bc = bc_avg.proto },
  { tag = "GRAND", src = src_avg.grand, bc = bc_avg.grand },
}

log("")
log(string.format("======== COMPARE by category (AVG of %d runs, all phases) ========", NRUNS))
for _, row in ipairs(rows) do
  compare_category(row.tag, row.src, row.bc)
  log("")
end

log(string.format("======== COMPARE by phase (AVG of %d runs, all categories) ========", NRUNS))
for _, phase in ipairs({ "read", "parse", "exec", "total" }) do
  compare_phase_table(phase, rows)
  log("")
end

ensure_dir(report_dir)
local out = assert(io.open(report_path, "wb"))
out:write(table.concat(lines, "\r\n"))
out:write("\r\n")
out:close()
log("wrote " .. report_path)
