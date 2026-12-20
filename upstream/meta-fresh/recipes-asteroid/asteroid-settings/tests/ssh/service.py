import dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib

NAME, PROPERTIES = "org.asteroidos.Ssh1", "org.freedesktop.DBus.Properties"


class Service(dbus.service.Object):
    """As fresh-ssh: the signal of a change has only names"""
    values = {"Enabled": True, "PasswordLogin": False, "PasswordSet": False, "Sessions": dbus.UInt32(1), "HostKey": "SHA256:host",
              "Keys": dbus.Array([], signature="(ssssb)")}

    @dbus.service.method(PROPERTIES, "s", "a{sv}")
    def GetAll(self, interface):
        return dbus.Dictionary(self.values, signature="sv")

    @dbus.service.signal(PROPERTIES, "sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    def change(self, **values):
        self.values.update(values)
        self.PropertiesChanged(NAME, dbus.Dictionary({}, signature="sv"), list(values))

    @dbus.service.method(NAME, "b", "")
    def SetEnabled(self, on):
        self.change(Enabled=dbus.Boolean(on))

    @dbus.service.method(NAME, "b", "")
    def SetPasswordLogin(self, on):
        self.change(PasswordLogin=dbus.Boolean(on))

    @dbus.service.method(NAME, "s", "")
    def SetPassword(self, password):
        if password != "a good one":
            raise dbus.DBusException("no", name=NAME + ".Error.BadPassword")
        self.change(PasswordSet=dbus.Boolean(True))

    @dbus.service.method(NAME, "", "")
    def RemovePassword(self):
        self.change(PasswordSet=dbus.Boolean(False))

    @dbus.service.method(NAME, "sss", "s")
    def AddKey(self, account, line, name):
        self.change(Keys=dbus.Array([dbus.Struct((account, "SHA256:x", line, name, True), signature="ssssb")], signature="(ssssb)"))
        return "SHA256:x"

    @dbus.service.method(NAME, "ss", "")
    def RemoveKey(self, account, ident):
        raise dbus.DBusException("no", name=NAME + ".Error.Fixed")


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
name = dbus.service.BusName(NAME, bus)
service = Service(bus, "/org/asteroidos/Ssh")
GLib.MainLoop().run()
