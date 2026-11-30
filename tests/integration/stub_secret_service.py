# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test helper; the freedesktop Secret Service API as libsecret calls
# it. No GPL-3.0 sources.
#
# A Secret Service whose default keyring is locked and whose unlock prompt nobody answers: the
# password dialog on a board with a screen and nobody at it. Unlock hands back a prompt; the
# prompt completes only if it is dismissed. Each call is printed by name on its own line, and
# "ready" once org.freedesktop.secrets is owned. Runs on DBUS_SESSION_BUS_ADDRESS until it is
# killed.
#
# Usage: stub_secret_service.py
import sys

import gi

gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

ROOT = "/org/freedesktop/secrets"
LOGIN = ROOT + "/collection/login"
PROMPT = ROOT + "/prompt/u1"
SESSION = ROOT + "/session/s1"

NODE = """
<node>
  <interface name="org.freedesktop.Secret.Service">
    <method name="OpenSession">
      <arg type="s" direction="in"/><arg type="v" direction="in"/>
      <arg type="v" direction="out"/><arg type="o" direction="out"/>
    </method>
    <method name="ReadAlias">
      <arg type="s" direction="in"/><arg type="o" direction="out"/>
    </method>
    <method name="Unlock">
      <arg type="ao" direction="in"/>
      <arg type="ao" direction="out"/><arg type="o" direction="out"/>
    </method>
    <property name="Collections" type="ao" access="read"/>
  </interface>
  <interface name="org.freedesktop.Secret.Collection">
    <property name="Items" type="ao" access="read"/>
    <property name="Label" type="s" access="read"/>
    <property name="Locked" type="b" access="read"/>
    <property name="Created" type="t" access="read"/>
    <property name="Modified" type="t" access="read"/>
  </interface>
  <interface name="org.freedesktop.Secret.Prompt">
    <method name="Prompt"><arg type="s" direction="in"/></method>
    <method name="Dismiss"/>
    <signal name="Completed"><arg type="b"/><arg type="v"/></signal>
  </interface>
</node>
"""


def main():
    loop = GLib.MainLoop()
    info = Gio.DBusNodeInfo.new_for_xml(NODE)
    iface = {i.name: i for i in info.interfaces}

    def service_call(conn, sender, path, name, method, params, inv):
        print(method, flush=True)
        if method == "OpenSession":
            inv.return_value(GLib.Variant("(vo)", (GLib.Variant("s", ""), SESSION)))
        elif method == "ReadAlias":
            alias = params.unpack()[0]
            inv.return_value(GLib.Variant("(o)", (LOGIN if alias == "default" else "/",)))
        elif method == "Unlock":
            inv.return_value(GLib.Variant("(aoo)", ([], PROMPT)))  # needs a prompt

    def service_prop(conn, sender, path, name, prop):
        return GLib.Variant("ao", [LOGIN])

    def collection_prop(conn, sender, path, name, prop):
        return {"Items": GLib.Variant("ao", []), "Label": GLib.Variant("s", "Login"),
                "Locked": GLib.Variant("b", True), "Created": GLib.Variant("t", 0),
                "Modified": GLib.Variant("t", 0)}[prop]

    def prompt_call(conn, sender, path, name, method, params, inv):
        print(method, flush=True)
        inv.return_value(None)
        if method == "Dismiss":  # the only way this prompt ends
            conn.emit_signal(None, PROMPT, "org.freedesktop.Secret.Prompt", "Completed",
                             GLib.Variant("(bv)", (True, GLib.Variant("ao", []))))

    def on_bus(conn, name):
        conn.register_object(ROOT, iface["org.freedesktop.Secret.Service"], service_call,
                             service_prop, None)
        conn.register_object(LOGIN, iface["org.freedesktop.Secret.Collection"], None,
                             collection_prop, None)
        conn.register_object(PROMPT, iface["org.freedesktop.Secret.Prompt"], prompt_call,
                             None, None)

    def on_name(conn, name):
        print("ready", flush=True)

    def on_lost(conn, name):
        print("name lost", flush=True)
        loop.quit()

    Gio.bus_own_name(Gio.BusType.SESSION, "org.freedesktop.secrets",
                     Gio.BusNameOwnerFlags.NONE, on_bus, on_name, on_lost)
    loop.run()
    return 1


if __name__ == "__main__":
    sys.exit(main())
