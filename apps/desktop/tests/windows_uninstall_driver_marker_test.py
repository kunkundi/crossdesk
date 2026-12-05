#!/usr/bin/env python3
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
INSTALLER = ROOT / "apps/desktop/scripts/windows/nsis_script.nsi"
MAKENSIS = os.environ.get("MAKENSIS") or shutil.which("makensis")
WINE = os.environ.get("CROSSDESK_TEST_WINE")


@unittest.skipUnless(MAKENSIS and (os.name == "nt" or WINE),
                     "NSIS and Windows (or an isolated Wine prefix) are required")
class UninstallDriverMarkerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="crossdesk driver marker ")
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        source = INSTALLER.read_text(encoding="utf-8-sig")
        function = source.split("Function un.RemoveUsbmmiddDriver\n", 1)[1]
        function = function.split("\nFunctionEnd", 1)[0]
        function = function.replace('HKLM "Software\\${PRODUCT_NAME}"',
                                    'HKCU "Software\\${PRODUCT_NAME}"')
        commands = {
            'nsExec::ExecToLog \'"$3" enableidd 0\'':
                'IntOp $TestUnplugCalls $TestUnplugCalls + 1\n    Push "0"',
            'nsExec::ExecToLog \'"$3" stop usbmmidd\'': 'Push "0"',
            'nsExec::ExecToLog \'"$3" remove usbmmidd\'':
                'IntOp $TestRemoveCalls $TestRemoveCalls + 1\n'
                '    ReadEnvStr $2 "TEST_REMOVE_STATUS"\n    Push $2',
            'nsExec::ExecToStack \'"$3" findall usbmmidd\'':
                'IntOp $TestFindCalls $TestFindCalls + 1\n'
                '    ReadEnvStr $4 "TEST_QUERY_OUTPUT"\n    Push $4\n'
                '    ReadEnvStr $2 "TEST_QUERY_STATUS"\n    Push $2',
        }
        for command, replacement in commands.items():
            function = function.replace(command, replacement)
        if "nsExec::" in function or "HKLM" in function:
            raise AssertionError("Fixture still contains driver commands or HKLM access")
        fixture = directory / "fixture.nsi"
        cls.binary = directory / "fixture.exe"
        fixture.write_text(r'''
Unicode true
Target amd64-unicode
RequestExecutionLevel user
SilentInstall silent
OutFile "fixture.exe"
!include "LogicLib.nsh"
!define PRODUCT_NAME "CrossDeskDriverMarkerTest-''' + directory.name + r'''"
!define RunningX64 `$TestArchitecture = 1`
Var TestArchitecture
Var TestRemoveCalls
Var TestFindCalls
Var TestUnplugCalls

Function RemoveUsbmmiddDriver
''' + function + r'''
FunctionEnd

Section
    ReadEnvStr $TestArchitecture "TEST_ARCHITECTURE"
    StrCpy $TestRemoveCalls 0
    StrCpy $TestFindCalls 0
    StrCpy $TestUnplugCalls 0
    StrCpy $INSTDIR "$EXEDIR\install"
    CreateDirectory "$INSTDIR\usbmmidd_v2"
    ReadEnvStr $0 "TEST_MISSING_TOOL"
    ${If} $0 != 1
        FileOpen $0 "$INSTDIR\usbmmidd_v2\deviceinstaller64.exe" w
        FileClose $0
        FileOpen $0 "$INSTDIR\usbmmidd_v2\deviceinstaller.exe" w
        FileClose $0
    ${EndIf}
    ${If} $TestArchitecture = 1
        SetRegView 64
    ${EndIf}
    ReadEnvStr $0 "TEST_MARKER"
    ${If} $0 != "missing"
        WriteRegDWORD HKCU "Software\${PRODUCT_NAME}" "UsbmmiddDriverInstalled" $0
    ${EndIf}
    SetRegView 32
    Call RemoveUsbmmiddDriver
    ${If} $TestArchitecture = 1
        SetRegView 64
    ${EndIf}
    ClearErrors
    ReadRegDWORD $0 HKCU "Software\${PRODUCT_NAME}" "UsbmmiddDriverInstalled"
    ${If} ${Errors}
        StrCpy $0 "missing"
    ${EndIf}
    DeleteRegKey HKCU "Software\${PRODUCT_NAME}"
    ReadEnvStr $1 "TEST_EXPECT_MARKER"
    ${If} $0 != $1
        SetErrorLevel 10
        Quit
    ${EndIf}
    ReadEnvStr $0 "TEST_EXPECT_REMOVE"
    ReadEnvStr $1 "TEST_EXPECT_FIND"
    ReadEnvStr $2 "TEST_EXPECT_UNPLUG"
    ${If} $TestRemoveCalls != $0
    ${OrIf} $TestFindCalls != $1
    ${OrIf} $TestUnplugCalls != $2
        SetErrorLevel 11
        Quit
    ${EndIf}
    SetErrorLevel 0
SectionEnd
''', encoding="utf-8")
        subprocess.run([MAKENSIS, "-V2", str(fixture)], cwd=directory,
                       capture_output=True, check=True)

    def run_case(self, *, remove="0", query="0", output="No matching devices found.\r\n",
                 marker="1", missing_tool=False, expected="1", find_calls=0):
        for architecture in ("0", "1"):
            with self.subTest(architecture=architecture):
                env = os.environ.copy()
                owned = marker == "1" and not missing_tool
                env.update({
                    "TEST_ARCHITECTURE": architecture,
                    "TEST_MARKER": marker,
                    "TEST_MISSING_TOOL": str(int(missing_tool)),
                    "TEST_REMOVE_STATUS": remove,
                    "TEST_QUERY_STATUS": query,
                    "TEST_QUERY_OUTPUT": output,
                    "TEST_EXPECT_MARKER": expected,
                    "TEST_EXPECT_REMOVE": str(int(owned)),
                    "TEST_EXPECT_FIND": str(find_calls),
                    "TEST_EXPECT_UNPLUG": str(4 if owned else 0),
                })
                command = ([WINE] if WINE else []) + [str(self.binary), "/S"]
                result = subprocess.run(command, env=env, capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                shutil.rmtree(self.binary.parent / "install", ignore_errors=True)

    def test_confirmed_absence_clears_marker(self):
        self.run_case(expected="missing", find_calls=1)

    def test_exit_zero_with_remaining_devices_keeps_marker(self):
        self.run_case(output="ROOT\\DISPLAY\\0000 : USB Mobile Monitor\r\n1 matching device(s) found.\r\n",
                      find_calls=1)

    def test_removal_errors_and_restart_keep_marker(self):
        for status in ("1", "2", "error", "timeout"):
            with self.subTest(status=status):
                self.run_case(remove=status)

    def test_failed_or_inconclusive_query_keeps_marker(self):
        for status, output in (("2", "No matching devices found.\r\n"),
                               ("error", ""), ("timeout", ""), ("0", ""),
                               ("0", "Unexpected output\r\n"), ("0", "x" * 1200)):
            with self.subTest(status=status, output_length=len(output)):
                self.run_case(query=status, output=output, find_calls=1)

    def test_unowned_driver_is_not_touched(self):
        for marker in ("missing", "0", "2"):
            with self.subTest(marker=marker):
                self.run_case(marker=marker, expected=marker)

    def test_missing_driver_tool_keeps_marker(self):
        self.run_case(missing_tool=True)


if __name__ == "__main__":
    unittest.main()
