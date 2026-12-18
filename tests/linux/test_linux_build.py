"""Tests of the Linux build (linux/build.sh): tools/make_linux.py's game folder and DLL check, tools/host_toolchain.py,
and the order of tools/port_build.py's first steps on a fresh tree.

  python3 tests/linux/test_linux_build.py

The compile check (MSVC's headers after clang's own) runs when tools/llvm and tools/winsdk are there (linux/build.sh
setup), and is skipped otherwise. Nothing is written into the repository.
"""
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import host_toolchain  # noqa: E402
import make_linux  # noqa: E402


def pe(machine, wine=False):
    """A minimal PE image: MZ, e_lfanew 0x80, the PE signature and machine."""
    b = bytearray(0x200)
    b[0:2] = b"MZ"
    b[0x3C:0x40] = (0x80).to_bytes(4, "little")
    if wine:
        b[0x40:0x50] = b"Wine builtin DLL"
    b[0x80:0x84] = b"PE\0\0"
    b[0x84:0x86] = machine.to_bytes(2, "little")
    return bytes(b)


class Temp(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="gt4_linux_test_"))
        self.addCleanup(shutil.rmtree, self.dir, True)

    def file(self, rel, data=b"x"):
        p = self.dir / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        return p


class CompilerCheck(Temp):
    """make_linux.py packs only Microsoft's 64-bit d3dcompiler_47.dll: Wine's own can't build all the shaders."""

    def test_microsoft_x64_passes(self):
        self.assertIsNone(make_linux.compiler_problem(str(self.file("ms.dll", pe(0x8664)))))

    def test_wine_builtin_refused(self):
        self.assertIn("Wine", make_linux.compiler_problem(str(self.file("wine.dll", pe(0x8664, wine=True)))))

    def test_32bit_refused(self):
        self.assertIn("64-bit", make_linux.compiler_problem(str(self.file("x86.dll", pe(0x14C)))))

    def test_not_a_dll_refused(self):
        self.assertIsNotNone(make_linux.compiler_problem(str(self.file("junk.dll", b"not a dll" * 100))))

    def test_missing_refused(self):
        self.assertIsNotNone(make_linux.compiler_problem(str(self.dir / "none.dll")))
        self.assertIsNotNone(make_linux.compiler_problem(None))

    def test_real_dll(self):
        dll = ROOT / "tools" / "d3dcompiler" / "x64" / "d3dcompiler_47.dll"
        if not dll.is_file():
            self.skipTest("no tools/d3dcompiler (linux/build.sh setup)")
        self.assertIsNone(make_linux.compiler_problem(str(dll)))


class GameFolder(Temp):
    """make_linux.py --into: the release's layout, written over a folder the player already uses."""

    def files(self, dll=None, without=()):
        launcher = self.dir / "published"
        for rel in make_linux.LAUNCHER_NEEDS + ("Photino.Native.pdb",):
            if rel not in without:
                self.file(f"published/{rel}", rel.encode())
        fonts = self.dir / "fonts"
        self.file("fonts/a.otf", b"font")
        return make_linux.game_files(str(self.file("gt4pc.exe", b"exe")), dll or str(self.file("ms.dll", pe(0x8664))),
                                     str(fonts), [(str(self.file("README.md", b"readme")), "README.md")], str(launcher))

    def test_layout_and_kept_files(self):
        files, problem = self.files()
        self.assertIsNone(problem)
        game = self.dir / "game"
        self.file("game/gt4.ini", b"disc = /x.iso\n")
        self.file("game/memcard/port0/save", b"save")
        self.file("game/launcher/old.js", b"stale")
        with redirect_stdout(StringIO()):
            make_linux.write_into(str(game), "9.9.9", files)
        self.assertEqual((game / "gt4.ini").read_bytes(), b"disc = /x.iso\n")
        self.assertEqual((game / "memcard/port0/save").read_bytes(), b"save")
        self.assertFalse((game / "launcher/old.js").exists(), "files of an older launcher stay")
        self.assertFalse((game / "launcher/Photino.Native.pdb").exists())
        self.assertEqual((game / "version.txt").read_text(), "9.9.9")
        self.assertEqual((game / "d3dcompiler_47.dll").read_bytes(), pe(0x8664))
        self.assertTrue((game / "fonts/a.otf").is_file())
        for exe in ("play.sh", "launcher/GT4Launcher", "launcher/Photino.Native.so"):
            self.assertTrue(os.stat(game / exe).st_mode & stat.S_IXUSR, f"{exe} can't run")
        self.assertNotIn(b"\r\n", (game / "play.sh").read_bytes())
        out = StringIO()
        with redirect_stdout(out):
            make_linux.write_into(str(game), "9.9.9", files)
        self.assertIn(" 0 changed", out.getvalue())

    def test_wine_dll_stops_it(self):
        files, problem = self.files(str(self.file("wine.dll", pe(0x8664, wine=True))))
        self.assertIsNone(files)
        self.assertIn("Wine", problem)

    def test_incomplete_launcher_stops_it(self):
        files, problem = self.files(without=("Photino.Native.so",))
        self.assertIsNone(files)
        self.assertIn("Photino.Native.so", problem)


class HostToolchain(Temp):
    def test_llvm_names(self):
        with mock.patch.dict(os.environ, {"GT4_LLVM": str(self.dir)}):
            name = host_toolchain.llvm("clang").name
        self.assertEqual(name, "clang.exe" if os.name == "nt" else "clang")

    def test_xwin_headers_in_order(self):
        for d in ("sdk/include/um", "sdk/include/shared", "sdk/include/ucrt", "crt/include"):
            (self.dir / d).mkdir(parents=True)
        with mock.patch.dict(os.environ, {"GT4_WINSDK": str(self.dir)}):
            dirs = host_toolchain.include_dirs()
        self.assertEqual([Path(d).relative_to(self.dir).as_posix() for d in dirs],
                         ["sdk/include/um", "sdk/include/shared", "sdk/include/ucrt", "crt/include"])

    def test_runtime_takes_sdk_headers_after_clangs(self):
        """MSVC's <emmintrin.h> declares _mm_* as functions nothing defines: with -I it won over clang's and gt4pc.exe
        failed to link (__mm_set_ss, __mm_sqrt_ss, ...)."""
        import port_link
        for d in ("sdk/include/um", "sdk/include/shared", "sdk/include/ucrt", "crt/include"):
            (self.dir / d).mkdir(parents=True)
        port_link.sdk_headers.cache_clear()
        self.addCleanup(port_link.sdk_headers.cache_clear)
        with mock.patch.dict(os.environ, {"GT4_WINSDK": str(self.dir)}):
            args = port_link.rt_args(ROOT / "src" / "game" / "runtime" / "rt.c")
        self.assertFalse([a for a in args if a.startswith("-I") and str(self.dir) in a])
        self.assertEqual(args.count("-idirafter"), 4)

    def test_runtime_intrinsics_compile_inline(self):
        """The real thing: src/game/runtime/rt.c with the runtime's arguments leaves no _mm_* call to link."""
        import port_link
        clang, nm = host_toolchain.llvm("clang"), host_toolchain.llvm("llvm-nm")
        sdk = host_toolchain.xwin_root()
        if not clang.exists() or not nm.exists() or (sdk is not None and not (sdk / "crt" / "include").is_dir()):
            self.skipTest("no tools/llvm or tools/winsdk (linux/build.sh setup)")
        src = ROOT / "src" / "game" / "runtime" / "rt.c"
        obj = self.dir / "rt.o"
        args = [a for a in port_link.rt_args(src) if a != "-DGT4_X64=1"]
        r = subprocess.run([str(clang), *args, "-c", str(src), "-o", str(obj)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        undefined = subprocess.run([str(nm), "--undefined-only", str(obj)], capture_output=True, text=True).stdout
        self.assertNotIn("_mm_", undefined)


class ToolNames(unittest.TestCase):
    """Every script in tools/ runs with tools/ first on the path, so a tool named like a standard module replaces it
    for all of them. tools/dis.py did: from Python 3.14 argparse imports dis (through inspect), and port_build.py,
    port_link.py and make_linux.py ran the PS2 disassembler instead and died (No module named 'rabbitizer')."""

    def test_no_tool_named_like_a_standard_module(self):
        tools = {p.stem for p in (ROOT / "tools").glob("*.py")}
        self.assertEqual(sorted(tools & set(sys.stdlib_module_names)), [])

    def test_standard_dis_with_tools_first(self):
        r = subprocess.run([sys.executable, "-c", "import sys; sys.path.insert(0, sys.argv[1]); import dis; print(dis.__file__)",
                            str(ROOT / "tools")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        self.assertNotEqual(Path(r.stdout.strip()).parent, ROOT / "tools")


class PortBuildOrder(Temp):
    """On a fresh tree the 64-bit build made the EE-exact bitcode (which reads build/game/variadic.json) before it
    scanned for variadic functions (which writes it): FileNotFoundError."""

    def test_variadic_scan_comes_first(self):
        import port_build
        order = []

        class Stop(Exception):
            pass

        def scan():
            order.append("scan")
            port_build.VARIADIC.write_text("{}")

        def ee(*_):
            if not port_build.VARIADIC.exists():
                order.append("ee before variadic.json")
            order.append("ee")
            raise Stop

        with mock.patch.object(port_build, "VARIADIC", self.dir / "variadic.json"), \
                mock.patch.object(port_build, "X64", True), \
                mock.patch.object(port_build, "CLANG", Path(sys.executable)), \
                mock.patch.object(port_build, "scan_variadic", scan), \
                mock.patch.object(port_build, "ee_inline_args", ee), \
                mock.patch.object(sys, "argv", ["port_build.py", "--only", "nothing"]):
            with self.assertRaises(Stop):
                port_build.main()
        self.assertEqual(order, ["scan", "ee"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
