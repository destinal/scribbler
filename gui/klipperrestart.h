#pragma once
// "Restart Klipper": FIRMWARE_RESTART, for Klipper to start again with its chips - after a chip was
// reset, power cycled, flashed, debugged or switched between emulated and simulated, Klipper has
// lost it until then. One action for every place that offers it (the Machine menu, the Chips
// panel, the crash banner, the debugger, the Hardware page after a switch). nvm_gcode_json sends
// it by the first way that takes it: Moonraker, Creality's service, the adb link to Klipper's own
// socket (host/core/src/klippy_socket.rs). Nothing is done without a click; while a print runs
// it asks first. Not the staged settings' "Apply changes (restarts Klipper)" (settings.h, tweaks.h).
#include "widgets.h"

namespace klipperrestart {

inline QString label()
{
    return QObject::tr("Restart Klipper");
}

inline QString tip()
{
    return QObject::tr("Sends FIRMWARE_RESTART: Klipper starts again and brings back the chips it lost");
}

// The way it went, in words, from nvm_gcode_json's "via".
inline QString via(const QString &v)
{
    if (v == "moonraker")
        return QObject::tr("through Moonraker");
    if (v == "creality")
        return QObject::tr("through Creality's service");
    if (v == "adb")
        return QObject::tr("through the adb link");
    return QString();
}

// Restart Klipper on printer `id`; `said` gets the line to show (ok: sent; not ok: why not, also
// in a warning box). Asks first while a print runs, unless the person was asked already (`asked`).
inline void run(QWidget *parent, const QString &id, std::function<void(const QString &, bool)> said = {}, bool asked = false)
{
    const QByteArray i = id.toUtf8();
    QPointer<QWidget> p(parent);
    async(parent, [i] { return take(nvm_chips_json(i.constData(), "{\"op\":\"printing\"}")); }, [p, i, said, asked](const QJsonObject &r) {
        if (!p)
            return;
        if (r["printing"].toBool() && !asked) {
            QMessageBox box(QMessageBox::Warning, QObject::tr("A print is running"), QObject::tr("Restart Klipper and stop the print?"), QMessageBox::Cancel, p);
            box.setInformativeText(QObject::tr("A print is running. Restarting Klipper stops it, as on a real printer."));
            auto *go = box.addButton(label(), QMessageBox::DestructiveRole);
            box.setDefaultButton(QMessageBox::Cancel);
            box.exec();
            if (box.clickedButton() != go)
                return;
        }
        if (said)
            said(QObject::tr("Restarting Klipper…"), true);
        async(p, [i] { return take(nvm_gcode_json(i.constData(), "FIRMWARE_RESTART")); }, [p, said](const QJsonObject &a) {
            if (!p)
                return;
            if (!a["ok"].toBool()) {
                const QString why = a["error"].toString();
                if (said)
                    said(QObject::tr("Klipper was not restarted: %1").arg(why), false);
                QMessageBox::warning(p, label(), QObject::tr("Klipper was not restarted.") + "\n\n" + why);
                return;
            }
            const QString how = via(a["via"].toString());
            if (said)
                said(how.isEmpty() ? QObject::tr("Klipper is restarting (FIRMWARE_RESTART sent).")
                                   : QObject::tr("Klipper is restarting (FIRMWARE_RESTART sent %1).").arg(how),
                     true);
        });
    });
}

// A button for it, the tooltip set.
inline QPushButton *button(const QString &id, QWidget *parent, std::function<void(const QString &, bool)> said = {})
{
    auto *b = new QPushButton(label(), parent);
    b->setToolTip(tip());
    b->setAccessibleName(label());
    QObject::connect(b, &QPushButton::clicked, b, [b, id, said] { run(b->window(), id, said); });
    return b;
}

}        // namespace klipperrestart
