// The notes of a chip flashed (scribbler_core::flashnote: every program written into a chip - by
// the printer's own software, or chosen with use, use-file or Flash again - and a flash that
// stopped half-way): the launcher's desktop notification for each one, once - unless
// Preferences > Notifications "Notify when a chip is flashed" is off - and the printer window's
// line on its status bar, which stays either way.
#pragma once
#include "widgets.h"
#include "notify.h"

namespace flashnote {

// Preferences: the desktop part of the notes (the window's line stays)
inline bool desktopOn() { return QSettings().value("preferences/notify-chip-flashed", true).toBool(); }
inline void setDesktopOn(bool on) { QSettings().setValue("preferences/notify-chip-flashed", on); }

// The launcher: one desktop notification for each chip flashed after it started (the list's
// chip_flashes), once each. Returns how many were shown.
inline int notifyNew(const QJsonArray &printers, double since, QSet<QString> &seen, std::function<void(const QString &)> show, QWidget *window)
{
    int n = 0;
    for (const QJsonValue &v : printers) {
        const QJsonObject m = v.toObject();
        const QString id = m["id"].toString();
        for (const QJsonValue &f : m["chip_flashes"].toArray()) {
            const QJsonObject note = f.toObject();
            const QString key = QStringLiteral("%1|%2|%3").arg(id, note["chip"].toString()).arg(note["time"].toDouble(), 0, 'f', 3);
            if (seen.contains(key))
                continue;
            seen.insert(key);
            if (note["time"].toDouble() < since || !desktopOn())
                continue;       // (from before this launcher: the Chips view's history has it)
            if (notify::tracing())
                fprintf(stderr, "notify: chip flashed: %s\n", qPrintable(note["words"].toString()));
            notify::desktopNotify(note["partial"].toBool() ? QObject::tr("Chip only partly flashed") : QObject::tr("Chip flashed"),
                                  note["words"].toString(), [show, id] { if (show) show(id); }, window, note["partial"].toBool());
            n++;
        }
    }
    return n;
}

// The printer's window: the newest note on its status bar for half a minute, once, if it came after `*shown`.
inline void statusLine(const QJsonObject &status, double *shown, QStatusBar *bar)
{
    const QJsonObject note = status.value(QLatin1String("chip_flash")).toObject();
    const double t = note.value(QLatin1String("time")).toDouble();
    if (note.isEmpty() || t <= *shown)
        return;
    *shown = t;
    // (the window is the printer's own: its name in front is left out, so the line fits beside the tweaks)
    QString words = note.value(QLatin1String("words")).toString();
    const QString name = status.value(QLatin1String("name")).toString() + QLatin1String(": ");
    if (name.size() > 2 && words.startsWith(name))
        words = words.mid(name.size());
    if (!words.isEmpty())
        words[0] = words[0].toUpper();
    bar->showMessage(words, 30000);
}

}   // namespace flashnote
