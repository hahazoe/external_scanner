-- Compile one Lua source to LuaJIT bytecode.
-- Usage: luajit.exe compile_lj_one.lua <in.lua> <out.luac>
local in_path = assert(arg[1], "usage: compile_lj_one.lua <in> <out>")
local out_path = assert(arg[2], "usage: compile_lj_one.lua <in> <out>")

local function ensure_dir(path)
  local d = path:match("^(.*)[/\\]")
  if not d or d == "" then return end
  os.execute('cmd /c if not exist "' .. d:gsub("/", "\\") .. '" mkdir "' .. d:gsub("/", "\\") .. '"')
end

local chunk, err = loadfile(in_path)
if not chunk then
  io.stderr:write("loadfile: " .. tostring(err) .. "\n")
  os.exit(1)
end

local dumped = string.dump(chunk, true)
if type(dumped) ~= "string" or #dumped < 3 then
  io.stderr:write("string.dump empty\n")
  os.exit(1)
end
if dumped:byte(1) ~= 0x1b or dumped:byte(2) ~= 0x4c or dumped:byte(3) ~= 0x4a then
  io.stderr:write(string.format("bad magic %02X %02X %02X\n",
    dumped:byte(1) or 0, dumped:byte(2) or 0, dumped:byte(3) or 0))
  os.exit(1)
end

ensure_dir(out_path)
local f, ferr = io.open(out_path, "wb")
if not f then
  io.stderr:write("write: " .. tostring(ferr) .. "\n")
  os.exit(1)
end
f:write(dumped)
f:close()
os.exit(0)
