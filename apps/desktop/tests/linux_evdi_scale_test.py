#!/usr/bin/python3
"""Run linux_evdi_test on a disposable Xorg dummy server and private session bus."""
import os
import re
import subprocess
import sys
import time

import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import Gio, GLib


SERVICE = "org.gnome.Mutter.DisplayConfig"
STATE = "ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv}"


class Mutter(dbus.service.Object):
    def __init__(self, bus):
        name = dbus.service.BusName(SERVICE, bus=bus, do_not_queue=True)
        super().__init__(name, "/org/gnome/Mutter/DisplayConfig")
        self.current = None
        self.calls = []
        self.seen = set()

    @dbus.service.method(SERVICE, out_signature=STATE)
    def GetCurrentState(self):
        # Follow the actual sizes in ExerciseGuard, including its mode rollback.
        query = subprocess.check_output(["xrandr", "--current"], env=os.environ, text=True)
        active = re.search(r"^DUMMY1 connected primary (\d+)x(\d+)\+", query, re.M)
        if not active:
            return 1, [], [], {}
        w, h = map(int, active.groups())
        self.seen.add(w)
        if self.current != w:
            self.current = w
            self.legacy = 1 if w == 774 else 2

        # At 1690 the logical scale says 1 but X11 applications still see 2.
        scale = self.legacy if w == 2560 else 1
        sink = ("DUMMY1", "CDS", "Other" if w == 1480 else "CrossDesk", "0x43530000")
        panel = ("DUMMY0", "ABC", "Panel", "1")
        mode = (f"opaque-{w}", w, h, 60.0, 1.0, [1.0], {"is-current": True})
        monitors = [(panel, [], {}), (sink, [mode], {})]
        logical = [(0, 0, scale, 0, True, [sink], {})]
        if w == 1812:
            logical.append((w, 0, 1, 0, False, [panel], {}))
        return 42, monitors, logical, {"legacy-ui-scaling-factor": dbus.Int32(self.legacy)}

    @dbus.service.method(SERVICE, in_signature="uua(iiduba(ssa{sv}))a{sv}")
    def ApplyMonitorsConfig(self, serial, method, logical, props):
        self.calls.append((serial, method, logical, props))
        self.legacy = 1
        if self.current == 1690:
            time.sleep(0.27)  # Reply after the guard timeout. Readback still sees 1x.


def main(binary):
    env = os.environ.copy()
    DBusGMainLoop(set_as_default=True)
    private = Gio.TestDBus.new(Gio.TestDBusFlags.NONE)
    private.up()
    env.update(DBUS_SESSION_BUS_ADDRESS=private.get_bus_address(), XDG_CURRENT_DESKTOP="GNOME")
    bus = dbus.bus.BusConnection(private.get_bus_address())
    try:
        mock = Mutter(bus)
        loop = GLib.MainLoop()
        with subprocess.Popen([binary, "--dummy-layout"], env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) as test:
            def poll():
                if test.poll() is None:
                    return True
                loop.quit()
                return False

            GLib.timeout_add(50, poll)
            loop.run()
            output = test.stdout.read()
            print(output, end="")
            assert test.returncode == 0
            assert {1690, 774, 1812, 2560, 1480} <= mock.seen
            assert mock.calls == [(42, 1, [(0, 0, 1.0, 0, True,
                                   [("DUMMY1", f"opaque-{w}", {})])], {})
                                  for w in [1690, 2560, 1690, 2560]], mock.calls
            assert "not yet confirmed" not in output
            print("GNOME temporary scaling and delayed reply passed")
    finally:
        bus.close()
        private.down()


if __name__ == "__main__":
    main(sys.argv[1])
