-- Precompile YZST lua sources to stripped bytecode under build/generated/yzst_luac/
-- Prefers luac -s; falls back to string.dump if luac fails.
-- Usage: lua.exe compile_bytecode.lua
-- Env: YZST_LUA_ROOT, LUAC_EXE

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

local script_path = (arg and arg[0]) or "compile_bytecode.lua"
local script_dir = abspath(dirname(script_path))
local repo_root = abspath(script_dir .. "\\..\\..")
local out_root = (repo_root .. "\\build\\generated\\yzst_luac"):gsub("\\", "/")

local ROOT = os.getenv("YZST_LUA_ROOT") or "E:/YSZT_lua_decrypted"
ROOT = ROOT:gsub("\\", "/")
local src = ROOT .. "/src"

local LUAC = os.getenv("LUAC_EXE")
  or (script_dir .. "\\..\\..\\..\\Lua_5_1_4\\src\\luac.exe")
do
  local dir = abspath(dirname(LUAC))
  local base = LUAC:match("[^/\\]+$") or "luac.exe"
  LUAC = dir .. "\\" .. base
end

local function exists_file(path)
  local f = io.open(path, "rb")
  if not f then return false end
  f:close()
  return true
end

if not exists_file(LUAC) then
  io.stderr:write("[ERROR] luac.exe not found: " .. LUAC .. "\n")
  os.exit(1)
end

-- Always use cmd.exe mkdir so MSYS mkdir cannot break Windows paths.
local function ensure_dir(path)
  local win = path:gsub("/", "\\")
  os.execute('cmd /c if not exist "' .. win .. '" mkdir "' .. win .. '"')
end

local function list_files(dir, pattern)
  local cmd = 'cmd /c dir /b "' .. dir:gsub("/", "\\") .. "\\" .. pattern .. '" 2>nul'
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

local function to_luac_name(lua_name)
  return (lua_name:gsub("%.lua$", ".luac"))
end

-- Strip debug via luac -s when possible; else string.dump (keeps debug).
local function compile_one(in_path, out_path)
  ensure_dir(dirname(out_path))
  local win_luac = LUAC:gsub("/", "\\")
  local win_out = out_path:gsub("/", "\\")
  local win_in = in_path:gsub("/", "\\")
  local cmd = string.format('cmd /c ""%s" -s -o "%s" "%s""', win_luac, win_out, win_in)
  local rc = os.execute(cmd)
  local ok = (rc == 0 or rc == true)
  if ok and exists_file(out_path) then
    return true, "luac"
  end

  -- Fallback: in-process dump (no strip)
  local chunk, err = loadfile(in_path)
  if not chunk then
    return false, "loadfile: " .. tostring(err)
  end
  local dumped = string.dump(chunk)
  local f, ferr = io.open(out_path, "wb")
  if not f then
    return false, "write: " .. tostring(ferr)
  end
  f:write(dumped)
  f:close()
  return true, "dump"
end

local jobs = {}
local function add_job(rel_dir, pattern)
  local in_dir = src .. "/" .. rel_dir
  local names = list_files(in_dir, pattern)
  for _, name in ipairs(names) do
    jobs[#jobs + 1] = {
      rel = rel_dir .. "/" .. name,
      inp = in_dir .. "/" .. name,
      out = out_root .. "/" .. rel_dir .. "/" .. to_luac_name(name),
    }
  end
end

add_job("tbx", "*.lua")
add_job("xml", "*.lua")
add_job("app/net/ProtoMsg", "*_pb.lua")
add_job("app/net/ProtoLua", "*.lua")

print("=== compile_bytecode ===")
print("ROOT=" .. ROOT)
print("OUT=" .. out_root)
print("LUAC=" .. LUAC)
print(string.format("jobs: %d", #jobs))

ensure_dir(out_root)
local t0 = os.clock()
local ok_n, err_n = 0, 0
local via_luac, via_dump = 0, 0
local errors = {}
for i, job in ipairs(jobs) do
  local ok, how = compile_one(job.inp, job.out)
  if ok then
    ok_n = ok_n + 1
    if how == "luac" then via_luac = via_luac + 1 else via_dump = via_dump + 1 end
  else
    err_n = err_n + 1
    errors[#errors + 1] = job.rel .. ": " .. tostring(how)
    if err_n <= 10 then
      print("[FAIL] " .. job.rel .. " " .. tostring(how))
    end
  end
  if (i % 50) == 0 then
    print(string.format("  ... %d/%d", i, #jobs))
  end
end
local dt = (os.clock() - t0) * 1000
print(string.format("done: %d ok (%d luac -s, %d string.dump), %d err, wall %.0f ms",
  ok_n, via_luac, via_dump, err_n, dt))
if err_n > 0 then
  print("first errors:")
  for i = 1, math.min(10, #errors) do
    print("  " .. errors[i])
  end
  os.exit(1)
end
os.exit(0)
