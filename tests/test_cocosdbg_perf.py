"""End-to-end fixtures, independent of real game data and the production encoder."""
import contextlib
import io
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SKILL = ROOT / ".agents" / "skills" / "cocosdbg-perf-analysis"
S = SKILL / "scripts"
sys.path.insert(0, str(S))

import perf
from capture_metrics import describe, symbol
from cocosdbg_reader import CocosDbgFormatError, iter_frames, read_at
from compare_runs import align, legacy


def string(s):
    b = s.encode()
    return struct.pack("<I", len(b)) + b


def fixture(version=9, periods=(50, 60, 110), paths=("a", "b", "c"), flags=0, gap=0):
    buf = bytearray(struct.pack("<8sIQ", b"CCDBREC1", version, len(periods)))

    def put(fmt, *args):
        buf.extend(struct.pack("<"+fmt, *args))

    t = 100.
    for i, ms in enumerate(periods):
        seq = 300+i+(gap if i else 0)
        put("QddII6f", seq, t, t+ms/1000, i, i, ms, ms-1, 6, 6, 2, 4)
        if version >= 6:
            put("f", .25)
        put("fII", 120, 10, flags if i == 1 else 0)
        if version >= 7:
            put("ffI", 7, 8, 1)
        if version >= 8:
            put("ff", 9, 10)
        put("IIII", 2, 3, 1, 2)
        buf.extend(string('[string "app/scene/GameScene.luac"]:42:Lua:loadSceneMap#123'))
        put("II4fIII", 1, 0, 2, 6, 1, 3, 2, 2, 0)
        buf.extend(string("[C]:Action#dead"))
        put("II4fIII", 2, 0, 4, 4, 4, 4, 1, 1, 0)
        for stage, value in (("cc.Scene:render", 30), ("cc.Renderer:render", 23),
                             ("FileUtilsWin32:getData", 1)):
            buf.extend(string(stage))
            put("fffII", value, value, value, 1, 0)
        if version >= 9:
            put("I", 1)
            buf.extend(string(paths[i]))
            put("fffI", 1, 1, 1, 1)
        buf.extend(string("a")+string("f"))
        put("iI", -1, 3)
        if version >= 6:
            put("f", .5)
        for event in (1, 2):
            put("IQdQIII", i*2+event, 100, t, seq, 1, 2, 3)
            buf.extend(string("call"))
            put("iII", -1, event, 0)
        t += ms/1000
    put("IIIIII", 1, 0, 1, 1, 4, 0)
    return bytes(buf)


class PerfTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.path = self.dir/"sample.cocosdbg"
        self.path.write_bytes(fixture())
        self.out = self.dir/"report"

    def run_cli(self, script, *args):
        return subprocess.run([sys.executable, S/script, *args],
                              cwd=self.dir, capture_output=True, check=True).stdout

    def scan(self, **kwargs):
        self.path.write_bytes(fixture(**kwargs))
        with contextlib.redirect_stdout(io.StringIO()):
            return perf.analyze(self.path, self.out)

    def test_layout(self):
        for v in range(5, 10):
            with self.subTest(v=v):
                self.path.write_bytes(fixture(v))
                a, b, c = iter_frames(self.path)
                self.assertEqual(c["outside_ms"], .25 if v >= 6 else 0)
                self.assertEqual(c["actor_x"], 7 if v >= 7 else 0)
                self.assertEqual(c["proc_private_kb"], 10 if v >= 8 else 0)
                self.assertEqual(len(c["file_io"]), int(v >= 9))
                self.assertEqual(b["lua_lines"][0]["line"], -1)
                self.assertEqual(a["lua_lines"][0]["line_ms"], .5 if v >= 6 else 0)
                self.assertEqual(c["trace_events"][1]["depth"], -1)
                with self.path.open("rb") as src:
                    self.assertEqual(b, read_at(src, v, b["offset"]))
                self.assertEqual(self.scan(version=v)["n"], 3)

    def test_corruption(self):
        valid = fixture()
        for buf in (valid[:3], valid[:141], valid[:-1], valid+b"x", fixture(10),
                    b"x"+valid[1:], fixture(periods=(float("nan"),))):
            self.path.write_bytes(buf)
            with self.assertRaises(CocosDbgFormatError):
                list(iter_frames(self.path))

    def test_statistics(self):
        d = self.scan(flags=0x110)
        self.assertEqual(d["tail"]["50"]["count"], 2)
        self.assertEqual(d["tail"]["50"]["excess_ms"], 70)
        self.assertAlmostEqual(d["fps"], 3/.22)
        self.assertEqual(d["watch"]["map"]["calls"], 6)
        self.assertEqual(d["watch"]["map"]["repeated"], 3)
        self.assertEqual(d["watch"]["map"]["slow50"], 2)
        self.assertEqual(d["watch"]["action"]["per_frame"], 4)
        self.assertEqual(d["stats"]["scene_ms"]["mean"], 30)
        self.assertEqual(d["stats"]["submit_ms"]["mean"], 23)
        self.assertEqual(max(d["errors"].values()), 0.)
        self.assertEqual(d["flags"], {"LINE_CAPTURED": 1, "FILE_IO_LIMITED": 1})
        self.assertEqual([x["seq"] for x in d["anchors"]], [300, 302])
        self.assertEqual(describe([2, 1])["p50"], 1)
        self.assertEqual(symbol('[string "src/a.lua"]:4:Lua:foo#1'), "a.foo")

    def test_routes(self):
        left = self.scan()
        groups, reason = align(left, self.scan())
        self.assertFalse(reason)
        self.assertEqual(groups[0]["before"]["counts"]["50"], 1)
        self.assertEqual(groups[0]["after"]["n"], 2)
        for change in (dict(paths=("a", "a", "c")), dict(paths=("b", "a", "c")),
                       dict(gap=2), dict(periods=(51, 100, 110)),
                       dict(flags=256), dict(paths=("a", "b2", "c")), dict(version=8)):
            self.assertTrue(align(left, self.scan(**change))[1], change)

    def test_legacy_missing_and_bad_export(self):
        txt = self.dir/"old_analyze.txt"
        self.run_cli("analyze_capture.py", self.path, txt)
        self.assertTrue(legacy(txt)["warnings"])
        (self.dir/"old_spikes.csv").write_text("bad\n1", encoding="utf-8")
        self.assertFalse(legacy(txt)["tail"])

    def test_valid_sparse_export(self):
        self.path.write_bytes(fixture(periods=(30, 60, 110)))
        txt = self.dir/"base_analyze.txt"
        self.run_cli("analyze_capture.py", self.path, txt)
        (self.dir/"base_spikes.csv").write_text(
            "帧号,相对秒,帧间隔ms,主要独占方法与耗时ms及次数,读取路径列表,getData次数,Scene渲染ms\n"
            "301,0.03,60,C.loadSceneMap=1,b,1,30\n"
            "302,0.09,110,C.loadSceneMap=1,c,1,30\n", encoding="utf-8-sig")
        d = legacy(txt)
        self.assertEqual(d["tail"]["50"]["count"], 2)
        self.assertEqual(d["tail"]["100"]["count"], 1)
        self.assertEqual(d["anchors"][1]["before"]["50"], 1)
        self.assertNotIn("33.33", d["tail"])

    def test_legacy_leaderboards(self):
        txt = self.dir/"old_report.txt"
        self.run_cli("analyze_capture.py", self.path, txt)
        with txt.open("a", encoding="utf-8") as f:
            f.write("  max_self=41.93   total_self=305.5   started=1288   [C] [C]:onRide#0103DA30\\n")
        methods = legacy(txt)["watch"]
        self.assertEqual(methods["C.Action"]["per_frame"], 4)
        self.assertEqual(methods["C.Action"]["calls"], 3)
        self.assertEqual(methods["C.onRide"]["self_ms"], 305.5)
        self.assertNotIn("per_frame", methods["C.onRide"])

    def test_cli_roundtrip(self):
        self.run_cli("perf.py", "analyze", self.path, "--out", self.out, "--watch", "other=C.Action",
                     "--spike-ms", "100", "--window", ".1")
        d = perf.load(self.out)
        self.assertEqual(d["spike_count"], 1)
        self.assertEqual(d["watch"]["other"]["calls"], 3)
        self.assertIn(b"seq=301", self.run_cli("perf.py", "inspect", self.path, "301", "--index", self.out))
        self.path.write_bytes(fixture()[:-2])
        with self.assertRaises(ValueError):
            perf.analyze(self.path, self.out)
        self.assertEqual(perf.load(self.out), d)
        with self.assertRaises(ValueError):
            perf.inspect(self.path, [301], self.out)
        self.path.unlink()
        self.run_cli("perf.py", "compare", self.out, self.out/"summary.json", "--out", self.dir)
        result = json.loads((self.dir/"comparison.json").read_text(encoding="utf-8"))
        self.assertEqual(result["metrics"][0]["change_pct"], 0)

    def test_compatibility(self):
        txt = self.dir/"out.txt"
        for name in ("analyze_capture", "caller_attribution", "trace_analysis",
                     "correlation_analysis", "periodic_coverage", "spike_breakdown"):
            with self.subTest(name=name):
                self.run_cli(name+".py", self.path, txt)
                self.assertTrue(txt.stat().st_size)
                txt.unlink()
        self.run_cli("caller_attribution.py", self.path, txt, "self=Action,3")
        self.assertIn("spike frames: 3", txt.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
