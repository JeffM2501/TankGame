#!/usr/bin/env python3
"""Tests for tools/package.py: what goes in a package, and what never does.

    python tools/test_package.py

These run on any machine, without a build: the binaries are stand-ins in a
scratch folder. `python tools/package.py check ARCHIVE` is the test of a real
package (the client joining a server from it).
"""
import io
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import package  # noqa: E402


def fake_build(folder: Path, platform: str) -> Path:
    """A bin/<platform>-Release with every program, plus what must not ship."""
    bin_dir = folder / f"{platform}-Release"
    (bin_dir / "shaders").mkdir(parents=True)
    for name in package.PROGRAMS + ["tests"]:
        (bin_dir / package.program_name(name, platform)).write_bytes(b"program")
    (bin_dir / ("SDL3.dll" if platform == "windows" else "libSDL3.so.0")).write_bytes(b"library")
    for decoy in ("client.pdb", "core.lib", "libcore.a", "server_identity.key"):
        (bin_dir / decoy).write_bytes(b"decoy")
    for shader in ("world.vert.dxil", "world.frag.dxil"):
        (bin_dir / "shaders" / shader).write_bytes(b"shader")
    return bin_dir


def fake_vc_runtime(folder: Path) -> Path:
    crt = folder / "crt"
    crt.mkdir()
    for dll in package.VC_RUNTIME:
        (crt / dll).write_bytes(b"runtime")
    return crt


class FileList(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def entries(self, platform):
        bin_dir = fake_build(self.dir, platform)
        vc = fake_vc_runtime(self.dir) if platform == "windows" else None
        return package.manifest(platform, bin_dir, "1.2.3", "abc123", vc)

    def test_each_platform_has_everything_a_player_needs(self):
        for platform in ("windows", "linux"):
            with self.subTest(platform=platform):
                paths = {e.path for e in self.entries(platform)}
                for name in package.PROGRAMS:
                    self.assertIn(package.program_name(name, platform), paths)
                if platform == "windows":
                    self.assertIn("SDL3.dll", paths)
                    for dll in package.VC_RUNTIME:
                        self.assertIn(dll, paths)
                else:
                    self.assertIn("libSDL3.so.0", paths)
                    self.assertFalse(any(p.endswith(".dll") for p in paths))
                for required in ("shaders/world.vert.dxil", "data/defs/chassis.json", "data/server.json",
                                 "data/sounds/sounds.json", "data/ui/fonts/LICENSE-Lato.txt",
                                 "docs/EDITOR.md", "docs/SCRIPTING.md",
                                 "README.txt", "LICENSE", "THIRD_PARTY_NOTICES.txt", "VERSION.txt"):
                    self.assertIn(required, paths)

    def test_nothing_from_the_build_or_the_developer_ships(self):
        for platform in ("windows", "linux"):
            with self.subTest(platform=platform):
                paths = {e.path for e in self.entries(platform)}
                self.assertNotIn(package.program_name("tests", platform), paths)
                for p in paths:
                    self.assertFalse(p.endswith((".pdb", ".lib", ".a", ".key")), p)
                    self.assertNotIn("playtest", p)
                    self.assertFalse(p.startswith(("src/", "vendor/", "tools/", "services/", ".git")), p)

    def test_the_data_is_what_git_tracks(self):
        try:
            tracked = subprocess.run(["git", "ls-files", "data"], cwd=package.ROOT, capture_output=True, text=True,
                                     check=True).stdout.split()
        except (OSError, subprocess.CalledProcessError):
            self.skipTest("no git checkout")
        untracked = subprocess.run(["git", "ls-files", "--others", "--exclude-standard", "data"],
                                   cwd=package.ROOT, capture_output=True, text=True).stdout.split()
        self.assertEqual(sorted(set(package.data_files()) - set(untracked)), sorted(tracked))

    def test_leftovers_under_data_are_skipped(self):
        root = self.dir / "tree"
        for rel in ("data/maps/a.json", "data/maps/a.json~", "data/maps/b.bak", "data/.DS_Store",
                    "data/models/.git/x", "data/ui/Thumbs.db", "data/scripts/__pycache__/s.pyc",
                    "data/models/tanks/t.glb"):
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            (root / rel).write_bytes(b"x")
        self.assertEqual(package.data_files(root), ["data/maps/a.json", "data/models/tanks/t.glb"])

    def test_programs_are_executable_and_linux_binaries_stripped(self):
        for e in self.entries("linux"):
            name = e.path
            is_program = name in package.PROGRAMS
            self.assertEqual(e.executable, is_program, name)
            self.assertEqual(e.strip, is_program or name == "libSDL3.so.0", name)
        self.assertFalse(any(e.strip for e in self.entries("windows")))

    def test_a_missing_program_is_an_error_naming_it(self):
        bin_dir = fake_build(self.dir, "linux")
        (bin_dir / "server").unlink()
        with self.assertRaises(package.PackageError) as raised:
            package.manifest("linux", bin_dir, "1.2.3", "", None)
        self.assertIn("server", str(raised.exception))
        with self.assertRaises(package.PackageError):  # Windows without the C++ runtime
            package.manifest("windows", fake_build(self.dir / "w", "windows"), "1.2.3", "", None)

    def test_the_version_is_stamped(self):
        entries = {e.path: e for e in self.entries("windows")}
        self.assertIn("TankGame 1.2.3", entries["VERSION.txt"].text)
        self.assertIn("commit: abc123", entries["VERSION.txt"].text)
        self.assertTrue(entries["README.txt"].text.startswith("TankGame 1.2.3\n"))
        self.assertEqual(package.archive_name("1.2.3", "windows"), "TankGame-1.2.3-windows-x64.zip")
        self.assertEqual(package.archive_name("1.2.3", "linux"), "TankGame-1.2.3-linux-x64.tar.gz")
        self.assertRegex(package.read_version(), r"^\d+\.\d+\.\d+")
        with self.assertRaises(package.PackageError):
            package.main(["--version", "999.0.0", "--list"])

    def test_the_notices_name_every_library_with_its_licence(self):
        notices = package.third_party_notices("windows")
        for lib in package.LIBRARIES:
            self.assertIn(f"{lib.name} {lib.version}", notices)
            for rel in lib.files:
                first_line = next(l for l in (package.ROOT / rel).read_text(errors="replace").splitlines() if l.strip())
                self.assertIn(first_line.strip(), notices, rel)
        self.assertIn("Permission is hereby granted", notices)  # nlohmann/json's MIT text
        self.assertIn("Visual C++ runtime", notices)
        self.assertNotIn("Visual C++ runtime", package.third_party_notices("linux"))
        self.assertNotIn("doctest", notices)  # only in the tests


class Archives(unittest.TestCase):
    def test_zip_and_tarball_hold_one_folder_with_programs_executable(self):
        entries = [package.Entry("client", text="#!", executable=True), package.Entry("data/a.json", text="{}")]
        with tempfile.TemporaryDirectory() as tmp:
            tar_path = Path(tmp) / "t.tar.gz"
            package.write_archive(entries, tar_path, "TankGame-1-linux-x64")
            with tarfile.open(tar_path) as t:
                members = {m.name: m for m in t.getmembers()}
            self.assertEqual(members["TankGame-1-linux-x64/client"].mode, 0o755)
            self.assertEqual(members["TankGame-1-linux-x64/data/a.json"].mode, 0o644)
            self.assertTrue(members["TankGame-1-linux-x64/data"].isdir())
            zip_path = Path(tmp) / "z.zip"
            package.write_archive(entries, zip_path, "TankGame-1-windows-x64")
            with zipfile.ZipFile(zip_path) as z:
                self.assertEqual(sorted(z.namelist()), ["TankGame-1-windows-x64/client",
                                                        "TankGame-1-windows-x64/data/a.json"])
                self.assertEqual(z.read("TankGame-1-windows-x64/data/a.json"), b"{}")
            self.assertFalse(any(p.name.endswith(".partial") for p in Path(tmp).iterdir()))


class LibraryAudit(unittest.TestCase):
    @unittest.skipUnless(sys.platform == "win32", "reads a Windows program")
    def test_reads_a_windows_programs_imports(self):
        imports = [d.lower() for d in package.pe_imports(Path(sys.executable).read_bytes())]
        self.assertTrue(any(d.startswith("python3") for d in imports), imports)

    @unittest.skipUnless(sys.platform.startswith("linux"), "reads a Linux program")
    def test_reads_a_linux_programs_libraries(self):
        needed = package.elf_needed(Path(sys.executable).resolve().read_bytes())
        self.assertIn("libc.so.6", needed)

    def test_refuses_what_isnt_a_program(self):
        with self.assertRaises(package.PackageError):
            package.pe_imports(b"not a program")
        with self.assertRaises(package.PackageError):
            package.elf_needed(b"not a program")


if __name__ == "__main__":
    unittest.main(verbosity=2)
