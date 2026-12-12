# A stand-in for the XDG desktop portal's FileChooser (ticket 0122's tools/not-portal-test.sh), on a private bus:
# each call logged (method, parent, title, options) as a line of JSON to $MOCK_LOG; answered as the file $MOCK_CTL
# says at that call (its first line the mode, the rest the URIs, space-separated): "choose" (the URIs), "cancel",
# "fail" (code 2).
import json, os, sys
import dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib

dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()

def plain(v):
    if isinstance(v, (dbus.Array, list)):
        if v and all(isinstance(x, dbus.Byte) for x in v):
            return bytes(v).decode(errors='replace')
        return [plain(x) for x in v]
    if isinstance(v, (dbus.Struct, tuple)):
        return [plain(x) for x in v]
    if isinstance(v, dbus.Dictionary):
        return {str(k): plain(x) for k, x in v.items()}
    if isinstance(v, dbus.Boolean):
        return bool(v)
    if isinstance(v, (dbus.UInt32, dbus.Int32)):
        return int(v)
    return str(v)

class Request(dbus.service.Object):
    @dbus.service.signal('org.freedesktop.portal.Request', signature='ua{sv}')
    def Response(self, code, results):
        pass

class Portal(dbus.service.Object):
    def call(self, method, parent, title, options, sender):
        with open(os.environ['MOCK_LOG'], 'a') as f:
            f.write(json.dumps({'method': method, 'parent': str(parent), 'title': str(title),
                                'options': plain(options)}) + '\n')
        token = str(options.get('handle_token', 'x'))
        path = '/org/freedesktop/portal/desktop/request/%s/%s' % (sender[1:].replace('.', '_'), token)
        req = Request(bus, path)
        ctl = open(os.environ['MOCK_CTL']).read().split('\n', 1)
        mode, uris = ctl[0].strip() or 'choose', (ctl[1] if len(ctl) > 1 else '').split()
        def answer():
            if mode == 'choose':
                req.Response(dbus.UInt32(0), dbus.Dictionary(
                    {'uris': dbus.Array(uris, signature='s')}, signature='sv'))
            else:
                req.Response(dbus.UInt32(1 if mode == 'cancel' else 2), dbus.Dictionary({}, signature='sv'))
            req.remove_from_connection()
            return False
        GLib.timeout_add(100, answer)
        return dbus.ObjectPath(path)

    @dbus.service.method('org.freedesktop.portal.FileChooser', in_signature='ssa{sv}', out_signature='o',
                         sender_keyword='sender')
    def OpenFile(self, parent, title, options, sender=None):
        return self.call('OpenFile', parent, title, options, sender)

    @dbus.service.method('org.freedesktop.portal.FileChooser', in_signature='ssa{sv}', out_signature='o',
                         sender_keyword='sender')
    def SaveFile(self, parent, title, options, sender=None):
        return self.call('SaveFile', parent, title, options, sender)

name = dbus.service.BusName('org.freedesktop.portal.Desktop', bus)
Portal(bus, '/org/freedesktop/portal/desktop')
print('ready', flush=True)
GLib.MainLoop().run()
