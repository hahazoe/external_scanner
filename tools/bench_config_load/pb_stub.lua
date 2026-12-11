-- Minimal pb stub for standalone Lua 5.1 so ProtoLua + *_pb.lua can load.
-- Enough for Descriptor / Message construction (TagBytes needs real varint).

local pb = {}

local function encode_varint(write, value)
  local v = math.floor(tonumber(value) or 0)
  if v < 0 then
    -- signed varint (two's complement, up to 10 bytes) for negative ints
    local n = v
    for _ = 1, 9 do
      local low = n % 128
      if low < 0 then low = low + 128 end
      write(string.char(low + 128))
      -- arithmetic right-shift approximation for negative
      n = math.floor(n / 128)
      if n == -1 then
        break
      end
    end
    write(string.char(1))
    return
  end
  while v >= 128 do
    write(string.char((v % 128) + 128))
    v = math.floor(v / 128)
  end
  write(string.char(v))
end

local function varint_size(value)
  local v = math.floor(tonumber(value) or 0)
  if v < 0 then
    return 10
  end
  local n = 1
  while v >= 128 do
    v = math.floor(v / 128)
    n = n + 1
  end
  return n
end

local function decode_varint(buffer, pos)
  local result = 0
  local shift = 1
  while true do
    pos = pos + 1
    local b = string.byte(buffer, pos)
    if not b then
      error("Truncated varint")
    end
    if b < 128 then
      return result + b * shift, pos
    end
    result = result + (b - 128) * shift
    shift = shift * 128
  end
end

pb.varint_encoder = encode_varint
pb.signed_varint_encoder = encode_varint
pb.varint_encoder64 = encode_varint
pb.signed_varint_encoder64 = encode_varint

pb.varint_decoder = decode_varint
pb.signed_varint_decoder = decode_varint
pb.varint_decoder64 = decode_varint
pb.signed_varint_decoder64 = decode_varint

pb.varint_size = varint_size

pb.zig_zag_encode32 = function(n)
  n = math.floor(tonumber(n) or 0)
  if n >= 0 then
    return n * 2
  end
  return -n * 2 - 1
end

pb.zig_zag_decode32 = function(n)
  n = math.floor(tonumber(n) or 0)
  local low = n % 2
  local half = math.floor(n / 2)
  if low == 0 then
    return half
  end
  return -half - 1
end

pb.zig_zag_encode64 = pb.zig_zag_encode32
pb.zig_zag_decode64 = pb.zig_zag_decode32

pb.read_tag = function(buffer, pos)
  return decode_varint(buffer, pos)
end

pb.struct_pack = function(write, fmt, value)
  -- load-time only; Message() does not pack. Keep callable.
  write(tostring(value or ""))
end

pb.struct_unpack = function(fmt, buffer, pos)
  return 0, pos
end

return pb
