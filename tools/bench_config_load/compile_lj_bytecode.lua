-- Compile YZST lua sources to LuaJIT bytecode under build/generated/yzst_ljbc/
-- Must be run with the patched int64 LuaJIT (illegal-escape tolerant).
-- Usage: luajit.exe compile_lj_bytecode.lua
-- Env: YZST_LUA_ROOT, LJBC_OUT

local function dirname(path)
  local d = path:match("^(.*)[/\\]")
  if not d or d == "" then return "." end
  return d
end

local function abspath(path)
  local f = io.popen('cd /d "' .. path:gsub("/", "\\") .. '" 2>nul & cd')
  if not f then return path end
  local abs = f:read("*l")
  f:close()
  if abs and abs ~= "" then return abs end
  return path
end

local script_path = (arg and arg[0]) or "compile_lj_bytecode.lua"
local script_dir = abspath(dirname(script_path))
local repo_root = abspath(script_dir .. "\\..\\..")
local out_root = (os.getenv("LJBC_OUT") or (repo_root .. "\\build\\generated\\yzst_ljbc"))
  :gsub("\\", "/")

local ROOT = (os.getenv("YZST_LUA_ROOT") or "E:/YZST_lua_decrypted"):gsub("\\", "/")
local src = ROOT .. "/src"

local function exists_file(path)
  local f = io.open(path, "rb")
  if not f then return false end
  f:close()
  return true
end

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

-- In-process dump via this LuaJIT: produces \x1bLJ bytecode.
local function compile_one(in_path, out_path)
  ensure_dir(dirname(out_path))
  local chunk, err = loadfile(in_path)
  if not chunk then
    return false, "loadfile: " .. tostring(err)
  end
  local dumped = string.dump(chunk, true)
  if type(dumped) ~= "string" or #dumped < 3 then
    return false, "string.dump empty"
  end
  if dumped:byte(1) ~= 0x1b or dumped:byte(2) ~= 0x4c or dumped:byte(3) ~= 0x4a then
    return false, string.format("bad magic %02X %02X %02X",
      dumped:byte(1) or 0, dumped:byte(2) or 0, dumped:byte(3) or 0)
  end
  local f, ferr = io.open(out_path, "wb")
  if not f then
    return false, "write: " .. tostring(ferr)
  end
  f:write(dumped)
  f:close()
  return true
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
add_job("Config", "*.lua")
add_job("app/net/ProtoMsg", "*_pb.lua")
add_job("app/net/ProtoLua", "*.lua")

print("=== compile_lj_bytecode ===")
print("ROOT=" .. ROOT)
print("OUT=" .. out_root)
print(string.format("jobs: %d", #jobs))
print("jit=" .. tostring(jit and jit.version or "no-jit"))

ensure_dir(out_root)
local t0 = os.clock()
local ok_n, err_n = 0, 0
local errors = {}
for i, job in ipairs(jobs) do
  local ok, how = compile_one(job.inp, job.out)
  if ok then
    ok_n = ok_n + 1
  else
    err_n = err_n + 1
    errors[#errors + 1] = job.rel .. ": " .. tostring(how)
    if err_n <= 15 then
      print("[FAIL] " .. job.rel .. " " .. tostring(how))
    end
  end
  if (i % 50) == 0 then
    print(string.format("  ... %d/%d", i, #jobs))
  end
end
local dt = (os.clock() - t0) * 1000
print(string.format("done: %d ok, %d err, wall %.0f ms", ok_n, err_n, dt))
if err_n > 0 then
  print("first errors:")
  for i = 1, math.min(10, #errors) do
    print("  " .. errors[i])
  end
  os.exit(1)
end
os.exit(0)
