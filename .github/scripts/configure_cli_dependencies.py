"""Configure CLI dependencies with bounded retries, preserving native invocation."""

import subprocess
import sys
import time


def configure(arguments):
    for attempt in range(1, 4):
        try:
            # Xmake 3.1.1 diagnostic mode serializes package installation. A failed
            # download can otherwise strand workers waiting on that dependency.
            status = subprocess.run(
                ["xmake", "f", "-vD", "-y", *arguments], check=False
            ).returncode
        except OSError as error:
            print(f"::error::Cannot start Xmake: {error}", file=sys.stderr)
            return 127
        if status == 0:
            return 0
        if status < 0:
            return 128 - status
        if status in (130, 137, 143, 0xC000013A):  # Windows Ctrl+C status.
            return status
        if attempt < 3:
            print(
                f"::warning::CLI dependency setup attempt {attempt}/3 failed "
                f"(exit {status}); retrying in 10 seconds with completed packages retained.",
                flush=True,
            )
            time.sleep(10)
    return status


if __name__ == "__main__":
    sys.exit(configure(sys.argv[1:]))
