"""Resolve recorded Lua definitions within a read-only source tree."""
import os
import re
from collections import defaultdict
from pathlib import Path

SYMBOL = re.compile(r'^(.*?\.luac?)(?:"\])?:(-?\d+):(?:Lua|main):([^#]+)', re.I)
DECLARATION = re.compile(
    r"^(?P<indent>\s*)(?:local\s+)?(?:function\s+([\w.:]+)\s*\(|([\w.:]+)\s*=\s*function\s*\()")
CHECKS = (
    (r"\{\s*\.\.\.\s*\}", "检查可变参数是否每次建表，能否只取首参"),
    (r"\bstring\.(?:find|sub|match|split)\s*\(", "检查重复解析，核对分隔符、缓存键及结果是否被修改"),
    (r"\b(?:dump|print|printf|debug\.traceback)\s*\(", "调试输出是否可关，参数是否仍在构造"),
    (r"\b(?:table\.sort|clone|deepcopy|deepCopy|table\.deepcopy)\s*\(", "数据未变时能否跳过排序或复制"),
    (r"\b(?:string\.format|table\.concat|string\.gsub)\s*\(", "相同输入是否反复构造字符串"),
    (r"[:.](?:setString|setText|setTitleString|setVisible|setNameString)\s*\(", "显示值未变时能否跳过刷新"),
    (r"\b(?:require|dofile|loadfile)\s*\(|:(?:addImage|loadTexture|create)\s*\(", "检查同步加载、创建次数和复用条件"),
    (r"\breturn\s*\{", "检查临时表分配及调用方是否持有或修改结果"),
)
GETTER = re.compile(r"\b(?:[\w.]+[:.](?:get|is|has|headerRoot|size)\w*|tonumber|tostring)\([^()]*\)")


def function_lines(lines, start, indent):
    """Bounded text search only. Stop at a possible function boundary."""
    for pos, raw in enumerate(lines[start:start+200], start+1):
        if re.search(r"\[=*\[", raw):
            break
        code = re.sub(r'''("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|--.*''',
                      lambda m: "''" if m[1] else "", raw)
        if not code.strip():
            continue
        if (len(code) - len(code.lstrip()) <= len(indent)
                or re.search(r"\bfunction\b", code)):
            break
        yield pos, code


def review(body):
    found, calls, locals_seen = {}, defaultdict(list), {}
    shadow = None
    for pos, code in body:
        local = re.match(r"\s*local\s+(\w+)\s*=\s*(.+)", code)
        if local and GETTER.search(local[2]) and "''" not in code:
            key = local.groups()
            if key in locals_seen and not shadow:
                shadow = f"L{locals_seen[key]}/{pos} 重复声明 {key[0]}，检查首次查询结果是否使用"
            locals_seen[key] = pos
        for expr, prompt in CHECKS:
            if prompt not in found and re.search(expr, code):
                found[prompt] = pos
        for call in GETTER.findall(code):
            if "''" not in call:
                calls[call].append(pos)
    repeated = [(key, rows) for key, rows in calls.items() if len(rows) > 1]
    hints = []
    if shadow:
        hints.append(shadow)
    elif repeated:
        key, rows = max(repeated, key=lambda item: len(item[1]))
        hints.append(f"L{rows[0]}/{rows[1]} {key} 多处出现，核对分支、状态变化与局部复用")
    for _, prompt in CHECKS:
        if prompt in found:
            hints.append(f"L{found[prompt]} {prompt}")
    for pos, code in body:
        if re.search(r"\b(?:for|while)\s+", code):
            hints.append(f"L{pos} 检查每次遍历规模和可跳过的对象")
            break
    # Generic loop and getter matches alone provide weaker evidence.
    return hints[:2], bool(shadow or found)


class SourceMap:
    def __init__(self, root=None):
        self.root = Path(root or os.getenv("YZST_LUA_ROOT") or "E:/YSZT_lua_decrypted")
        self.available = self.root.is_dir()
        self.cache = {}
        self.bodies = {}
        self.by_filename = None

    def locate(self, name):
        match = SYMBOL.match(name)
        if not match:
            return dict(status="符号缺路径")
        path, recorded, function = match.groups()
        recorded = int(recorded)
        path = path.removeprefix('[string "').lstrip("@").replace("\\", "/")
        path = re.sub(r"\.luac?$", ".lua", path, flags=re.I)
        # Never open a path supplied directly by a recording.
        anchored = re.search(r"(?:^|/)((?:src|res)/.+)$", path, re.I)
        rel = anchored[1] if anchored else "src/" + path
        if any(p in ("", ".", "..") or ":" in p or "..." in p or "\0" in p for p in rel.split("/")):
            return dict(status="路径截断或无效")
        result = dict(path=rel, recorded=recorded, status="未找到文件")
        if not self.available:
            return result
        try:
            root = self.root.resolve()
            file = (root / rel).resolve()
            if "/" not in path:
                if self.by_filename is None:
                    self.by_filename = defaultdict(list)
                    for tree in ("src", "res"):
                        for candidate in (root / tree).rglob("*.lua"):
                            self.by_filename[candidate.name.lower()].append(candidate)
                matches = self.by_filename[path.lower()]
                if len(matches) > 1:
                    result["status"] = "同名文件多处"
                    return result
                if matches:
                    file = matches[0].resolve()
                    result.update(path=matches[0].relative_to(root).as_posix(),
                                  inferred=matches[0] != root / rel)
            if not file.is_relative_to(root) or not file.is_file():
                return result
            if file not in self.cache:
                lines = file.read_text(encoding="utf-8-sig", errors="replace").splitlines()
                definitions = defaultdict(list)
                for pos, raw in enumerate(lines, 1):
                    decl = DECLARATION.match(raw)
                    if decl:
                        key = re.split(r"[:.]", decl[2] or decl[3])[-1]
                        definitions[key].append((pos, decl[1]))
                self.cache[file] = lines, definitions
            lines, definitions = self.cache[file]
        except (OSError, ValueError, RuntimeError):
            result["status"] = "源码不可读"
            return result
        choices = definitions.get(re.split(r"[:.]", function)[-1], [])
        exact = [pair for pair in choices if pair[0] == recorded]
        if not exact and len(choices) != 1:
            result["status"] = "同名多处" if choices else "定义未核对"
            return result
        pos, indent = (exact or choices)[0]
        self.bodies[name] = list(function_lines(lines, pos, indent))
        hints, specific = review(self.bodies[name])
        result.update(line=pos, status="定义行吻合" if exact else "同名移行，需核对",
                      hints=hints, specific=specific)
        return result

    def callsites(self, target, candidates):
        """Same-frame inclusive spike plus a textual call site. Never infer a stack."""
        match = SYMBOL.match(target)
        if not self.available or not match:
            return []
        token = re.split(r"[:.]", match[3])[-1]
        if not token.isidentifier():
            return []
        pattern = re.compile(r"\b" + re.escape(token) + r"\s*\(")
        found = []
        for name, delta in candidates:
            if name == target:
                continue
            src = self.locate(name)
            if src["status"] != "定义行吻合":
                continue
            for line, code in self.bodies[name]:
                if pattern.search(code):
                    found.append(dict(name=name, line=line, path=src["path"], incl_delta_ms=delta))
                    break
            if len(found) == 2:
                break
        return found
