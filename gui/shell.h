// The manager window's frame: the list of printers on the left (a field to find one, New, the
// groups Running and Off), the marked printer's header (name, state, what can be done with it)
// and the look of the tab row under it. What the tabs hold is elsewhere (overview.h, main.cpp).
// The colours come from the user's theme; only the accents (the blue of the main button, the
// green, amber and grey of a state) are this program's own, in a dark and a light set.
#pragma once
#include <QtWidgets>
#include <cmath>
#include <functional>

namespace shell {

struct Look {
    bool dark;
    QColor window, side, card, line, text, soft, softer;
    QColor accent, accentOver, link, mark, picked, over;
    QColor okBack, okText, waitBack, waitText, offBack, offText;
    QColor noteBack, noteLine, noteTitle, noteText;
    QColor badBack, badLine, badText, badMore;      // a crashed chip: the banner, the red row, the pill (crashbanner.h)
    QColor dotOn, dotWait, dotOff, dotBad;
    int base;       // the theme's text size in pixels; the other sizes are told from it
    int small() const { return qMax(10, qRound(base * 0.87)); }
};

inline QColor blend(const QColor &a, const QColor &b, double t)
{
    return QColor(qRound(a.red() + (b.red() - a.red()) * t), qRound(a.green() + (b.green() - a.green()) * t), qRound(a.blue() + (b.blue() - a.blue()) * t));
}

inline Look look()
{
    const QPalette p = QApplication::palette();
    Look l;
    l.window = p.color(QPalette::Window);
    l.text = p.color(QPalette::WindowText);
    l.dark = l.window.lightness() < 128;
    l.side = l.dark ? blend(l.window, Qt::white, 0.03) : blend(l.window, Qt::black, 0.04);
    l.card = l.dark ? blend(l.window, Qt::white, 0.05) : blend(l.window, Qt::white, 0.75);
    l.line = blend(l.window, l.text, l.dark ? 0.16 : 0.20);
    l.soft = blend(l.text, l.window, 0.22);
    l.softer = blend(l.text, l.window, 0.36);
    l.accent = QColor(0x2f, 0x6f, 0xd0);
    l.accentOver = QColor(0x3d, 0x7f, 0xe0);
    l.link = l.dark ? QColor(0x7d, 0xb8, 0xff) : QColor(0x1d, 0x58, 0xb0);
    l.mark = l.dark ? QColor(0x5a, 0xa9, 0xff) : l.accent;
    l.picked = l.dark ? blend(l.window, QColor(0x3a, 0x6d, 0xb5), 0.38) : blend(l.window, l.accent, 0.20);
    l.over = blend(l.side, l.text, 0.06);
    l.okBack = l.dark ? QColor(0x17, 0x32, 0x24) : QColor(0xd7, 0xf0, 0xe0);
    l.okText = l.dark ? QColor(0x7f, 0xe0, 0xa4) : QColor(0x14, 0x5a, 0x34);
    l.waitBack = l.dark ? QColor(0x3a, 0x2f, 0x16) : QColor(0xfa, 0xe9, 0xc4);
    l.waitText = l.dark ? QColor(0xf4, 0xc5, 0x73) : QColor(0x6e, 0x49, 0x00);
    l.offBack = l.dark ? blend(l.window, Qt::white, 0.09) : blend(l.window, Qt::black, 0.09);
    l.offText = l.soft;
    l.noteBack = l.dark ? QColor(0x2b, 0x24, 0x16) : QColor(0xfd, 0xf3, 0xda);
    l.noteLine = l.dark ? QColor(0x6b, 0x54, 0x20) : QColor(0xe0, 0xc0, 0x74);
    l.noteTitle = l.waitText;
    l.noteText = l.dark ? QColor(0xd9, 0xc9, 0xa3) : QColor(0x57, 0x45, 0x18);
    l.dotOn = l.dark ? QColor(0x5f, 0xd0, 0x8a) : QColor(0x2a, 0xa3, 0x5e);
    l.dotWait = l.dark ? QColor(0xf0, 0xb4, 0x5a) : QColor(0xd8, 0x92, 0x22);
    l.dotOff = l.dark ? QColor(0x5b, 0x64, 0x72) : QColor(0x9a, 0xa1, 0xab);
    // (the reds chips.h has used for a chip Klipper shut down)
    l.badBack = l.dark ? QColor(0x3a, 0x1c, 0x1c) : QColor(0xfd, 0xe3, 0xe3);
    l.badLine = l.dark ? QColor(0x7a, 0x34, 0x34) : QColor(0xe8, 0xa0, 0xa0);
    l.badText = l.dark ? QColor(0xff, 0x9a, 0x9a) : QColor(0xa1, 0x20, 0x20);
    l.badMore = l.dark ? QColor(0xe8, 0xc3, 0xc3) : QColor(0x6b, 0x22, 0x22);
    l.dotBad = l.dark ? QColor(0xef, 0x6f, 0x6f) : QColor(0xc5, 0x30, 0x30);
    l.base = QFontInfo(QApplication::font()).pixelSize();
    return l;
}

// The style sheet of this frame's own buttons, fields and boxes. Every rule names a property
// or an object name of ours, so the pages inside the tabs keep the theme's look.
inline QString sheet(const Look &l)
{
    QString s = QStringLiteral(
        "QPushButton[shell=\"main\"] { background: %1; color: white; border: 0; border-radius: 6px; padding: 0 18px; min-height: 36px; font-weight: 500; }"
        "QPushButton[shell=\"main\"]:hover, QPushButton[shell=\"main\"]:focus { background: %2; }"
        "QPushButton[shell=\"main\"]:disabled { background: %3; color: %4; }"
        "QPushButton[shell=\"plain\"], QToolButton[shell=\"plain\"] { background: transparent; color: %5; border: 1px solid %6; border-radius: 6px; padding: 0 14px; min-height: 34px; }"
        "QPushButton[shell=\"plain\"]:hover, QToolButton[shell=\"plain\"]:hover, QPushButton[shell=\"plain\"]:focus, QToolButton[shell=\"plain\"]:focus { border-color: %7; }"
        "QPushButton[shell=\"plain\"]:disabled { color: %4; border-color: %3; }"
        "QToolButton[shell=\"plain\"]::menu-indicator { image: none; }"
        "QPushButton[shell=\"small\"] { background: transparent; color: %8; border: 1px solid %3; border-radius: 6px; padding: 0 10px; min-height: 26px; }"
        "QPushButton[shell=\"small\"]:hover, QPushButton[shell=\"small\"]:focus { border-color: %7; }"
        "QPushButton[shell=\"link\"] { background: transparent; color: %8; border: 0; padding: 6px 0 0 0; text-align: left; font-weight: 500; }"
        "QPushButton[shell=\"link\"]:hover, QPushButton[shell=\"link\"]:focus { text-decoration: underline; }"
        "QPushButton[shell=\"notelink\"] { background: transparent; color: %9; border: 0; padding: 6px 0; font-weight: 500; }"
        "QPushButton[shell=\"notelink\"]:hover, QPushButton[shell=\"notelink\"]:focus { text-decoration: underline; }")
        .arg(l.accent.name(), l.accentOver.name(), l.line.name(), l.softer.name(), l.text.name(), blend(l.line, l.text, 0.25).name(), l.mark.name(), l.link.name(), l.noteTitle.name());
    s += QStringLiteral(
        "QToolButton[shell=\"chip\"] { background: transparent; color: %9; border: 1px solid %8; border-radius: 13px; padding: 0 11px; min-height: 26px; }"
        "QToolButton[shell=\"chip\"]:hover, QToolButton[shell=\"chip\"]:focus { border-color: %4; }"
        "QToolButton[shell=\"chip\"]::menu-indicator { image: none; }"
        "QToolButton[shell=\"chip\"]:checked { background: %10; color: %2; border-color: %4; }"
        "QLineEdit[shell=\"find\"] { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 0 8px; min-height: 32px; }"
        "QLineEdit[shell=\"find\"]:focus { border-color: %4; }"
        "QFrame#shellCard { background: %5; border: 1px solid %3; border-radius: 8px; }"
        "QFrame#shellNote { background: %6; border: 1px solid %7; border-radius: 8px; }")
        .arg(l.window.name(), l.text.name(), l.line.name(), l.mark.name(), l.card.name(), l.noteBack.name(), l.noteLine.name(),
             blend(l.line, l.text, 0.25).name(), l.soft.name(), l.picked.name());
    // the same note in red: a chip crashed (overview.h, the Logs tab's note); its links and buttons in red too
    s += QStringLiteral(
        "QFrame#shellBad { background: %1; border: 1px solid %2; border-radius: 8px; }"
        "QFrame#shellBad QPushButton[shell=\"notelink\"] { color: %3; }"
        "QPushButton[shell=\"bad\"] { background: transparent; color: %4; border: 1px solid %2; border-radius: 6px; padding: 0 11px; min-height: 28px; }"
        "QPushButton[shell=\"bad\"]:hover, QPushButton[shell=\"bad\"]:focus { border-color: %3; }")
        .arg(l.badBack.name(), l.badLine.name(), l.badText.name(), l.text.name());
    return s;
}

// A label of one line that is cut with "…" where it does not fit; the whole text is its tip then
class OneLine : public QWidget
{
public:
    explicit OneLine(const QString &text = QString()) : words(text) { setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed); }
    void setText(const QString &t)
    {
        if (t == words)
            return;
        words = t;
        updateGeometry();
        update();
    }
    QString text() const { return words; }
    void setColor(const QColor &c) { color = c; update(); }
    QColor colour() const { return color; }     // (invalid: the palette's text)
    void setFixed(bool on) { fixed = on; }      // (the text's own tip is kept: the caller sets one)
    QSize sizeHint() const override { return QSize(fontMetrics().horizontalAdvance(words) + 2, fontMetrics().height() + 2); }
    QSize minimumSizeHint() const override { return QSize(20, fontMetrics().height() + 2); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setPen(color.isValid() ? color : palette().color(QPalette::WindowText));
        const QString shown = fontMetrics().elidedText(words, Qt::ElideRight, width());
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, shown);
        if (!fixed)
            setToolTip(shown == words ? QString() : words);
    }

private:
    QString words;
    QColor color;
    bool fixed = false;
};

// What a printer is doing, in the words the list, the header and the Overview all use
struct State {
    enum Kind { Off, Wait, On, Trouble } kind = Off;      // Trouble: it runs, but a chip of it crashed
    QString pill;           // "Running · ready"
    QString words;          // the list row's: "ready", "printing 42 %"
    QString now, more;      // the Overview's Now card
    QString speed;          // "Runs at 40 % of real speed (probing)", or nothing
    QString wait, waitMore; // the banner's, while it waits for something
    bool waitLog = false;   // the banner offers Klipper's log
    double progress = -1;   // of a print, 0 to 100
    QJsonObject crash;      // the current crash record (status's chip_crash: FORMAT.md), while Trouble
};

// A crashed chip's words for the list's row: "chip crashed (mcu)", "chip keeps resetting (nozzle_mcu)".
// c: a crash record, or the summary's chip_crash (both have klipper_name and kind)
inline QString crashWords(const QJsonObject &c)
{
    const QString chip = c["klipper_name"].toString(c["chip"].toString());
    const int more = c["count"].toInt(1) - 1;
    QString w = c["kind"].toString() == "loop" ? QObject::tr("chip keeps resetting (%1)").arg(chip) : QObject::tr("chip crashed (%1)").arg(chip);
    if (more > 0)
        w += more == 1 ? QObject::tr(" and 1 more") : QObject::tr(" and %1 more").arg(more);
    return w;
}

// The crash a status (or a list entry) alerts of: the core's chip_alert - the first current record whose alert
// the user has not dismissed, null when all were (crashbanner.h "Dismiss") - else, from a core or a fixture
// without it, its chip_crash. The banner, the state beside the name and the list's red row; the record itself
// (the Chips view, the logs' notes) is chip_crash and chip_crashes, dismissed or not.
inline QJsonObject crashAlert(const QJsonObject &status)
{
    return status.contains(QLatin1String("chip_alert")) ? status[QLatin1String("chip_alert")].toObject() : status[QLatin1String("chip_crash")].toObject();
}
// What a dismissal is of: this chip, this kind of crash, this time it began
inline QString crashAlertKey(const QJsonObject &c)
{
    return c.isEmpty() ? QString() : QStringLiteral("%1|%2|%3").arg(c["chip"].toString(), c["kind"].toString()).arg(c["since"].toDouble(), 0, 'f', 1);
}

// The core's words of a crash say its times in UTC ("14:02:31 UTC"): here in this computer's local time ("07:02:31")
inline QString crashLocal(const QJsonObject &c, QString words)
{
    const double t = c["since"].toDouble();
    if (t > 0) {
        const QDateTime at = QDateTime::fromMSecsSinceEpoch(qint64(t * 1000));
        words.replace(at.toUTC().toString(QStringLiteral("HH:mm:ss")) + QStringLiteral(" UTC"), at.toString(QStringLiteral("HH:mm:ss")));
    }
    return words;
}

// The time a crash was seen, in this computer's local time: "14:02:31"
inline QString crashTime(const QJsonObject &c)
{
    const double t = c["since"].toDouble();
    return t > 0 ? QDateTime::fromMSecsSinceEpoch(qint64(t * 1000)).toString(QStringLiteral("HH:mm:ss")) : QString();
}

inline QString whenShort(double unixSeconds)
{
    return unixSeconds > 0 ? QLocale().toString(QDateTime::fromSecsSinceEpoch(qint64(unixSeconds)), QLocale::ShortFormat) : QString();
}

// A heater's temperature as the printer itself shows it - the status's printer.shown: Klipper's, where
// it answers through Moonraker, else worked out from the printer's configuration ("computed") - and the
// temperature at its thermistor (the simulated sensor's own: printer.hotend, .bed, .chamber). The two
// differ where the firmware reads the thermistor through a table of its own (the SPARKX i7's bed: "60"
// is the thermistor at 71.7 C). p: the status's "printer"; key: "hotend", "bed" or "chamber". shown: the
// printer's figure, the thermistor's where the printer's is not known (0 where neither is; the host has
// one for every thermistor of a kind it knows); at: the thermistor's where it differs from the printer's
// by 1.5 C or more (Klipper's own figure also lags a heater that climbs fast), else NaN; computed: the
// printer's figure was worked out, not read from Klipper.
struct Temp {
    double shown, at;
    bool computed;
};
inline Temp temp(const QJsonObject &p, const char *key)
{
    const QJsonValue raw = p.value(QLatin1String(key)), printer = p.value(QLatin1String("shown")).toObject().value(QLatin1String(key));
    if (!printer.isDouble())
        return {raw.toDouble(), std::nan(""), false};
    const double shown = printer.toDouble(), at = raw.toDouble();
    const bool computed = p.value(QLatin1String("shown")).toObject().value(QLatin1String("from")).toString() == QLatin1String("configuration");
    return {shown, raw.isDouble() && std::fabs(at - shown) >= 1.5 ? at : std::nan(""), computed};
}
// "60 °C", or where the two differ "60 °C (71.7 °C at the thermistor)" - "(computed; ...)" where
// the printer's figure was worked out from its configuration
inline QString tempText(const QJsonObject &p, const char *key)
{
    const Temp t = temp(p, key);
    const QString shown = QObject::tr("%1 °C").arg(t.shown, 0, 'f', 0);
    if (std::isnan(t.at))
        return shown;
    return (t.computed ? QObject::tr("%1 (computed; %2 °C at the thermistor)") : QObject::tr("%1 (%2 °C at the thermistor)")).arg(shown).arg(t.at, 0, 'f', 1);
}

// status: nvm_status_json's answer; job: nvm_lan_json "status"'s (empty: not asked or no answer);
// starting: its Start was just pressed and the emulators are not up yet
inline State describe(const QJsonObject &status, const QJsonObject &job, bool starting)
{
    State st;
    const QJsonObject p = status["printer"].toObject(), svc = status["services"].toObject();
    const QString temps = p.isEmpty() ? QString() : QObject::tr("Nozzle %1 · bed %2").arg(tempText(p, "hotend"), tempText(p, "bed"));
    if (!status["running"].toBool()) {
        if (starting) {
            st.kind = State::Wait;
            st.pill = QObject::tr("Starting");
            st.words = QObject::tr("starting");
            st.now = QObject::tr("Starting up");
            st.more = QObject::tr("Starting the emulators");
        } else {
            st.pill = QObject::tr("Off");
            st.now = QObject::tr("Switched off");
            const QString last = whenShort(status["started"].toDouble());
            st.more = last.isEmpty() ? QObject::tr("Not started yet") : QObject::tr("Last started %1").arg(last);
        }
        return st;
    }
    st.kind = State::On;
    st.pill = QObject::tr("Running");
    st.words = QObject::tr("running");
    st.now = QObject::tr("Running");
    st.more = temps;
    // a chip that crashed (dead or keeps resetting) first: the printer runs, but it cannot work (crashbanner.h)
    // (not one whose alert was dismissed: crashAlert)
    const QJsonObject crash = crashAlert(status);
    if (!crash.isEmpty() && crash["over"].isNull()) {
        const bool loop = crash["kind"].toString() == "loop";
        const QString chip = crash["klipper_name"].toString(crash["chip"].toString());
        st.kind = State::Trouble;
        st.crash = crash;
        st.pill = loop ? QObject::tr("Running · chip keeps resetting") : QObject::tr("Running · chip crashed");
        st.words = crashWords(QJsonObject{{"klipper_name", chip}, {"kind", crash["kind"]}, {"count", status["chip_crashes"].toArray().size()}});
        st.now = loop ? QObject::tr("A chip keeps resetting") : QObject::tr("A chip crashed");
        st.wait = loop ? crash["title"].toString() : QObject::tr("A chip crashed: \"%1\" locked up at %2").arg(chip, crashTime(crash));
        QString words = crash["words"].toString();
        if (!words.isEmpty())
            words[0] = words[0].toUpper();
        const QString said = crash["klipper"].toObject()["message"].toString();
        st.waitMore = (words.isEmpty() ? QString() : words + QStringLiteral(". "))
                      + (said.isEmpty() ? QString() : QObject::tr("Klipper says \"%1\". ").arg(said))
                      + (loop ? QObject::tr("This continues until the chip's program or the printer's computer stops resetting it.")
                              : QObject::tr("The chip stays stopped until it is flashed again or reset."));
        return st;
    }
    const double slow = p["slow"].toDouble();
    if (slow > 1.02) {
        st.speed = QObject::tr("Runs at %1 % of real speed").arg(100 / slow, 0, 'f', 0);
        if (!p["slow_for"].toString().isEmpty())
            st.speed += QStringLiteral(" (%1)").arg(p["slow_for"].toString());
    }
    if (status["paused"].toBool()) {
        st.kind = State::Wait;
        st.pill = st.now = QObject::tr("Paused");
        st.words = QObject::tr("paused");
        return st;
    }
    const QString net = status["settings"].toObject()["network"].toString("none");
    if (net == "none")
        return st;      // (nothing to ask: what it does is on its screen)
    const double age = QDateTime::currentSecsSinceEpoch() - status["started"].toDouble();
    const QString service = svc["job"].toString();
    if (service.isEmpty()) {
        // nothing answers on its network yet
        const bool wifi = net == "wifi" || (net == "both" && status["net_via"].toString() != "ethernet");
        st.wait = QObject::tr("Waiting for the printer to answer on its network");
        if (age < 180) {
            st.kind = State::Wait;
            st.pill = QObject::tr("Starting");
            st.words = QObject::tr("starting");
            st.now = QObject::tr("Starting up");
            st.waitMore = wifi ? QObject::tr("Normal for the first few minutes after power-on. On Wi-Fi, the printer must first join \"scribbler-open\" on its own screen.")
                               : QObject::tr("Normal for the first few minutes after power-on. Nothing to do yet.");
        } else {
            st.waitMore = wifi ? QObject::tr("It uses Wi-Fi: join the network \"scribbler-open\" on the printer's screen.")
                               : QObject::tr("Started %1 minutes ago, which is longer than usual. The printer's screen may show why.").arg(int(age / 60));
        }
        return st;
    }
    const QString klippy = svc["klippy"].toString();
    // (Klipper stopped - an error or a shutdown - whatever its last job said: Moonraker keeps that job's state "standby")
    if (service == "moonraker" && klippy != "ready" && (job.isEmpty() || klippy == "error" || klippy == "shutdown")) {
        st.kind = State::Wait;
        st.waitLog = true;
        if (klippy == "error" || klippy == "shutdown") {
            st.pill = QObject::tr("Running · Klipper stopped");
            st.words = QObject::tr("Klipper stopped");
            st.now = QObject::tr("Klipper stopped");
            st.wait = klippy == "shutdown" ? QObject::tr("Klipper shut down") : QObject::tr("Klipper stopped with an error");
            st.waitMore = QObject::tr("See its log for the reason. The printer won't do anything until Klipper is restarted.");
        } else {
            st.pill = QObject::tr("Starting");
            st.words = QObject::tr("starting");
            st.now = QObject::tr("Starting up");
            st.more = QObject::tr("Linux is up; Klipper is connecting");
            st.wait = QObject::tr("Waiting for Klipper to connect to its chips");
            st.waitMore = QObject::tr("Normal at this stage. Nothing to do yet.");
        }
        return st;
    }
    if (job.isEmpty())
        return st;
    const QString js = job["state"].toString(), file = job["file"].toString();
    const double done = job["progress"].toDouble();
    auto with = [&](const QString &more) { return temps.isEmpty() ? more : more.isEmpty() ? temps : temps + QStringLiteral(" · ") + more; };
    if (js == "printing" || js == "paused") {
        const bool paused = js == "paused";
        st.pill = paused ? QObject::tr("Running · print paused") : QObject::tr("Running · printing");
        st.words = paused ? QObject::tr("print paused, %1 %").arg(done, 0, 'f', 0) : QObject::tr("printing %1 %").arg(done, 0, 'f', 0);
        st.now = (paused ? QObject::tr("Paused in %1, %2 %") : QObject::tr("Printing %1, %2 %")).arg(file.isEmpty() ? QObject::tr("a file") : file).arg(done, 0, 'f', 0);
        const double left = job["seconds_left"].toDouble();
        st.more = with(left > 0 && !paused ? QObject::tr("about %1 minutes left").arg(qMax(1.0, left / 60), 0, 'f', 0) : QString());
        st.progress = done;
    } else if (js == "failed") {
        st.pill = QObject::tr("Running · print failed");
        st.words = QObject::tr("print failed");
        st.now = file.isEmpty() ? QObject::tr("The print failed") : QObject::tr("The print of %1 failed").arg(file);
        st.more = with(job["message"].toString());
    } else {
        st.pill = QObject::tr("Running · ready");
        st.words = QObject::tr("ready");
        st.now = js == "finished" && !file.isEmpty() ? QObject::tr("Finished %1").arg(file) : QObject::tr("Ready to print");
    }
    return st;
}

// A firmware's name as short as it can be said: its version where the name has one
inline QString firmwareShort(const QString &firmware)
{
    static const QRegularExpression version(QStringLiteral("(?<![0-9.])(\\d+\\.\\d+\\.\\d+(?:\\.\\d+)?)(?![0-9])"));
    const auto m = version.match(firmware);
    if (m.hasMatch() && !firmware.contains(' '))
        return QObject::tr("firmware %1").arg(m.captured(1));
    return firmware;
}

// the pill's colours for a kind of state
inline QColor pillBack(const Look &l, State::Kind k)
{
    return k == State::On ? l.okBack : k == State::Wait ? l.waitBack : k == State::Trouble ? l.badBack : l.offBack;
}
inline QColor pillText(const Look &l, State::Kind k)
{
    return k == State::On ? l.okText : k == State::Wait ? l.waitText : k == State::Trouble ? l.badText : l.offText;
}

// ---------------------------------------------------------------------------------------------
// The list

// (NoteRole: a third line in amber, for what must not be forgotten - a boot image in place of the printer's system, a hardware update offered)
enum Role { IdRole = Qt::UserRole, OnRole, NameRole, ModelRole, WordsRole, KindRole, HeadingRole, NoteRole };

class RowPainter : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &o, const QModelIndex &i) const override
    {
        const int line = o.fontMetrics.height();
        if (i.data(HeadingRole).toBool())
            return QSize(100, line + (i.row() ? 18 : 6));
        const bool note = !i.data(NoteRole).toString().isEmpty();
        return QSize(100, qMax(48, (note ? 3 : 2) * line + 16));
    }
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override
    {
        const Look l = look();
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        QFont small = o.font;
        small.setPixelSize(l.small());
        if (i.data(HeadingRole).toBool()) {
            small.setWeight(QFont::Medium);
            p->setFont(small);
            p->setPen(l.softer);
            p->drawText(o.rect.adjusted(8, 0, -8, -4), Qt::AlignLeft | Qt::AlignBottom, i.data(NameRole).toString());
            p->restore();
            return;
        }
        const QRectF r = QRectF(o.rect).adjusted(0, 1, -4, -1);
        const bool picked = o.state & QStyle::State_Selected;
        if (picked || (o.state & QStyle::State_MouseOver)) {
            p->setPen(Qt::NoPen);
            p->setBrush(picked ? l.picked : l.over);
            p->drawRoundedRect(r, 6, 6);
        }
        if (picked && (o.state & QStyle::State_HasFocus)) {      // (the keyboard is here)
            p->setPen(QPen(l.mark, 1));
            p->setBrush(Qt::NoBrush);
            p->drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        }
        const int kind = i.data(KindRole).toInt();
        p->setPen(Qt::NoPen);
        p->setBrush(kind == State::On ? l.dotOn : kind == State::Wait ? l.dotWait : kind == State::Trouble ? l.dotBad : l.dotOff);
        p->drawEllipse(QPointF(r.left() + 13, r.center().y()), 5, 5);
        const int x = int(r.left()) + 28, w = int(r.width()) - 36;
        const int h1 = o.fontMetrics.height(), h2 = QFontMetrics(small).height();
        const QString note = i.data(NoteRole).toString();
        const int top = int(r.top() + (r.height() - h1 - h2 - 2 - (note.isEmpty() ? 0 : h2 + 2)) / 2);
        QFont name = o.font;
        name.setWeight(QFont::Medium);
        p->setFont(name);
        p->setPen(l.text);
        p->drawText(QRect(x, top, w, h1), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(name).elidedText(i.data(NameRole).toString(), Qt::ElideRight, w));
        p->setFont(small);
        p->setPen(kind == State::Trouble ? l.badText : l.softer);      // (a crashed chip: the row's words in red)
        const QString words = i.data(WordsRole).toString();
        const QString second = words.isEmpty() ? i.data(ModelRole).toString() : i.data(ModelRole).toString() + QStringLiteral(" · ") + words;
        p->drawText(QRect(x, top + h1 + 2, w, h2), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(small).elidedText(second, Qt::ElideRight, w));
        if (!note.isEmpty()) {
            p->setPen(l.waitText);
            p->drawText(QRect(x, top + h1 + h2 + 4, w, h2), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(small).elidedText(note, Qt::ElideRight, w));
        }
        p->restore();
    }
};

// The left side: the field, New, and the printers under the headings Running and Off
class PrinterSide : public QWidget
{
public:
    QLineEdit *filter;
    QListWidget *list;
    QString sortBy = QStringLiteral("name");        // "name", or "used": the one started last first
    // golden printers being made (nvm_wizard_json "jobs"): rows under "Being created", after the printers
    QJsonArray jobs;

    explicit PrinterSide(QAction *newAct)
    {
        const Look l = look();
        setAutoFillBackground(true);
        QPalette pal = palette();
        pal.setColor(QPalette::Window, l.side);
        setPalette(pal);
        setStyleSheet(sheet(l));
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(12, 14, 12, 8);
        v->setSpacing(12);
        auto *top = new QHBoxLayout;
        top->setSpacing(8);
        filter = new QLineEdit;
        filter->setProperty("shell", "find");
        filter->setPlaceholderText(tr("Find a printer"));
        filter->setAccessibleName(tr("Find a printer"));
        filter->setClearButtonEnabled(true);
        top->addWidget(filter, 1);
        auto *add = new QPushButton(tr("New"));
        add->setProperty("shell", "main");
        add->setToolTip(newAct->toolTip());
        add->setCursor(Qt::PointingHandCursor);
        connect(add, &QPushButton::clicked, newAct, &QAction::trigger);
        top->addWidget(add);
        v->addLayout(top);
        list = new QListWidget;
        list->setFrameShape(QFrame::NoFrame);
        list->setItemDelegate(new RowPainter(list));
        list->setMouseTracking(true);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        list->setAccessibleName(tr("Printers"));
        QPalette lp = list->palette();
        lp.setColor(QPalette::Base, l.side);
        list->setPalette(lp);
        list->viewport()->setAutoFillBackground(false);
        list->setMinimumWidth(190);
        // (a slim bar of its own: the theme's draws a ruled strip beside a list without a frame)
        list->verticalScrollBar()->setStyleSheet(QStringLiteral(
            "QScrollBar:vertical { background: transparent; width: 8px; margin: 0; border: 0; }"
            "QScrollBar::handle:vertical { background: %1; border-radius: 4px; min-height: 28px; }"
            "QScrollBar::handle:vertical:hover { background: %2; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }")
            .arg(blend(l.side, l.text, 0.22).name(), blend(l.side, l.text, 0.38).name()));
        v->addWidget(list, 1);
        none = new QLabel(tr("No printer matches."));
        none->setContentsMargins(8, 0, 8, 0);
        QPalette np = none->palette();
        np.setColor(QPalette::WindowText, l.softer);
        none->setPalette(np);
        none->hide();
        v->insertWidget(1, none);
        connect(filter, &QLineEdit::textChanged, this, [this] { applyFilter(); });
        // Down from the field goes into the list
        filter->installEventFilter(this);
    }

    // The printers as the core lists them, those that run (or are being started) first. Rows are
    // made again only when their order changed; the marked printer stays marked (`keep`).
    // Signals are not sent: the caller reads currentId() afterwards. Returns how many run.
    int setMachines(const QJsonArray &ms, const QString &startingId, const QString &keep)
    {
        QList<QJsonObject> on, off;
        int running = 0;
        for (const auto &v : ms) {
            const QJsonObject m = v.toObject();
            running += m["running"].toBool();
            (m["running"].toBool() || m["id"].toString() == startingId ? on : off) << m;
        }
        // each group in the order chosen: by name, or the one started last first (never started: when it was made)
        for (QList<QJsonObject> *group : {&on, &off}) {
            if (sortBy == "used")
                std::stable_sort(group->begin(), group->end(), [](const QJsonObject &a, const QJsonObject &b) {
                    return qMax(a["started"].toDouble(), a["created"].toDouble()) > qMax(b["started"].toDouble(), b["created"].toDouble());
                });
            else
                std::stable_sort(group->begin(), group->end(), [](const QJsonObject &a, const QJsonObject &b) {
                    return QString::localeAwareCompare(a["name"].toString().toLower(), b["name"].toString().toLower()) < 0;
                });
        }
        QStringList order;
        if (!on.isEmpty())
            order << QStringLiteral("#on");
        for (const QJsonObject &m : std::as_const(on))
            order << m["id"].toString();
        if (!off.isEmpty())
            order << QStringLiteral("#off");
        for (const QJsonObject &m : std::as_const(off))
            order << m["id"].toString();
        if (!jobs.isEmpty())
            order << QStringLiteral("#making");
        for (const auto &j : std::as_const(jobs))
            order << QStringLiteral("#job:") + j.toObject()["snapshot"].toString();
        QSignalBlocker block(list);
        const int at = list->verticalScrollBar()->value();
        const bool same = order == shown;
        if (!same) {
            list->clear();
            shown = order;
            for (const QString &k : std::as_const(order)) {
                auto *it = new QListWidgetItem(list);
                if (k.startsWith('#')) {
                    it->setFlags(Qt::NoItemFlags);
                    it->setData(HeadingRole, true);
                    it->setData(NameRole, k == "#on" ? tr("Running") : k == "#off" ? tr("Off") : tr("Being created"));
                } else if (k.startsWith(QStringLiteral("#job:"))) {
                    it->setFlags(Qt::NoItemFlags);      // (not a printer to mark: the wizard follows it)
                }
            }
        }
        int row = -1, first = -1, i = 0;
        bool relayout = false;
        for (const QList<QJsonObject> *group : {&on, &off}) {
            if (!group->isEmpty())
                i++;        // (its heading)
            for (const QJsonObject &m : *group) {
                QListWidgetItem *it = list->item(i);
                const QString id = m["id"].toString();
                const bool run = m["running"].toBool();
                if (!run)
                    said.remove(id);
                QPair<int, QString> told = said.value(id, {run ? int(State::On) : int(State::Off), run ? tr("running") : QString()});
                // a chip of it crashed: said by the list itself (summary's chip_crash), for every running printer;
                // once that is over, what was said of it last is no longer true either
                // (not one whose alert was dismissed: crashAlert)
                const QJsonObject crash = run ? crashAlert(m) : QJsonObject();
                if (!crash.isEmpty())
                    told = {int(State::Trouble), crashWords(crash)};
                else if (told.first == State::Trouble)
                    told = {int(State::On), tr("running")};
                set(it, IdRole, id);
                set(it, OnRole, run);
                set(it, NameRole, m["name"].toString());
                set(it, ModelRole, m["model_name"].toString());
                set(it, KindRole, group == &on && !run ? int(State::Wait) : told.first);
                set(it, WordsRole, group == &on && !run ? tr("starting") : told.second);
                // a boot image of the user's own in place of its system (the summary's boot_image)
                const QString boot = m["boot_image"].toString();
                QString note = boot.isEmpty() ? QString() : run ? tr("Started from %1").arg(boot) : tr("Starts from %1").arg(boot);
                // a hardware update offered (the summary's hw_update), unless "Not now" was said to it
                const QJsonObject upd = m["hw_update"].toObject();
                const bool offered = !upd.isEmpty() && !upd["not_now"].toBool();
                if (offered)
                    note = note.isEmpty() ? tr("Hardware update available") : tr("%1 · hardware update available").arg(note);
                relayout = relayout || it->data(NoteRole).toString().isEmpty() != note.isEmpty();       // (a row of three lines, or two)
                set(it, NoteRole, note);
                it->setData(Qt::AccessibleTextRole, QStringLiteral("%1, %2, %3").arg(m["name"].toString(), m["model_name"].toString(), !crash.isEmpty() ? crashWords(crash) : run ? tr("running") : tr("off")));
                QString tip = boot.isEmpty() ? m["name"].toString() : tr("%1\n%2, not its own system").arg(m["name"].toString(), run ? tr("Started from %1").arg(boot) : tr("Starts from %1").arg(boot));
                if (offered) {
                    tip += QStringLiteral("\n\n") + tr("Hardware update available:");
                    for (const auto &l : upd["plain"].toArray())
                        tip += QStringLiteral("\n• ") + l.toString();
                }
                it->setToolTip(tip);
                if (id == keep)
                    row = i;
                if (first < 0)
                    first = i;
                i++;
            }
        }
        if (!jobs.isEmpty())
            i++;        // (its heading)
        for (const auto &jv : std::as_const(jobs)) {
            const QJsonObject j = jv.toObject();
            QListWidgetItem *it = list->item(i++);
            const QString state = j["state"].toString();
            QString words = state == "failed" ? tr("failed at step %1").arg(j["step"].toInt()) : state == "gone" ? tr("stopped at step %1").arg(j["step"].toInt())
                                                                                              : tr("step %1 of %2").arg(j["step"].toInt()).arg(j["of"].toInt());
            if (state == "making" && j["began"].isDouble())
                words += tr(" · %1 min").arg((QDateTime::currentSecsSinceEpoch() - qint64(j["began"].toDouble())) / 60);
            set(it, IdRole, QString());
            set(it, NameRole, j["snapshot"].toString());
            set(it, ModelRole, j["recipe"].toString());
            set(it, KindRole, int(state == "making" ? State::Wait : state == "failed" ? State::Trouble : State::Off));
            set(it, WordsRole, words);
            it->setToolTip(state == "making" ? j["label"].toString() : j["error"].toString());
        }
        list->setCurrentRow(row >= 0 ? row : first);
        if (relayout && same)
            list->doItemsLayout();
        if (!same)
            list->verticalScrollBar()->setValue(at);
        block.unblock();
        applyFilter();
        return running;
    }

    QString currentId() const { return list->currentItem() ? list->currentItem()->data(IdRole).toString() : QString(); }

    // the printers that run, as the rows have them
    QStringList runningIds() const
    {
        QStringList ids;
        for (int i = 0; i < list->count(); i++)
            if (list->item(i)->data(OnRole).toBool())
                ids << list->item(i)->data(IdRole).toString();
        return ids;
    }

    // What is known of one printer beyond "running" (the marked one's: ready, printing 42 %)
    void say(const QString &id, const State &st)
    {
        if (st.kind == State::Off)
            said.remove(id);
        else
            said.insert(id, {int(st.kind), st.words});
        for (int i = 0; i < list->count(); i++)
            if (list->item(i)->data(IdRole).toString() == id && list->item(i)->data(OnRole).toBool() && st.kind != State::Off) {
                set(list->item(i), KindRole, int(st.kind));
                set(list->item(i), WordsRole, st.words);
            }
    }

    // Only the printers whose name or model has the field's text; a heading with none goes too
    void applyFilter()
    {
        const QString want = filter->text().trimmed();
        int seen = 0, printers = 0;
        QListWidgetItem *heading = nullptr;
        int under = 0;
        auto close = [&] {
            if (heading)
                heading->setHidden(!under);
        };
        for (int i = 0; i < list->count(); i++) {
            QListWidgetItem *it = list->item(i);
            if (it->data(HeadingRole).toBool()) {
                close();
                heading = it;
                under = 0;
                continue;
            }
            printers++;
            const bool hide = !want.isEmpty() && !(it->data(NameRole).toString() + ' ' + it->data(ModelRole).toString()).contains(want, Qt::CaseInsensitive);
            it->setHidden(hide);
            under += !hide;
            seen += !hide;
        }
        close();
        none->setVisible(printers > 0 && !seen);
    }

protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == filter && e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Down) {
            list->setFocus();
            return true;
        }
        return QWidget::eventFilter(o, e);
    }

private:
    static void set(QListWidgetItem *it, int role, const QVariant &v)
    {
        if (it->data(role) != v)
            it->setData(role, v);
    }
    QLabel *none;
    QStringList shown;                              // the rows as they are: "#on", ids, "#off", ids
    QHash<QString, QPair<int, QString>> said;       // say()'s, for the rows made again
};

// ---------------------------------------------------------------------------------------------
// The marked printer's header

class PrinterHeader : public QWidget
{
public:
    QMenu *menu;        // behind "···": the caller fills it

    // start: switches it on; open: its own window; off: power off
    PrinterHeader(QAction *start, QAction *open, QAction *off) : startAct(start), openAct(open), offAct(off)
    {
        const Look l = look();
        setStyleSheet(sheet(l));
        auto *h = new QHBoxLayout(this);
        h->setContentsMargins(28, 18, 28, 10);
        h->setSpacing(8);
        auto *v = new QVBoxLayout;
        v->setSpacing(6);
        name = new OneLine;
        QFont f = font();
        f.setPixelSize(qRound(l.base * 1.7));
        f.setWeight(QFont::DemiBold);
        name->setFont(f);
        v->addWidget(name);
        auto *row = new QHBoxLayout;
        row->setSpacing(10);
        pill = new QLabel;
        pill->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        row->addWidget(pill);
        sub = new OneLine;
        sub->setColor(l.softer);
        row->addWidget(sub, 1);
        v->addLayout(row);
        h->addLayout(v, 1);
        h->addSpacing(8);
        main = new QPushButton;
        main->setProperty("shell", "main");
        main->setCursor(Qt::PointingHandCursor);
        connect(main, &QPushButton::clicked, this, [this] { (on ? openAct : startAct)->trigger(); });
        h->addWidget(main, 0, Qt::AlignVCenter);
        power = new QPushButton(tr("Power off"));
        power->setProperty("shell", "plain");
        connect(power, &QPushButton::clicked, offAct, &QAction::trigger);
        h->addWidget(power, 0, Qt::AlignVCenter);
        auto *more = new QToolButton;
        more->setProperty("shell", "plain");
        more->setText(QStringLiteral("···"));
        more->setAccessibleName(tr("More actions"));
        more->setToolTip(tr("More actions"));
        more->setPopupMode(QToolButton::InstantPopup);
        menu = new QMenu(more);
        more->setMenu(menu);
        h->addWidget(more, 0, Qt::AlignVCenter);
        for (QAction *a : {startAct, openAct, offAct})
            connect(a, &QAction::changed, this, [this] { follow(); });
        follow();
    }

    // model: "K1C · firmware 1.3.3.5"; whole: the same unshortened, for the tip
    void show(const QString &title, const State &st, const QString &model, const QString &whole)
    {
        const Look l = look();
        name->setText(title);
        const QColor back = pillBack(l, st.kind), text = pillText(l, st.kind);
        const QString css = QStringLiteral("background: %1; color: %2; border-radius: 10px; padding: 3px 10px; font-size: %3px; font-weight: 600;").arg(back.name(), text.name()).arg(l.small());
        if (css != pill->styleSheet())
            pill->setStyleSheet(css);
        pill->setText(st.pill);
        pill->setVisible(!st.pill.isEmpty());
        sub->setText(model);
        sub->setFixed(true);
        sub->setToolTip(whole);
        on = st.kind != State::Off;
        follow();
    }

private:
    void follow()
    {
        main->setText(on ? tr("Open screen") : tr("Start"));
        main->setToolTip(on ? tr("Open the printer's window: its screen and controls") : tr("Switch the printer on"));
        main->setEnabled((on ? openAct : startAct)->isEnabled());
        power->setVisible(on);
        power->setEnabled(offAct->isEnabled());
    }
    QAction *startAct, *openAct, *offAct;
    OneLine *name, *sub;
    QLabel *pill;
    QPushButton *main, *power;
    bool on = false;
};

// The tab row under the header: words with a line under the one in front
// (bars: the selector of the tab bars meant, e.g. "#shellTabs > QTabBar")
inline QString tabSheet(const Look &l, const QString &bars)
{
    return QStringLiteral(
        "%1::tab { background: transparent; color: %2; border: 0; border-bottom: 2px solid transparent; padding: 8px 14px; margin: 0; }"
        "%1::tab:hover { color: %3; }"
        "%1::tab:selected { color: %3; border-bottom: 2px solid %4; }"
        "%1::tab:focus { color: %3; border-bottom: 2px solid %5; }"
        "%1::tab:selected:focus { border-bottom: 2px solid %4; }")
        .arg(bars, l.soft.name(), l.text.name(), l.mark.name(), l.line.name());
}

inline void styleTabs(QTabWidget *tabs)
{
    const Look l = look();
    tabs->setObjectName(QStringLiteral("shellTabs"));
    tabs->setDocumentMode(true);
    tabs->setStyleSheet(QStringLiteral("#shellTabs::tab-bar { left: 20px; } #shellTabs::pane { border: 0; border-top: 1px solid %1; }").arg(l.line.name())
                        + tabSheet(l, QStringLiteral("#shellTabs > QTabBar")));
}

// A round toggle for an action that is on or off (a panel shown, a layout in force)
inline QToolButton *chip(QAction *a)
{
    auto *b = new QToolButton;
    b->setDefaultAction(a);
    b->setProperty("shell", "chip");
    b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    return b;
}

// A row of round buttons, one for each action, in one line: those the row is too narrow for
// are in a menu under a last button
class ChipRow : public QWidget
{
public:
    QMenu *more;
    std::function<void(QAction *, const QPoint &)> onContext;      // a right click on a button: its action, where

    ChipRow()
    {
        more = new QMenu(this);
        more->setToolTipsVisible(true);
        moreButton = new QToolButton(this);
        moreButton->setProperty("shell", "chip");
        moreButton->setText(tr("More"));
        moreButton->setToolTip(tr("Actions that don't fit here"));
        moreButton->setPopupMode(QToolButton::InstantPopup);
        moreButton->setMenu(more);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    }

    void setActions(const QList<QAction *> &actions)
    {
        for (QToolButton *b : std::as_const(chips)) {
            b->hide();
            b->deleteLater();
        }
        chips.clear();
        for (QAction *a : actions) {
            QToolButton *b = chip(a);
            b->setParent(this);
            b->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(b, &QWidget::customContextMenuRequested, this, [this, a, b](const QPoint &at) {
                if (onContext)
                    onContext(a, b->mapToGlobal(at));
            });
            chips << b;
        }
        updateGeometry();
        place();
    }

    QSize sizeHint() const override
    {
        int w = 0, h = moreButton->sizeHint().height();
        for (const QToolButton *b : chips) {
            w += b->sizeHint().width() + (w ? gap : 0);
            h = qMax(h, b->sizeHint().height());
        }
        return {w, h + 8};
    }
    QSize minimumSizeHint() const override
    {
        // (room for the widest one and the button of the rest)
        int w = 0;
        for (const QToolButton *b : chips)
            w = qMax(w, b->sizeHint().width());
        return {w + gap + moreButton->sizeHint().width(), moreButton->sizeHint().height() + 8};
    }

protected:
    void resizeEvent(QResizeEvent *) override { place(); }

private:
    void place()
    {
        more->clear();
        const bool all = sizeHint().width() <= width();
        const int room = all ? width() : width() - moreButton->sizeHint().width() - gap;
        // (the one that is in force among several is always in the row: room is kept for it)
        int kept = 0;
        if (!all)
            for (QToolButton *b : std::as_const(chips))
                if (QAction *a = b->defaultAction(); a->isChecked() && a->actionGroup())
                    kept = b->sizeHint().width() + gap;
        int x = 0;
        bool full = false;
        for (QToolButton *b : std::as_const(chips)) {
            const QSize s = b->sizeHint();
            const bool mine = kept && b->defaultAction()->isChecked();
            if (mine)
                kept = 0;
            full = full || x + s.width() + kept > room;
            const bool over = full && !mine;
            b->setVisible(!over);
            if (over) {
                more->addAction(b->defaultAction());
                continue;
            }
            b->setGeometry(x, (height() - s.height()) / 2, s.width(), s.height());
            x += s.width() + gap;
        }
        moreButton->setVisible(!more->isEmpty());
        const QSize s = moreButton->sizeHint();
        moreButton->setGeometry(x, (height() - s.height()) / 2, s.width(), s.height());
    }

    enum { gap = 6 };
    QList<QToolButton *> chips;
    QToolButton *moreButton;
};

// A page of the older kind as a tab: inside the frame's margins; with `scroll`, a page too high
// for the window scrolls rather than make the window higher than the screen
inline QWidget *framed(QWidget *page, bool scroll = false)
{
    auto *box = new QWidget;
    auto *l = new QVBoxLayout(box);
    l->setContentsMargins(22, 12, 22, 12);
    if (scroll) {
        auto *area = new QScrollArea;
        area->setWidgetResizable(true);
        area->setFrameShape(QFrame::NoFrame);
        area->setWidget(page);
        l->addWidget(area);
    } else {
        l->addWidget(page);
    }
    box->setProperty("shellInner", QVariant::fromValue<QWidget *>(page));
    return box;
}

// the page framed() was given (or the tab itself)
inline QWidget *inner(QWidget *tab)
{
    QWidget *page = tab ? tab->property("shellInner").value<QWidget *>() : nullptr;
    return page ? page : tab;
}

} // namespace shell
