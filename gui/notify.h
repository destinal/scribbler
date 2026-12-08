// One desktop notification, for something the user should see even with the launcher behind
// other windows: a chip of a printer that crashed (DESIGN crashvis 3.2). desktopNotify(title,
// body, onClick, window) shows it the way the system has:
//  - Linux and the like: the freedesktop notification service over the session D-Bus (GNOME,
//    KDE and the rest, no tray needed), with a "Show" action; without D-Bus or the service, a
//    tray icon's message where there is a tray;
//  - macOS: the system's notification centre (UNUserNotificationCenter, called through the ObjC
//    runtime as macos_activity.h does, without .mm files); permission is asked at the first
//    notification, not at the start; needs the app bundle (its identifier);
//  - Windows: a tray icon made for the message (Windows shows it as a toast), taken away again
//    after a minute.
// On all of them the window's taskbar or Dock entry also asks for attention
// (QApplication::alert). Where none of this can be had, nothing more happens: the banner and the
// red row in the list still say it. Clicking the notification (or Show) calls onClick.
#pragma once
#include <QtWidgets>
#include <functional>
#ifdef SCRIBBLER_DBUS
#include <QtDBus>
#endif
#ifdef Q_OS_MACOS
#include <objc/runtime.h>
#include <objc/message.h>
#endif

namespace notify {

// SCRIBBLER_NOTIFY_LOG=1: what was tried and what answered, on the standard error
inline bool tracing() { return qEnvironmentVariableIntValue("SCRIBBLER_NOTIFY_LOG") != 0; }

#ifndef QT_NO_SYSTEMTRAYICON
// a tray icon that lives for one message, then goes
inline bool trayMessage(const QString &title, const QString &body, std::function<void()> onClick, bool error = true)
{
    if (!QSystemTrayIcon::isSystemTrayAvailable())
        return false;
    auto *tray = new QSystemTrayIcon(QApplication::windowIcon(), qApp);
    tray->setToolTip(QStringLiteral("scribbler"));
    QObject::connect(tray, &QSystemTrayIcon::messageClicked, tray, [onClick] { if (onClick) onClick(); });
    QObject::connect(tray, &QSystemTrayIcon::activated, tray, [onClick](QSystemTrayIcon::ActivationReason) { if (onClick) onClick(); });
    tray->show();
    tray->showMessage(title, body, error ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information, 20000);
    QTimer::singleShot(60000, tray, [tray] {
        tray->hide();
        tray->deleteLater();
    });
    if (tracing())
        fprintf(stderr, "notify: tray message \"%s\"\n", qPrintable(title));
    return true;
}
#endif

#if defined(SCRIBBLER_DBUS) && defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
// The freedesktop service's ActionInvoked(uint id, QString action) is broadcast to every client:
// it is taken here with its arguments, and only our own notifications' ids are acted on. (The
// window has no moc: the signal of the service's QDBusInterface is connected straight to this
// object's qt_metacall, which takes the one method it is connected to.)
class FdoClicks : public QObject
{
public:
    static FdoClicks *get()
    {
        static FdoClicks *one = new FdoClicks;
        return one;
    }
    void add(uint id, std::function<void()> onClick)
    {
        wire();
        clicks.insert(id, std::move(onClick));
    }

    int qt_metacall(QMetaObject::Call call, int index, void **argv) override
    {
        index = QObject::qt_metacall(call, index, argv);
        if (index < 0 || call != QMetaObject::InvokeMetaMethod)
            return index;
        if (index == 0) {       // (our one method: ActionInvoked's arguments)
            const uint id = *static_cast<const uint *>(argv[1]);
            const QString action = *static_cast<const QString *>(argv[2]);
            if (tracing())
                fprintf(stderr, "notify: action %s on %u (%s)\n", qPrintable(action), id, clicks.contains(id) ? "ours" : "not ours");
            if (clicks.contains(id)) {
                const std::function<void()> go = clicks.take(id);
                if (go)
                    QTimer::singleShot(0, qApp, go);
            }
        }
        return index - 1;
    }

private:
    void wire()
    {
        if (iface)
            return;
        iface = new QDBusInterface(QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
                                   QStringLiteral("org.freedesktop.Notifications"), QDBusConnection::sessionBus(), this);
        const int signal = iface->metaObject()->indexOfSignal("ActionInvoked(uint,QString)");
        // (our own method: the first after QObject's)
        const bool ok = signal >= 0 && QMetaObject::connect(iface, signal, this, QObject::staticMetaObject.methodCount(), Qt::DirectConnection);
        if (tracing())
            fprintf(stderr, "notify: ActionInvoked %s\n", ok ? "followed" : "not found: a click does nothing more than the service's own");
    }
    QDBusInterface *iface = nullptr;
    QHash<uint, std::function<void()>> clicks;
};

// Notify(app_name, replaces_id, app_icon, summary, body, actions, hints, expire_timeout) -> id;
// false where the service does not answer (then the tray, if any)
inline void fdoNotify(const QString &title, const QString &body, std::function<void()> onClick, bool error = true)
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    auto fallback = [title, body, onClick, error] {
#ifndef QT_NO_SYSTEMTRAYICON
        trayMessage(title, body, onClick, error);
#else
        Q_UNUSED(error)
#endif
    };
    if (!bus.isConnected()) {
        fallback();
        return;
    }
    QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
                                                    QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    QVariantMap hints;
    hints.insert(QStringLiteral("desktop-entry"), QStringLiteral("scribbler"));     // (grouped under the program)
    hints.insert(QStringLiteral("urgency"), QVariant::fromValue(uchar(1)));         // normal: it goes on its own; the banner stays
    hints.insert(QStringLiteral("category"), error ? QStringLiteral("device.error") : QStringLiteral("device"));
    m << QStringLiteral("scribbler") << uint(0) << QStringLiteral("scribbler") << title << body
      << QStringList{QStringLiteral("default"), QObject::tr("Show"), QStringLiteral("show"), QObject::tr("Show")} << hints << int(-1);
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(m, 5000), qApp);
    QObject::connect(w, &QDBusPendingCallWatcher::finished, qApp, [onClick, fallback](QDBusPendingCallWatcher *call) {
        call->deleteLater();
        const QDBusMessage r = call->reply();
        if (r.type() != QDBusMessage::ReplyMessage || r.arguments().isEmpty()) {
            if (tracing())
                fprintf(stderr, "notify: no notification service (%s)\n", qPrintable(r.errorName()));
            fallback();
            return;
        }
        const uint id = r.arguments().first().toUInt();
        if (tracing())
            fprintf(stderr, "notify: shown by the desktop's notification service, id %u\n", id);
        FdoClicks::get()->add(id, onClick);
    });
}
#endif

#ifdef Q_OS_MACOS
// UNUserNotificationCenter, through the ObjC runtime. A delegate class is made at the first call:
// it shows the message also while scribbler is in front, and a click calls the callback kept
// under the request's identifier.
struct MacNotify {
    static QHash<QString, std::function<void()>> &clicks()
    {
        static QHash<QString, std::function<void()>> c;
        return c;
    }
    static id str(const QString &s)
    {
        return reinterpret_cast<id (*)(Class, SEL, const char *)>(objc_msgSend)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), s.toUtf8().constData());
    }
    static QString qstr(id s)
    {
        if (!s)
            return QString();
        return QString::fromUtf8(reinterpret_cast<const char *(*)(id, SEL)>(objc_msgSend)(s, sel_registerName("UTF8String")));
    }
    static id send(id o, const char *sel) { return reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(o, sel_registerName(sel)); }
    static id sendClass(const char *cls, const char *sel) { return reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(objc_getClass(cls), sel_registerName(sel)); }

#if defined(__BLOCKS__)
    // -userNotificationCenter:willPresentNotification:withCompletionHandler: - shown while in front too
    static void willPresent(id, SEL, id, id, void (^done)(unsigned long))
    {
        if (done)
            done((1UL << 1) | (1UL << 4) | (1UL << 3));     // UNNotificationPresentationOptionSound | Banner | List
    }
    // -userNotificationCenter:didReceiveNotificationResponse:withCompletionHandler: - a click
    static void didReceive(id, SEL, id, id response, void (^done)(void))
    {
        const QString key = qstr(send(send(send(response, "notification"), "request"), "identifier"));
        if (tracing())
            fprintf(stderr, "notify: clicked %s\n", qPrintable(key));
        if (clicks().contains(key)) {
            const std::function<void()> go = clicks().take(key);
            if (go)
                QTimer::singleShot(0, qApp, go);
        }
        if (done)
            done();
    }
#endif

    static bool show(const QString &title, const QString &body, std::function<void()> onClick)
    {
#if defined(__BLOCKS__)
        // (without the bundle's identifier the centre throws: a binary started outside its .app)
        id bundle = sendClass("NSBundle", "mainBundle");
        if (!bundle || !send(bundle, "bundleIdentifier") || !objc_getClass("UNUserNotificationCenter")) {
            if (tracing())
                fprintf(stderr, "notify: no app bundle or no UserNotifications: none shown\n");
            return false;
        }
        id center = sendClass("UNUserNotificationCenter", "currentNotificationCenter");
        if (!center)
            return false;
        static bool once = false;
        if (!once) {
            once = true;
            Class cls = objc_allocateClassPair(objc_getClass("NSObject"), "ScribblerNotifyDelegate", 0);
            if (cls) {
                class_addMethod(cls, sel_registerName("userNotificationCenter:willPresentNotification:withCompletionHandler:"), reinterpret_cast<IMP>(&willPresent), "v@:@@@?");
                class_addMethod(cls, sel_registerName("userNotificationCenter:didReceiveNotificationResponse:withCompletionHandler:"), reinterpret_cast<IMP>(&didReceive), "v@:@@@?");
                if (Protocol *p = objc_getProtocol("UNUserNotificationCenterDelegate"))
                    class_addProtocol(cls, p);
                objc_registerClassPair(cls);
                id delegate = send(reinterpret_cast<id>(cls), "new");       // (kept for the program's life: the centre holds it weakly)
                reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(center, sel_registerName("setDelegate:"), delegate);
            }
            // permission, at the first notification (not at the start): alert | sound
            void (^asked)(signed char, id) = ^(signed char granted, id) {
                if (tracing())
                    fprintf(stderr, "notify: permission %s\n", granted ? "given" : "refused");
            };
            reinterpret_cast<void (*)(id, SEL, unsigned long, void (^)(signed char, id))>(objc_msgSend)(center, sel_registerName("requestAuthorizationWithOptions:completionHandler:"), (1UL << 2) | (1UL << 1), asked);
        }
        id content = send(sendClass("UNMutableNotificationContent", "alloc"), "init");
        reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(content, sel_registerName("setTitle:"), str(title));
        reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(content, sel_registerName("setBody:"), str(body));
        static int n = 0;
        const QString key = QStringLiteral("scribbler-%1-%2").arg(QCoreApplication::applicationPid()).arg(++n);
        id request = reinterpret_cast<id (*)(Class, SEL, id, id, id)>(objc_msgSend)(objc_getClass("UNNotificationRequest"), sel_registerName("requestWithIdentifier:content:trigger:"),
                                                                                  str(key), content, nullptr);
        clicks().insert(key, std::move(onClick));
        reinterpret_cast<void (*)(id, SEL, id, id)>(objc_msgSend)(center, sel_registerName("addNotificationRequest:withCompletionHandler:"), request, nullptr);
        send(content, "release");
        if (tracing())
            fprintf(stderr, "notify: handed to the notification centre (%s)\n", qPrintable(key));
        return true;
#else
        Q_UNUSED(title)
        Q_UNUSED(body)
        Q_UNUSED(onClick)
        return false;
#endif
    }
};
#endif

// The notification; window: the one whose taskbar or Dock entry asks for attention (may be null);
// error: something went wrong (a crash), else news (a chip flashed: flashnote.h)
inline void desktopNotify(const QString &title, const QString &body, std::function<void()> onClick, QWidget *window, bool error = true)
{
    Q_UNUSED(error)     // (macOS: one kind of notification)
    if (window)
        QApplication::alert(window);
    if (qEnvironmentVariableIntValue("SCRIBBLER_NO_NOTIFY"))       // (pictures and tests: the attention only)
        return;
#if defined(Q_OS_MACOS)
    MacNotify::show(title, body, std::move(onClick));
#elif defined(Q_OS_WIN)
#ifndef QT_NO_SYSTEMTRAYICON
    trayMessage(title, body, std::move(onClick), error);
#endif
#elif defined(SCRIBBLER_DBUS)
    fdoNotify(title, body, std::move(onClick), error);
#elif !defined(QT_NO_SYSTEMTRAYICON)
    trayMessage(title, body, std::move(onClick), error);
#else
    Q_UNUSED(title)
    Q_UNUSED(body)
    Q_UNUSED(onClick)
#endif
}

}   // namespace notify
