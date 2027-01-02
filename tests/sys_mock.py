"""The other side of tests/test_sys.c on a private bus: notification daemon,
tray watcher, portals, logind, and a secret service that only speaks plain and
keeps its collection locked. Written with dbus-next, so it shares no code with
what it tests. The test asks it to evaluate small expressions (test.Mock.Ask)."""
import asyncio
import logging
import sys
import traceback

from dbus_next import DBusError, Message, MessageType, Variant
from dbus_next.aio import MessageBus
from dbus_next.constants import NameFlag, PropertyAccess, RequestNameReply
from dbus_next.service import ServiceInterface, dbus_property, method, signal

logging.disable(logging.ERROR)  # the errors it answers with are meant
buses = {}
G = globals()


class Notes(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.Notifications')
        self.caps = ['actions', 'body', 'body-markup', 'inline-reply', 'persistence']
        self.got = []
        self.closed = []
        self.next = 100

    @method()
    def GetCapabilities(self) -> 'as':
        return self.caps

    @method()
    async def Notify(self, app: 's', replaces: 'u', icon: 's', title: 's', body: 's', actions: 'as', hints: 'a{sv}', timeout: 'i') -> 'u':
        await asyncio.sleep(0.02)
        if not replaces:
            self.next += 1
        self.got.append(dict(id=replaces or self.next, app=app, replaces=replaces, icon=icon, title=title, body=body, actions=actions,
                             hints={k: v.value for k, v in hints.items()}, sig={k: v.signature for k, v in hints.items()}, timeout=timeout))
        return replaces or self.next

    @method()
    def CloseNotification(self, id: 'u'):
        self.closed.append(id)
        self.NotificationClosed(id, 3)

    @method()
    def GetServerInformation(self) -> 'ssss':
        return ['mock', 'test', '1', '1.2']

    @signal()
    def NotificationClosed(self, id, reason) -> 'uu':
        return [id, reason]

    @signal()
    def ActionInvoked(self, id, key) -> 'us':
        return [id, key]

    @signal()
    def ActivationToken(self, id, token) -> 'us':
        return [id, token]

    @signal()
    def NotificationReplied(self, id, text) -> 'us':
        return [id, text]


class Watcher(ServiceInterface):
    def __init__(self):
        super().__init__('org.kde.StatusNotifierWatcher')
        self.items = []

    @method()
    def RegisterStatusNotifierItem(self, name: 's'):
        self.items.append(name)

    @dbus_property(access=PropertyAccess.READ)
    def IsStatusNotifierHostRegistered(self) -> 'b':
        return True


class Item:
    """What a bar does with an item, through introspection alone"""

    async def open(self, name):
        bus = buses['watcher']
        x = await bus.introspect(name, '/StatusNotifierItem')
        self.obj = bus.get_proxy_object(name, '/StatusNotifierItem', x)
        self.sni = self.obj.get_interface('org.kde.StatusNotifierItem')
        path = await self.sni.get_menu()
        m = await bus.introspect(name, path)
        self.menu = bus.get_proxy_object(name, path, m).get_interface('com.canonical.dbusmenu')
        self.signals = []
        for s in ('icon', 'status', 'tool_tip'):
            getattr(self.sni, 'on_new_' + s)(self.note(s))
        self.menu.on_layout_updated(self.note('layout'))
        await bus.introspect('org.freedesktop.DBus', '/')  # by now the rules are in place
        return 'ok'

    def note(self, what):
        def f(*a):
            self.signals.append((what,) + a)
        # dbus-next counts the parameters
        return {'icon': lambda: f(), 'tool_tip': lambda: f(), 'status': lambda s: f(s), 'layout': lambda r, p: f(r, p)}[what]

    async def layout(self, names=[]):
        rev, (id, props, kids) = await self.menu.call_get_layout(0, -1, names)
        return rev, id, {k: v.value for k, v in props.items()}, [(k.value[0], {a: b.value for a, b in k.value[1].items()}) for k in kids]


    async def yellow(self):
        """How much of the largest picture is post yellow, in per cent"""
        w, h, px = (await self.sni.get_icon_pixmap())[-1]
        near = sum(px[i] == 255 and px[i + 1] > 230 and 180 < px[i + 2] < 225 and px[i + 3] < 90 for i in range(0, len(px), 4))
        return near * 100 // (w * h)


class Settings(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.portal.Settings')
        self.scheme = 1

    @method()
    def ReadOne(self, space: 's', key: 's') -> 'v':
        assert (space, key) == ('org.freedesktop.appearance', 'color-scheme')
        return Variant('u', self.scheme)

    @signal()
    def SettingChanged(self, space, key, v) -> 'ssv':
        return [space, key, v]

    def set(self, v):
        self.scheme = v
        self.SettingChanged('org.freedesktop.appearance', 'color-scheme', Variant('u', v))


class ProxyResolver(ServiceInterface):
    ways, asked, late, odd = ['direct://'], [], 0, None # odd: a signature and a body that are not what the portal promises

    def __init__(self):
        super().__init__('org.freedesktop.portal.ProxyResolver')

    @method()
    async def Lookup(self, uri: 's') -> 'as':
        ProxyResolver.asked.append(uri)
        await asyncio.sleep(ProxyResolver.late)
        if ProxyResolver.ways is None:
            raise DBusError('org.freedesktop.portal.Error.Failed', 'the script is broken')
        return ProxyResolver.ways


class Request(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.portal.Request')

    @signal()
    def Response(self, code, results) -> 'ua{sv}':
        return [code, results]


class Portal:
    calls = []
    answer = (0, {})
    odd_handle = False
    fail = False
    serial = 0

    @classmethod
    def take(cls, what, sender, args, options):
        if cls.fail:
            raise DBusError('org.freedesktop.portal.Error.Failed', 'no backend')
        cls.calls.append((what, args, {k: v.value for k, v in options.items()}))
        cls.serial += 1
        token = options['handle_token'].value if not cls.odd_handle else 'odd%d' % cls.serial
        path = '/org/freedesktop/portal/desktop/request/%s/%s' % (sender[1:].replace('.', '_'), token)
        r = Request()
        bus = buses['portal']
        bus.export(path, r)
        code, results = cls.answer
        if cls.odd_handle:
            asyncio.get_event_loop().call_later(0.1, r.Response, code, results)
        else:
            r.Response(code, results)  # even before the call has returned
        return path


# dbus-next hides the sender from methods; a message handler sees it first
last_sender = [None]


class FileChooser(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.portal.FileChooser')

    @method()
    def OpenFile(self, parent: 's', title: 's', options: 'a{sv}') -> 'o':
        return Portal.take('open', last_sender[0], (parent, title), options)

    @method()
    def SaveFile(self, parent: 's', title: 's', options: 'a{sv}') -> 'o':
        return Portal.take('save', last_sender[0], (parent, title), options)


class OpenURI(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.portal.OpenURI')

    @method()
    def OpenURI(self, parent: 's', uri: 's', options: 'a{sv}') -> 'o':
        return Portal.take('uri', last_sender[0], (parent, uri), options)

    @method()
    def OpenFile(self, parent: 's', fd: 'h', options: 'a{sv}') -> 'o':
        return Portal.take('file', last_sender[0], (parent, fd_path(fd)), options)

    @method()
    def OpenDirectory(self, parent: 's', fd: 'h', options: 'a{sv}') -> 'o':
        return Portal.take('directory', last_sender[0], (parent, fd_path(fd)), options)


def fd_path(fd):
    import os
    p = os.readlink('/proc/self/fd/%d' % fd)
    os.close(fd)
    return p


class Login(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.login1.Manager')

    @signal()
    def PrepareForSleep(self, going) -> 'b':
        return going


# ── A plain, locked secret service ──
class Secrets(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.Secret.Service')
        self.locked = True
        self.dismiss = False
        self.takes = 0.05   # seconds until the person has typed the password
        self.broken = False
        self.hides = False  # like KeePassXC: what is locked is not even named
        self.prompts = 0
        self.items = {}

    @method()
    def OpenSession(self, alg: 's', v: 'v') -> 'vo':
        if self.broken:
            raise DBusError('org.freedesktop.DBus.Error.Failed', 'not today')
        if alg != 'plain':
            raise DBusError('org.freedesktop.DBus.Error.NotSupported', 'only plain')
        return [Variant('s', ''), '/org/freedesktop/secrets/session/1']

    def lock(self, on):
        self.locked = on
        self.CollectionChanged('/org/freedesktop/secrets/collection/main')

    @signal()
    def CollectionChanged(self, path) -> 'o':
        return path

    @method()
    def ReadAlias(self, name: 's') -> 'o':
        return '/org/freedesktop/secrets/collection/main' if name == 'default' else '/'

    @method()
    def SearchItems(self, attrs: 'a{ss}') -> 'aoao':
        found = [p for p, i in self.items.items() if all(i.attrs.get(k) == v for k, v in attrs.items())]
        return [[], [] if self.hides else found] if self.locked else [found, []]

    @method()
    def Unlock(self, objects: 'ao') -> 'aoo':
        if not self.locked:
            return [objects, '/']
        self.prompts += 1
        path = '/org/freedesktop/secrets/prompt/p%d' % self.prompts
        buses['secrets'].export(path, Prompt(self))
        return [[], path]


class Prompt(ServiceInterface):
    def __init__(self, service):
        super().__init__('org.freedesktop.Secret.Prompt')
        self.service = service

    @method()
    async def Prompt(self, window: 's'):
        async def later():
            await asyncio.sleep(self.service.takes)
            if not self.service.dismiss:
                self.service.lock(False)
            self.Completed(self.service.dismiss, Variant('ao', []))
        asyncio.ensure_future(later())

    @signal()
    def Completed(self, dismissed, v) -> 'bv':
        return [dismissed, v]


class Collection(ServiceInterface):
    def __init__(self, service):
        super().__init__('org.freedesktop.Secret.Collection')
        self.service = service
        self.n = 0

    @dbus_property(access=PropertyAccess.READ)
    def Locked(self) -> 'b':
        return self.service.locked

    @method()
    def CreateItem(self, props: 'a{sv}', secret: '(oayays)', replace: 'b') -> 'oo':
        if self.service.locked:
            raise DBusError('org.freedesktop.Secret.Error.IsLocked', 'locked')
        attrs = props['org.freedesktop.Secret.Item.Attributes'].value
        path = next((p for p, i in self.service.items.items() if replace and i.attrs == attrs), None)
        if path:
            self.service.items[path].secret = secret
        else:
            self.n += 1
            path = '/org/freedesktop/secrets/collection/main/%d' % self.n
            item = SecretItem(self.service, path, attrs, secret)
            self.service.items[path] = item
            buses['secrets'].export(path, item)
        return [path, '/']


class SecretItem(ServiceInterface):
    def __init__(self, service, path, attrs, secret):
        super().__init__('org.freedesktop.Secret.Item')
        self.service, self.path, self.attrs, self.secret = service, path, attrs, secret

    @method()
    def GetSecret(self, session: 'o') -> '(oayays)':
        return [session, b'', self.secret[2], self.secret[3]]

    @method()
    def Delete(self) -> 'o':
        if getattr(self.service, 'stubborn', False):
            raise DBusError('org.freedesktop.Secret.Error.IsLocked', 'it stays')
        del self.service.items[self.path]
        buses['secrets'].unexport(self.path)
        return '/'


def twin(value):  # beside the first one: another with the same attributes, as a hand or another program may put it there
    c = secrets.collection
    c.n += 1
    first = next(iter(secrets.items.values()))
    path = '/org/freedesktop/secrets/collection/main/%d' % c.n
    secrets.items[path] = SecretItem(secrets, path, dict(first.attrs), ['/', b'', value.encode(), 'text/plain'])
    buses['secrets'].export(path, secrets.items[path])


class Mock(ServiceInterface):
    def __init__(self):
        super().__init__('test.Mock')

    @method()
    async def Ask(self, what: 's') -> 's':
        try:
            r = eval(what, G)
            if asyncio.iscoroutine(r):
                r = await r
            return str(r)
        except Exception:
            return traceback.format_exc()


async def serve(key, name, objects, address=None):
    bus = await MessageBus(bus_address=address, negotiate_unix_fd=True).connect()
    if key == 'portal':
        def see(m):
            if m.message_type == MessageType.METHOD_CALL:
                last_sender[0] = m.sender
        bus.add_message_handler(see)
    for path, o in objects:
        bus.export(path, o)
    r = await bus.request_name(name, NameFlag.DO_NOT_QUEUE)
    assert r == RequestNameReply.PRIMARY_OWNER, name
    buses[key] = bus
    return name


async def start_notes(caps=None):
    G['notes'] = Notes()
    if caps is not None:
        notes.caps = caps
    return await serve('notes', 'org.freedesktop.Notifications', [('/org/freedesktop/Notifications', notes)])


async def start_watcher():
    G['watcher'], G['item'] = Watcher(), Item()
    return await serve('watcher', 'org.kde.StatusNotifierWatcher', [('/StatusNotifierWatcher', watcher)])


async def start_portal(proxies=True):
    G['settings'] = Settings()
    p = '/org/freedesktop/portal/desktop'
    name = await serve('portal', 'org.freedesktop.portal.Desktop', [(p, settings), (p, FileChooser()), (p, OpenURI())] + ([(p, ProxyResolver())] if proxies else []))
    buses['portal'].add_message_handler(lambda m: Message.new_method_return(m, *ProxyResolver.odd) if m.member == 'Lookup' and ProxyResolver.odd else None)
    return name


async def start_secrets(again=False):
    """again: the same one with what it held, locked, as after a login"""
    old = G['secrets'].items if again else {}
    G['secrets'] = Secrets()
    p = '/org/freedesktop/secrets'
    c = Collection(secrets)
    c.n, secrets.collection = 1000 * len(old), c
    name = await serve('secrets', 'org.freedesktop.secrets', [(p, secrets), (p + '/collection/main', c)])
    for path, i in old.items():
        secrets.items[path] = item = SecretItem(secrets, path, i.attrs, i.secret)
        buses['secrets'].export(path, item)
    return name


async def start_login():
    G['login'] = Login()
    return await serve('login', 'org.freedesktop.login1', [('/org/freedesktop/login1', login)])


def stop(key):
    buses.pop(key).disconnect()
    return 'stopped'


async def raw(dest, path, iface, member, sig='', body=[]):
    """A call without introspection; errors come back by name"""
    m = await buses['mock'].call(Message(destination=dest, path=path, interface=iface, member=member, signature=sig, body=body))
    return (m.error_name if m.message_type == MessageType.ERROR else m.body)


async def spoof(dest, path, iface, member, sig, body):
    """A signal straight to the app from somebody who does not own the service"""
    await buses['mock'].send(Message(message_type=MessageType.SIGNAL, destination=dest, path=path, interface=iface, member=member, signature=sig, body=body))
    return 'sent'


async def main():
    await serve('mock', 'test.Mock', [('/test', Mock())])
    print('ready', flush=True)
    await asyncio.get_event_loop().create_future()

try:
    asyncio.run(main())
except (KeyboardInterrupt, EOFError, ConnectionError):
    sys.exit(0)
