"""CCDBREC1 streaming decoder. Layout matches debugview/recording_io.cpp.

iter_frames(path) retains the public dict API. compact=True yields Lua method
tuples in LUA_FIELDS order. Offsets are valid only for the same capture.
"""
import math
import os
import struct
from functools import lru_cache

MAGIC = b"CCDBREC1"
MIN_SUPPORTED_VERSION, VERSION = 5, 9
EVENT_CALL, EVENT_RETURN, EVENT_TAIL_RETURN = 1, 2, 3
EVENT_RESUME, EVENT_SUSPEND, EVENT_FRAME_BEGIN, EVENT_FRAME_END = 4, 5, 6, 7

HEADER = struct.Struct("<8sIQ")
BASE = struct.Struct("<QddII7fII")
OUTSIDE = struct.Struct("<QddII8fII")
ACTOR = struct.Struct("<ffI")
MEMORY = struct.Struct("<ff")
COUNTS = struct.Struct("<IIII")
U32 = struct.Struct("<I")
LUA = struct.Struct("<II4fIII")
CPP = struct.Struct("<fffII")
IO = struct.Struct("<fffI")
LINE5, LINE6 = struct.Struct("<iI"), struct.Struct("<iIf")
EVENT = struct.Struct("<IQdQIII")
EVENT_END = struct.Struct("<iII")
FRAME_FIELDS = ("publish_sequence begin_s end_s lua_frame_index render_frame_sequence "
                "period_ms drawscene_ms wall_ms cpu_ms script_ms c_ms outside_ms "
                "mem_kb hook_events flags actor_x actor_y actor_valid proc_ws_kb proc_private_kb").split()
LUA_FIELDS = "name kind flags self_ms incl_ms max_self_ms max_incl_ms started completed active".split()
CPP_FIELDS = "name total_ms max_ms last_ms calls call_sequence".split()
EVENT_FIELDS = ("event_sequence qpc time_seconds frame_sequence lua_thread_id os_thread_id "
                "method_id method_name depth type flags").split()


class CocosDbgFormatError(ValueError):
    pass


def _header(f):
    raw = f.read(HEADER.size)
    if len(raw) != HEADER.size:
        raise CocosDbgFormatError("truncated recording header")
    magic, version, count = HEADER.unpack(raw)
    if magic != MAGIC or not MIN_SUPPORTED_VERSION <= version <= VERSION:
        raise CocosDbgFormatError(f"invalid magic or unsupported recording version {version}")
    if count > 50_000_000:
        raise CocosDbgFormatError(f"implausible frame count {count}")
    return version, count


def header(path):
    with open(path, "rb") as f:
        return _header(f)


@lru_cache(maxsize=16384)
def _decode(raw):
    return raw.decode("utf-8", "replace")


def _string(f):
    length, = U32.unpack(f.read(4))
    if length > 0x100000:
        raise CocosDbgFormatError(f"invalid string length {length}")
    raw = f.read(length)
    if len(raw) != length:
        raise CocosDbgFormatError("truncated string")
    return _decode(raw) if length <= 512 else raw.decode("utf-8", "replace")


def _frame(f, version, compact):
    offset = f.tell()
    read = f.read
    if version == 5:
        values = BASE.unpack(read(BASE.size))
        values = values[:11] + (0.,) + values[11:]
    else:
        values = OUTSIDE.unpack(read(OUTSIDE.size))
    values += ACTOR.unpack(read(ACTOR.size)) if version >= 7 else (0., 0., 0)
    values += MEMORY.unpack(read(MEMORY.size)) if version >= 8 else (0., 0.)
    frame = dict(zip(FRAME_FIELDS, values))
    frame["offset"] = offset
    if not all(map(math.isfinite, values)) or any(v < 0 for v in values[5:12]):
        raise CocosDbgFormatError("invalid frame timing")
    nl, nc, lines, events = COUNTS.unpack(read(COUNTS.size))
    if nl > 1_000_000 or nc > 100_000 or lines > 1_000_000 or events > 10_000_000:
        raise CocosDbgFormatError("implausible section counts")
    unpack = LUA.unpack
    size = LUA.size
    lua = [(_string(f), *unpack(read(size))) for _ in range(nl)]
    frame["lua_methods"] = lua if compact else [dict(zip(LUA_FIELDS, m)) for m in lua]
    frame["cpp_methods"] = [
        dict(zip(CPP_FIELDS, (_string(f), *CPP.unpack(read(CPP.size))))) for _ in range(nc)]
    count = U32.unpack(read(4))[0] if version >= 9 else 0
    if count > 100_000:
        raise CocosDbgFormatError("implausible file_io count")
    frame["file_io"] = [
        dict(zip(("path", "total_ms", "max_ms", "last_ms", "calls"),
                 (_string(f), *IO.unpack(read(IO.size))))) for _ in range(count)]
    frame["lua_lines"] = []
    for _ in range(lines):
        src, name = _string(f), _string(f)
        line, samples, ms = (LINE6.unpack(read(LINE6.size)) if version >= 6
                             else (*LINE5.unpack(read(LINE5.size)), 0.))
        frame["lua_lines"].append(dict(source=src, function_name=name, line=line,
                                       samples=samples, line_ms=ms))
    frame["trace_events"] = [
        dict(zip(EVENT_FIELDS, (*EVENT.unpack(read(EVENT.size)), _string(f),
                                *EVENT_END.unpack(read(EVENT_END.size))))) for _ in range(events)]
    return frame


def _checked(f, version, compact, index):
    try:
        return _frame(f, version, compact)
    except (struct.error, CocosDbgFormatError) as exc:
        raise CocosDbgFormatError(f"frame {index}, offset {f.tell()}: {exc}") from exc


def iter_frames(path, *, compact=False):
    with open(path, "rb", buffering=1024 * 1024) as f:
        version, count = _header(f)
        for index in range(count):
            yield _checked(f, version, compact, index + 1)
        try:
            images, = U32.unpack(f.read(4))
            if images > 100_000:
                raise CocosDbgFormatError("invalid preview count")
            for _ in range(images):
                _, width, height, length = COUNTS.unpack(f.read(COUNTS.size))
                if not (0 < width <= 2048 and 0 < height <= 2048 and length == width * height * 4):
                    raise CocosDbgFormatError("invalid preview dimensions")
                f.seek(length, os.SEEK_CUR)
        except struct.error as exc:
            raise CocosDbgFormatError("truncated preview table") from exc
        if f.tell() != os.fstat(f.fileno()).st_size:
            raise CocosDbgFormatError("truncated preview or trailing bytes")


def read_at(f, version, offset):
    """Read one full frame at a previously recorded byte offset."""
    f.seek(offset)
    return _checked(f, version, False, f"at {offset}")
