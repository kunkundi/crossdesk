#!/usr/bin/env python3
"""Run Android hardware-key routing tests on a host JDK; no emulator, device or JNI."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    parser.add_argument("--android-jar", type=Path, default=Path(sdk) / "platforms/android-36/android.jar" if sdk else None)
    args = parser.parse_args()
    if not args.android_jar or not args.android_jar.is_file():
        parser.error("set ANDROID_HOME or pass --android-jar pointing to the SDK platform's android.jar")
    android = Path(__file__).resolve().parents[1]
    source = android / "app/src/main/java/cn/crossdesk/mobile"
    tests = android / "test/jvm/java/cn/crossdesk/mobile"
    with tempfile.TemporaryDirectory(prefix="crossdesk-keyboard-") as classes:
        # Only KeyEvent's compile-time constants are used; the SDK's stubs do not run.
        subprocess.run(["javac", "--release", "17", "-cp", str(args.android_jar), "-d", classes,
                        source / "KeyMap.java", source / "RemotePhysicalKeyboard.java",
                        tests / "RemotePhysicalKeyboardTest.java"], check=True)
        subprocess.run(["java", "-cp", classes, "cn.crossdesk.mobile.RemotePhysicalKeyboardTest"], check=True)


if __name__ == "__main__":
    main()
