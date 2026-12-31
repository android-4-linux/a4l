# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test fixture, written to BlueZ's D-Bus API documents
# (doc/org.bluez.Adapter.rst, Device.rst, GattService.rst, GattCharacteristic.rst,
# GattDescriptor.rst). No BlueZ source. No GPL-3.0 sources.
#
# A stand-in for bluetoothd on a private bus, for the bluetooth-gatt test: an adapter that
# is on, and one LE device that appears when discovery starts. The device connects, and has
# a battery service (a level that can be read and that notifies) and a test service (a
# characteristic that takes writes and gives them back, with a description, and one that
# refuses reads). It pairs by numeric comparison, asking the agent the client registered.
# For the bluetooth-peripheral test it takes an advertisement and a GATT application, and
# then stands in for a phone that connects and uses the application's service.
# Each call it takes is printed, for the test to check what a4l asked for.
#
# With --off the adapter is off, for the bluetooth-enable test.
#
# Usage: bluez_mock.py   (on the bus named by DBUS_SYSTEM_BUS_ADDRESS)
import os
import sys

import dbus
import dbus.exceptions
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

PROPS = "org.freedesktop.DBus.Properties"
OM = "org.freedesktop.DBus.ObjectManager"
ADAPTER = "/org/bluez/hci0"
DEVICE = ADAPTER + "/dev_AA_BB_CC_00_11_22"
BATTERY = "0000180f-0000-1000-8000-00805f9b34fb"


def say(text):
    sys.stdout.write("MOCK: " + text + "\n")
    sys.stdout.flush()


def ay(data):
    return dbus.Array([dbus.Byte(b) for b in data], signature="y")


class Refused(dbus.exceptions.DBusException):
    _dbus_error_name = "org.bluez.Error.NotPermitted"


class Blocked(dbus.exceptions.DBusException):
    _dbus_error_name = "org.bluez.Error.Blocked"


class AuthenticationFailed(dbus.exceptions.DBusException):
    _dbus_error_name = "org.bluez.Error.AuthenticationFailed"


class AgentManager(dbus.service.Object):
    """Remembers the pairing agent a client registers."""

    def __init__(self, bus):
        super().__init__(bus, "/org/bluez")
        self.agent = None

    @dbus.service.method("org.bluez.AgentManager1", in_signature="os",
                         sender_keyword="sender")
    def RegisterAgent(self, path, capability, sender=None):
        say("RegisterAgent " + str(capability))
        self.agent = (sender, path)


class Obj(dbus.service.Object):
    """An object with one BlueZ interface and its properties."""

    def __init__(self, bus, path, iface, props):
        super().__init__(bus, path)
        self.path, self.iface, self.props = path, iface, props

    def set(self, name, value):
        self.props[name] = value
        self.PropertiesChanged(self.iface, {name: value}, [])

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, iface, name):
        return self.props[name]

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, iface):
        return self.props

    @dbus.service.method(PROPS, in_signature="ssv")
    def Set(self, iface, name, value):
        self.set(name, value)

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, iface, changed, invalidated):
        pass


class Root(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/")
        self.objects = {}

    def add(self, obj):
        self.objects[obj.path] = obj
        self.InterfacesAdded(obj.path, {obj.iface: obj.props})

    @dbus.service.method(OM, out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        return {dbus.ObjectPath(p): {o.iface: o.props} for p, o in self.objects.items()}

    @dbus.service.signal(OM, signature="oa{sa{sv}}")
    def InterfacesAdded(self, path, ifaces):
        pass

    @dbus.service.signal(OM, signature="oas")
    def InterfacesRemoved(self, path, ifaces):
        pass


class Adapter(Obj):
    def __init__(self, bus, root, agents):
        super().__init__(bus, ADAPTER, "org.bluez.Adapter1", {
            "Address": "00:11:22:33:44:55", "Alias": "mock", "Name": "mock",
            "Powered": dbus.Boolean(True), "Discovering": dbus.Boolean(False)})
        self.bus, self.root, self.agents, self.device = bus, root, agents, None

    @dbus.service.method(PROPS, in_signature="ssv")
    def Set(self, iface, name, value):
        # Off by its radio's block, until that is lifted: see blocked().
        refused = name == "Powered" and value and blocked()
        say(f"Set {name}={value}" + (" refused: blocked" if refused else ""))
        if refused:
            raise Blocked("Blocked through rfkill")
        self.set(name, value)

    @dbus.service.method("org.bluez.Adapter1", in_signature="a{sv}")
    def SetDiscoveryFilter(self, f):
        say("SetDiscoveryFilter " + " ".join(f"{k}={f[k]}" for k in sorted(f)))

    @dbus.service.method("org.bluez.Adapter1")
    def StartDiscovery(self):
        say("StartDiscovery")
        self.set("Discovering", dbus.Boolean(True))
        if self.device is None:
            GLib.timeout_add(300, self.appear)

    @dbus.service.method("org.bluez.Adapter1")
    def StopDiscovery(self):
        say("StopDiscovery")
        self.set("Discovering", dbus.Boolean(False))

    # ── The peripheral role: a client advertises and serves GATT services, and this
    # stands in for the daemon and for a phone that connects to it. ──

    @dbus.service.method("org.bluez.LEAdvertisingManager1", in_signature="oa{sv}",
                         sender_keyword="sender", async_callbacks=("done", "failed"))
    def RegisterAdvertisement(self, path, options, done, failed, sender=None):
        props = dbus.Interface(self.bus.get_object(sender, path), PROPS)

        def got(p):
            maker = " ".join("%04x=%s" % (int(k), " ".join(str(int(b)) for b in v))
                             for k, v in p.get("ManufacturerData", {}).items())
            say("RegisterAdvertisement Type=%s ServiceUUIDs=%s Includes=%s "
                "ManufacturerData=%s Timeout=%d Discoverable=%s" % (
                    p.get("Type"), ",".join(str(u) for u in p.get("ServiceUUIDs", [])),
                    ",".join(sorted(str(i) for i in p.get("Includes", []))), maker,
                    int(p.get("Timeout", 0)),
                    {None: "unset"}.get(p.get("Discoverable"), bool(p.get("Discoverable")))))
            done()

        props.GetAll("org.bluez.LEAdvertisement1", reply_handler=got,
                     error_handler=lambda e: failed(AuthenticationFailed(str(e))))

    @dbus.service.method("org.bluez.LEAdvertisingManager1", in_signature="o")
    def UnregisterAdvertisement(self, path):
        say("UnregisterAdvertisement")

    @dbus.service.method("org.bluez.GattManager1", in_signature="oa{sv}",
                         sender_keyword="sender", async_callbacks=("done", "failed"))
    def RegisterApplication(self, path, options, done, failed, sender=None):
        om = dbus.Interface(self.bus.get_object(sender, path), OM)

        def got(objects):
            services = [p for p, i in objects.items() if "org.bluez.GattService1" in i]
            say("RegisterApplication %d service(s)" % len(services))
            for p in sorted(objects):
                for iface, props in objects[p].items():
                    if iface.startswith("org.bluez.Gatt"):
                        say("  %s %s %s" % (iface.rsplit(".", 1)[1], props.get("UUID"),
                                            ",".join(str(f) for f in props.get("Flags", []))))
            done()
            GLib.timeout_add(300, lambda: Central(self.bus, self.root, sender, objects).start())

        om.GetManagedObjects(reply_handler=got,
                             error_handler=lambda e: failed(AuthenticationFailed(str(e))))

    @dbus.service.method("org.bluez.GattManager1", in_signature="o")
    def UnregisterApplication(self, path):
        say("UnregisterApplication")

    def appear(self):
        self.device = Device(self.bus, self.root, self.agents)
        self.root.add(self.device)
        GLib.timeout_add(400, self.heard_again)
        return False

    # A device that is connected has stopped advertising.
    def heard_again(self):
        if self.props["Discovering"] and not self.device.props["Connected"]:
            self.device.set("RSSI", dbus.Int16(-54))
        return True


PHONE = ADAPTER + "/dev_11_22_33_44_55_66"
# A headset seen by inquiry only: a class of device and no advertising, a classic-only device.
HEADSET = ADAPTER + "/dev_11_22_33_44_55_77"


class Central:
    """A phone that connects to the client's GATT server and uses it: reads, writes, reads
    a descriptor, is refused a read, and takes a notification."""

    def __init__(self, bus, root, sender, objects):
        self.bus, self.root, self.sender = bus, root, sender
        self.by_uuid = {}
        for path, ifaces in objects.items():
            for iface, props in ifaces.items():
                if iface in ("org.bluez.GattCharacteristic1", "org.bluez.GattDescriptor1"):
                    self.by_uuid[str(props["UUID"])[4:8]] = (path, iface)
        self.options = {"device": dbus.ObjectPath(PHONE), "offset": dbus.UInt16(0),
                        "mtu": dbus.UInt16(185)}

    def attribute(self, short):
        path, iface = self.by_uuid[short]
        return dbus.Interface(self.bus.get_object(self.sender, path), iface), path

    def failed(self, what):
        return lambda e: say("central %s FAILED %s" % (what, e.get_dbus_name()))

    def start(self):
        self.root.add(Obj(self.bus, HEADSET, "org.bluez.Device1", {
            "Address": "11:22:33:44:55:77", "AddressType": "public", "Name": "headset",
            "Alias": "headset", "Adapter": dbus.ObjectPath(ADAPTER),
            "Class": dbus.UInt32(0x240404), "Paired": dbus.Boolean(False),
            "Connected": dbus.Boolean(False), "ServicesResolved": dbus.Boolean(False)}))
        self.root.add(Obj(self.bus, PHONE, "org.bluez.Device1", {
            "Address": "11:22:33:44:55:66", "AddressType": "public", "Name": "phone",
            "Alias": "phone", "Adapter": dbus.ObjectPath(ADAPTER),
            # Seen by inquiry and heard advertising: a dual-mode device.
            "Class": dbus.UInt32(0x7A020C), "AdvertisingFlags": ay([0x1A]),
            "Paired": dbus.Boolean(False), "Connected": dbus.Boolean(True),
            "ServicesResolved": dbus.Boolean(False)}))
        store, _ = self.attribute("fff1")

        def read(value):
            say("central read " + " ".join(str(int(b)) for b in value))
            store.WriteValue(ay([5, 6]), dict(self.options, type="request"),
                             reply_handler=written, error_handler=self.failed("write"))

        def written():
            say("central write ok")
            description, _ = self.attribute("2901")
            description.ReadValue(self.options, reply_handler=described,
                                  error_handler=self.failed("descriptor"))

        def described(value):
            say("central descriptor " + bytes(bytearray(value)).decode())
            locked, _ = self.attribute("fff2")
            locked.ReadValue(self.options, reply_handler=lambda v: say("central read locked"),
                             error_handler=refused)

        def refused(error):
            say("central refused " + error.get_dbus_name())
            _, path = self.attribute("fff1")
            self.bus.add_signal_receiver(notified, "PropertiesChanged", PROPS, self.sender,
                                         path)
            store.StartNotify(reply_handler=lambda: None,
                              error_handler=self.failed("StartNotify"))

        def notified(iface, changed, invalidated):
            if "Value" in changed:
                say("central notified " + " ".join(str(int(b)) for b in changed["Value"]))

        store.ReadValue(self.options, reply_handler=read, error_handler=self.failed("read"))
        return False


class Device(Obj):
    def __init__(self, bus, root, agents):
        super().__init__(bus, DEVICE, "org.bluez.Device1", {
            "Address": "AA:BB:CC:00:11:22", "AddressType": "public",
            "Name": "a4l-mock", "Alias": "a4l-mock", "Adapter": dbus.ObjectPath(ADAPTER),
            "Paired": dbus.Boolean(False), "Connected": dbus.Boolean(False),
            "ServicesResolved": dbus.Boolean(False),
            "RSSI": dbus.Int16(-55), "TxPower": dbus.Int16(4),
            "UUIDs": dbus.Array([BATTERY], signature="s"),
            "ManufacturerData": dbus.Dictionary(
                {dbus.UInt16(0x06D5): ay([1, 2])}, signature="qv"),
            "ServiceData": dbus.Dictionary({BATTERY: ay([42])}, signature="sv"),
            "AdvertisingFlags": ay([0x06]), "Appearance": dbus.UInt16(0x0340),
            # As a daemon in experimental mode gives them: a URI field it does not parse,
            # and the flags again.
            "AdvertisingData": dbus.Dictionary(
                {dbus.Byte(0x24): ay([0x17, 0x2F]), dbus.Byte(0x01): ay([0x06])},
                signature="yv")})
        self.bus, self.root, self.agents, self.gatt = bus, root, agents, []
        self.drops = 0

    # Connected to again after a Disconnect, the device ends the link itself, and the
    # daemon says why just before the link goes. The time after that it ends the link
    # again and the daemon says nothing, as a BlueZ without the signal.
    @dbus.service.method("org.bluez.Device1")
    def Connect(self):
        self.set("Connected", dbus.Boolean(True))
        if self.drops:
            say("Connect, to be dropped" + ("" if self.drops == 1 else " unexplained"))
            GLib.timeout_add(300, self.drop, self.drops == 1)
            self.drops = 2 if self.drops == 1 else 0
            return
        say("Connect")
        GLib.timeout_add(200, self.resolve)

    def drop(self, explained):
        if explained:
            self.Disconnected("org.bluez.Reason.Remote",
                              "Connection terminated by remote user")
        self.set("Connected", dbus.Boolean(False))
        return False

    @dbus.service.signal("org.bluez.Device1", signature="ss")
    def Disconnected(self, reason, message):
        pass

    def resolve(self):
        if not self.gatt:
            d = self.path
            self.gatt = [
                Obj(self.bus, d + "/service0001", "org.bluez.GattService1",
                    {"UUID": BATTERY, "Primary": dbus.Boolean(True),
                     "Device": dbus.ObjectPath(d)}),
                Level(self.bus, d + "/service0001/char0002"),
                Obj(self.bus, d + "/service0010", "org.bluez.GattService1",
                    {"UUID": "0000fff0-0000-1000-8000-00805f9b34fb",
                     "Primary": dbus.Boolean(True), "Device": dbus.ObjectPath(d)}),
                Store(self.bus, d + "/service0010/char0011"),
                Description(self.bus, d + "/service0010/char0011/desc0013"),
                Locked(self.bus, d + "/service0010/char0014"),
            ]
            for o in self.gatt:
                self.root.add(o)
        self.set("ServicesResolved", dbus.Boolean(True))
        return False

    # Numeric comparison: the agent is asked whether 123456 is what the device shows, and
    # the device is paired if it says yes.
    @dbus.service.method("org.bluez.Device1", async_callbacks=("done", "failed"))
    def Pair(self, done, failed):
        say("Pair")
        if self.agents.agent is None:
            failed(AuthenticationFailed("no agent"))
            return
        sender, path = self.agents.agent
        agent = dbus.Interface(self.bus.get_object(sender, path), "org.bluez.Agent1")

        def yes():
            say("pairing confirmed")
            self.set("Paired", dbus.Boolean(True))
            done()

        def no(error):
            say("pairing refused " + error.get_dbus_name())
            failed(AuthenticationFailed("rejected"))

        # After a while, as over the air: the fixture checks that a second createBond is
        # refused while this one is under way.
        def ask():
            agent.RequestConfirmation(dbus.ObjectPath(self.path), dbus.UInt32(123456),
                                      reply_handler=yes, error_handler=no, timeout=60)
            return False

        GLib.timeout_add(150, ask)

    # The daemon answers when the link has been gone for a while, about two seconds.
    @dbus.service.method("org.bluez.Device1", async_callbacks=("done", "failed"))
    def Disconnect(self, done, failed):
        say("Disconnect")
        self.drops = 1
        self.set("ServicesResolved", dbus.Boolean(False))
        self.set("Connected", dbus.Boolean(False))
        GLib.timeout_add(2000, lambda: done() and False)


def characteristic(path, uuid, flags, value):
    return {"UUID": uuid, "Service": dbus.ObjectPath(path.rsplit("/", 1)[0]),
            "Flags": dbus.Array(flags, signature="s"), "Value": ay(value),
            "Notifying": dbus.Boolean(False), "MTU": dbus.UInt16(247)}


class Level(Obj):
    """Battery level: reads 87, and counts up from 88 while notifying."""

    def __init__(self, bus, path):
        super().__init__(bus, path, "org.bluez.GattCharacteristic1", characteristic(
            path, "00002a19-0000-1000-8000-00805f9b34fb", ["read", "notify"], [87]))
        self.level, self.timer = 87, None

    # Answered after a while, as over the air: the fixture checks that a second read is
    # refused while this one is out.
    @dbus.service.method("org.bluez.GattCharacteristic1", in_signature="a{sv}",
                         out_signature="ay", async_callbacks=("done", "failed"))
    def ReadValue(self, options, done, failed):
        say("ReadValue level")
        GLib.timeout_add(150, lambda: done(ay([87])) and False)

    @dbus.service.method("org.bluez.GattCharacteristic1")
    def StartNotify(self):
        say("StartNotify")
        self.props["Notifying"] = dbus.Boolean(True)
        if self.timer is None:
            self.timer = GLib.timeout_add(250, self.tick)

    @dbus.service.method("org.bluez.GattCharacteristic1")
    def StopNotify(self):
        say("StopNotify")
        self.props["Notifying"] = dbus.Boolean(False)

    def tick(self):
        if not self.props["Notifying"]:
            self.timer = None
            return False
        self.level += 1
        self.set("Value", ay([self.level]))
        return True


class Store(Obj):
    """Takes a write and gives it back to a read."""

    def __init__(self, bus, path):
        super().__init__(bus, path, "org.bluez.GattCharacteristic1", characteristic(
            path, "0000fff1-0000-1000-8000-00805f9b34fb", ["read", "write"], []))

    @dbus.service.method("org.bluez.GattCharacteristic1", in_signature="a{sv}",
                         out_signature="ay")
    def ReadValue(self, options):
        return self.props["Value"]

    @dbus.service.method("org.bluez.GattCharacteristic1", in_signature="aya{sv}")
    def WriteValue(self, value, options):
        say("WriteValue " + " ".join(str(int(b)) for b in value)
            + " type=" + str(options.get("type", "")))
        # As bluetoothd does after a read or a write: Value changes, notifying or not.
        self.set("Value", ay(value))


class Locked(Obj):
    def __init__(self, bus, path):
        super().__init__(bus, path, "org.bluez.GattCharacteristic1", characteristic(
            path, "0000fff2-0000-1000-8000-00805f9b34fb", ["read"], []))

    @dbus.service.method("org.bluez.GattCharacteristic1", in_signature="a{sv}",
                         out_signature="ay")
    def ReadValue(self, options):
        raise Refused("Read not permitted")


class Description(Obj):
    def __init__(self, bus, path):
        super().__init__(bus, path, "org.bluez.GattDescriptor1", {
            "UUID": "00002901-0000-1000-8000-00805f9b34fb",
            "Characteristic": dbus.ObjectPath(path.rsplit("/", 1)[0]),
            "Value": ay(b"a4l")})

    @dbus.service.method("org.bluez.GattDescriptor1", in_signature="a{sv}",
                         out_signature="ay")
    def ReadValue(self, options):
        return ay(b"a4l")


def blocked():
    """With ACL_RFKILL_DEVICE, the radio is blocked until an event that lifts Bluetooth's
    block (struct rfkill_event: type 2, change all, soft 0) is in that file."""
    path = os.environ.get("ACL_RFKILL_DEVICE")
    if not path:
        return False
    with open(path, "rb") as fh:
        return fh.read()[:7] != bytes((0, 0, 0, 0, 2, 3, 0))


def busy(bus, root, agents):
    """Another program scans: a device in range is heard a hundred times a second, and
    another comes and goes."""
    device = Device(bus, root, agents)
    root.add(device)
    count = [0]

    def heard():
        count[0] += 1
        device.set("RSSI", dbus.Int16(-50 - count[0] % 9))
        if count[0] % 10 == 0:
            path = ADAPTER + "/dev_11_22_33_44_55_88"
            if count[0] % 20 == 0:
                root.InterfacesAdded(path, {"org.bluez.Device1": {
                    "Address": "11:22:33:44:55:88", "Paired": dbus.Boolean(False)}})
            else:
                root.InterfacesRemoved(path, ["org.bluez.Device1"])
            say("heard 10")
        return True
    GLib.timeout_add(10, heard)


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()
    name = dbus.service.BusName("org.bluez", bus)  # noqa: F841  (held while running)
    root = Root(bus)
    agents = AgentManager(bus)
    root.objects[ADAPTER] = Adapter(bus, root, agents)
    if "--off" in sys.argv[1:]:
        root.objects[ADAPTER].props["Powered"] = dbus.Boolean(False)
    if "--busy" in sys.argv[1:]:
        busy(bus, root, agents)
    say("ready")
    GLib.MainLoop().run()


if __name__ == "__main__":
    main()
