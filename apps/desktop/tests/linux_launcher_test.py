#!/usr/bin/env python3
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
PACKAGER = ROOT / "apps/desktop/scripts/linux/package_deb.sh"


@unittest.skipUnless(shutil.which("sh"), "A POSIX shell is required")
class LinuxLauncherTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="crossdesk launcher ")
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        self.config = self.directory / "fonts.conf"
        self.config.write_bytes(b"<fontconfig/>\n")
        binary = self.directory / "crossdesk-bin"
        binary.write_bytes(
            b'#!/bin/sh\nprintf "%s\\0" "${FONTCONFIG_FILE-unset}" '
            b'"${FONTCONFIG_PATH-unset}" "$LD_LIBRARY_PATH" "$@"\n'
        )
        script = PACKAGER.read_text(encoding="utf-8")
        launcher = script.split('cat > "$BIN_DIR/$PKG_NAME" <<\'EOF\'\n', 1)[1]
        launcher = launcher.split("\nEOF\n", 1)[0]
        launcher = launcher.replace("/etc/fonts", shlex.quote(self.directory.as_posix()))
        launcher = launcher.replace(
            'exec /usr/lib/crossdesk/crossdesk-bin "$@"',
            f'exec sh {shlex.quote(binary.as_posix())} "$@"',
        )
        self.launcher = self.directory / "crossdesk"
        self.launcher.write_bytes(launcher.encode("utf-8") + b"\n")
        self.env = os.environ.copy()
        for name in ("FONTCONFIG_FILE", "FONTCONFIG_PATH", "LD_LIBRARY_PATH"):
            self.env.pop(name, None)

    def run_launcher(self, *args):
        result = subprocess.run(
            [shutil.which("sh"), str(self.launcher), *args],
            env=self.env, capture_output=True, check=True,
        )
        self.assertEqual(result.stderr, b"")
        return result.stdout.decode("utf-8").split("\0")[:-1]

    def test_uses_readable_system_config_when_unset(self):
        self.assertEqual(
            self.run_launcher()[:2], [self.config.as_posix(), self.directory.as_posix()]
        )

    def test_preserves_custom_config(self):
        self.env["FONTCONFIG_FILE"] = "/custom fonts/fonts.conf"
        self.assertEqual(self.run_launcher()[:2], ["/custom fonts/fonts.conf", "unset"])

    def test_preserves_explicitly_empty_config(self):
        self.env["FONTCONFIG_FILE"] = ""
        self.assertEqual(self.run_launcher()[:2], ["", "unset"])

    def test_does_not_set_a_missing_config(self):
        self.config.unlink()
        self.assertEqual(self.run_launcher()[:2], ["unset", "unset"])

    def test_preserves_fontconfig_search_path(self):
        self.env["FONTCONFIG_PATH"] = "/custom fonts"
        values = self.run_launcher()
        self.assertEqual(values[:2], ["unset", "/custom fonts"])

    def test_preserves_explicitly_empty_search_path(self):
        self.env["FONTCONFIG_PATH"] = ""
        self.assertEqual(self.run_launcher()[:2], ["unset", ""])

    def test_preserves_runtime_path_and_literal_arguments(self):
        self.env["LD_LIBRARY_PATH"] = "/custom libraries:/other"
        values = self.run_launcher("argument with spaces; $not_a_command", "--flag", "")
        self.assertEqual(values[2], "/usr/lib/crossdesk:/custom libraries:/other")
        self.assertEqual(values[3:], ["argument with spaces; $not_a_command", "--flag", ""])


if __name__ == "__main__":
    unittest.main()
