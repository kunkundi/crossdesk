"""Check bounded dependency retries, native arguments, and cancellation handling."""

from contextlib import redirect_stderr, redirect_stdout
import importlib.util
import io
from pathlib import Path
from types import SimpleNamespace
import sys
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "configure_cli_dependencies", Path(__file__).with_name("configure_cli_dependencies.py")
)
setup = importlib.util.module_from_spec(spec)
with patch.object(sys, "dont_write_bytecode", True):
    spec.loader.exec_module(setup)


class ConfigureDependenciesTest(unittest.TestCase):
    def run_case(self, statuses):
        calls = [SimpleNamespace(returncode=code) for code in statuses]
        with patch.object(setup.subprocess, "run", side_effect=calls) as runner, \
             patch.object(setup.time, "sleep") as sleep, \
             redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            status = setup.configure(["--import=path with spaces/config.lua"])
        return status, runner, sleep

    def test_success_preserves_native_arguments_and_environment(self):
        status, runner, sleep = self.run_case([0])
        self.assertEqual(status, 0)
        runner.assert_called_once_with(
            ["xmake", "f", "-vD", "-y", "--import=path with spaces/config.lua"],
            check=False,
        )
        sleep.assert_not_called()

    def test_transient_failure_can_succeed_on_the_last_attempt(self):
        status, runner, sleep = self.run_case([255, 1, 0])
        self.assertEqual(status, 0)
        self.assertEqual(runner.call_count, 3)
        self.assertEqual(sleep.call_args_list, [unittest.mock.call(10)] * 2)

    def test_permanent_failure_is_bounded_and_keeps_final_error(self):
        status, runner, sleep = self.run_case([255, 1, 42])
        self.assertEqual(status, 42)
        self.assertEqual(runner.call_count, 3)
        self.assertEqual(sleep.call_count, 2)

    def test_cancellation_is_not_retried(self):
        for code in [-2, -9, -15, 130, 137, 143, 0xC000013A]:
            with self.subTest(code=code):
                status, runner, sleep = self.run_case([code])
                self.assertEqual(status, 128 - code if code < 0 else code)
                self.assertEqual(runner.call_count, 1)
                sleep.assert_not_called()

    def test_missing_tool_is_not_retried(self):
        with patch.object(setup.subprocess, "run", side_effect=FileNotFoundError("xmake")) as runner, \
             patch.object(setup.time, "sleep") as sleep, redirect_stderr(io.StringIO()):
            self.assertEqual(setup.configure([]), 127)
        runner.assert_called_once()
        sleep.assert_not_called()


if __name__ == "__main__":
    unittest.main()
