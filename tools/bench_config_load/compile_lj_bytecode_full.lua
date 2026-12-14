-- Compile entire YZST decrypted src tree to LuaJIT bytecode (.luac).
-- Run with patched int64 LuaJIT: luajit.exe compile_lj_bytecode_full.lua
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

local script_path = (arg and arg[0]) or "compile_lj_bytecode_full.lua"
local script_dir = abspath(dirname(script_path))
local repo_root = abspath(script_dir .. "\\..\\..")
local out_root = (os.getenv("LJBC_OUT")
  or (repo_root .. "\\build\\generated\\yzst_ljbc_full")):gsub("\\", "/")

local ROOT = (os.getenv("YZST_LUA_ROOT") or "E:/YSZT_lua_decrypted"):gsub("\\", "/")
local src = ROOT .. "/src"

local function ensure_dir(path)
  local win = path:gsub("/", "\\")
  os.execute('cmd /c if not exist "' .. win .. '" mkdir "' .. win .. '"')
end

local function list_lua_recursive(root)
  local cmd = 'cmd /c dir /s /b "' .. root:gsub("/", "\\") .. '\\*.lua" 2>nul'
  local f = io.popen(cmd)
  local paths = {}
  if not f then return paths end
  for line in f:lines() do
    if line and line ~= "" then
      paths[#paths + 1] = line:gsub("\\", "/")
    end
  end
  f:close()
  table.sort(paths)
  return paths
end

local function rel_from(full, root)
  local r = root:gsub("\\", "/"):gsub("/$", "")
  local f = full:gsub("\\", "/")
  if f:sub(1, #r + 1):lower() == (r .. "/"):lower() then
    return f:sub(#r + 2)
  end
  return f
end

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

print("=== compile_lj_bytecode_full ===")
print("ROOT=" .. ROOT)
print("OUT=" .. out_root)
print("jit=" .. tostring(jit and jit.version or "no-jit"))

local files = list_lua_recursive(src)
print(string.format("jobs: %d", #files))
ensure_dir(out_root)

local t0 = os.clock()
local ok_n, err_n = 0, 0
local errors = {}
for i, inp in ipairs(files) do
  local rel = rel_from(inp, src)
  local out = out_root .. "/" .. (rel:gsub("%.lua$", ".luac"))
  local ok, how = compile_one(inp, out)
  if ok then
    ok_n = ok_n + 1
  else
    err_n = err_n + 1
    errors[#errors + 1] = rel .. ": " .. tostring(how)
    if err_n <= 20 then
      print("[FAIL] " .. rel .. " " .. tostring(how))
    end
  end
  if (i % 100) == 0 then
    print(string.format("  ... %d/%d ok=%d err=%d", i, #files, ok_n, err_n))
  end
end
local dt = (os.clock() - t0) * 1000
print(string.format("done: %d ok, %d err, wall %.0f ms", ok_n, err_n, dt))
if err_n > 0 then
  print("first errors:")
  for i = 1, math.min(15, #errors) do
    print("  " .. errors[i])
  end
  -- still exit 0 if majority ok; deploy will skip missing
  if ok_n == 0 then os.exit(1) end
end
os.exit(0)
