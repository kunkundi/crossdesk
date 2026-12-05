"""Check Linux packaging arguments without compiling or creating Debian packages.

Run: python3 apps/desktop/tests/linux_packaging_entrypoint_test.py
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
SCRIPTS = ROOT / "apps/desktop/scripts/linux"


@unittest.skipUnless(shutil.which("bash"), "Bash is unavailable")
class PackagingEntrypointTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="crossdesk packaging test ")
        self.addCleanup(temporary.cleanup)
        self.directory = pathlib.Path(temporary.name)
        for name in ("pkg_amd64.sh", "pkg_arm64.sh"):
            shutil.copyfile(SCRIPTS / name, self.directory / name)
        (self.directory / "package_deb.sh").write_bytes(
            b'#!/usr/bin/env bash\nprintf "%s\\0" "$@"\n')

    def invoke(self, name, *arguments):
        return subprocess.run(
            [shutil.which("bash"), (self.directory / name).as_posix(), *arguments],
            capture_output=True, check=False)

    def test_amd64_does_not_recommend_cuda_development_tools(self):
        version = "v1.7.8-1-20261201"
        result = self.invoke("pkg_amd64.sh", version)
        self.assertEqual(result.returncode, 0, result.stderr.decode())
        self.assertEqual(result.stdout.split(b"\0")[:-1],
                         [b"amd64", b"x86_64", version.encode()])

    def test_arm64_keeps_its_architecture_and_version(self):
        version = "v1.7.8-1-20261201"
        result = self.invoke("pkg_arm64.sh", version)
        self.assertEqual(result.returncode, 0, result.stderr.decode())
        self.assertEqual(result.stdout.split(b"\0")[:-1],
                         [b"arm64", b"arm64", version.encode()])

    def test_version_is_forwarded_as_one_literal_argument(self):
        version = "version with spaces; $not_a_command"
        for name in ("pkg_amd64.sh", "pkg_arm64.sh"):
            with self.subTest(name=name):
                result = self.invoke(name, version)
                self.assertEqual(result.returncode, 0, result.stderr.decode())
                self.assertEqual(result.stdout.split(b"\0")[2], version.encode())

    def test_missing_or_extra_arguments_do_not_invoke_packager(self):
        for name in ("pkg_amd64.sh", "pkg_arm64.sh"):
            for arguments in ((), ("1.7.8", "unexpected")):
                with self.subTest(name=name, arguments=arguments):
                    result = self.invoke(name, *arguments)
                    self.assertEqual(result.returncode, 2)
                    self.assertIn(b"Usage:", result.stderr)
                    self.assertEqual(result.stdout, b"")


if __name__ == "__main__":
    unittest.main()
