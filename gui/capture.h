// The printer window's Logic analyzer pane (View > Views, Machine > Logic analyzer): scribbler's
// virtual logic analyzer (host/core capture.rs, `scribbler capture`). Record / Stop with the groups
// of signals chosen (or a ring that keeps the last seconds and is saved when Klipper shuts down or a
// chip crashes), Mark, the captures made, and a timeline of the one chosen: per chip Klipper's
// messages each way (decoded), its line's bytes, its pins as waves, the drivers' datagrams and the
// converter readings, and the marks - each track saying how it was taken (edge, byte, transaction,
// value). Wheel: zoom about the pointer; drag: move; double click: all of it; a click on a message:
// its text below. "Open in PulseView" opens the capture's .sr there (the Klipper decoder can be
// installed from here); else the folder. The timeline is read through nvm_capture_window_json: the
// stretch shown at the view's width, so a long capture costs no more than a short one to draw.
#pragma once
#include "widgets.h"

namespace capview {

// the timeline's colours: on a dark ground, or a light one in a light set (the traces a shade darker there)
inline bool light() { return QApplication::palette().color(QPalette::Window).lightness() >= 128; }
inline QColor ground() { return light() ? QColor(0xfb, 0xfb, 0xfc) : QColor(0x12, 0x14, 0x18); }
inline QColor ink() { return light() ? QColor(0x1b, 0x1f, 0x26) : QColor(0xd8, 0xdc, 0xe0); }
inline QColor faint() { return light() ? QColor(0x6b, 0x73, 0x7e) : QColor(0x80, 0x88, 0x90); }
inline QColor toChip() { return light() ? QColor(0x1f, 0x74, 0xb8) : QColor(0x3a, 0x9b, 0xe0); }       // (the vibration pane's Y blue)
inline QColor fromChip() { return light() ? QColor(0xb0, 0x62, 0x12) : QColor(0xd0, 0x80, 0x2c); }     // (its X orange)
inline QColor wire() { return light() ? QColor(0x2a, 0x8a, 0x3a) : QColor(0x6c, 0xc0, 0x6c); }
inline QColor markColor() { return light() ? QColor(0xc0, 0x30, 0x70) : QColor(0xe0, 0x50, 0x90); }
inline QColor labelGround() { return light() ? QColor(0xee, 0xf0, 0xf3) : ground().lighter(130); }
// a message's box: its colour faded into the ground
inline QColor boxFill(const QColor &c) { return light() ? QColor((c.red() + 6 * 0xfb) / 7, (c.green() + 6 * 0xfb) / 7, (c.blue() + 6 * 0xfc) / 7) : c.darker(220); }

// "1.234 567 s", "12.5 ms", "300 us", "40 ns": a time or a span as a person reads it
inline QString timeText(double ns)
{
    const double a = qAbs(ns);
    if (a >= 1e9)
        return QString::number(ns / 1e9, 'f', a >= 1e10 ? 3 : 6) + " s";
    if (a >= 1e6)
        return QString::number(ns / 1e6, 'f', 3) + " ms";
    if (a >= 1e3)
        return QString::number(ns / 1e3, 'f', 2) + " µs";
    return QString::number(ns, 'f', 0) + " ns";
}

// The tracks of one capture over [from, to] ns since its start.
class Timeline : public QWidget
{
public:
    std::function<void(const QString &)> onSay;     // the message clicked, the reading under the cursor

    Timeline()
    {
        setMouseTracking(true);
        setMinimumSize(420, 160);
        setFocusPolicy(Qt::StrongFocus);
        later.setSingleShot(true);
        later.setInterval(40);
        QObject::connect(&later, &QTimer::timeout, this, [this] { fetch(); });
    }

    void open(const QString &capture)
    {
        dir = capture;
        win = QJsonObject();
        from = 0, to = 0, tEnd = 0;
        fetch();
    }
    QString folder() const { return dir; }
    double start() const { return from; }
    double end() const { return to; }
    void show(double a, double b)
    {
        if (b <= a)
            return;
        from = qMax(0.0, a), to = b;
        later.start();
        update();
    }
    void all()
    {
        from = 0, to = 0;
        fetch();
    }
    // the first message from the cursor on (or from the start) that has `text` in it: in the middle
    bool find(const QString &text)
    {
        if (text.isEmpty() || dir.isEmpty())
            return false;
        const QJsonObject w = take(nvm_capture_window_json(dir.toUtf8().constData(), qint64(cursorAt > 0 ? cursorAt + 1 : 0), 0, 1));
        // (one bucket: the messages from there to the end, at most the FFI's count)
        for (const QJsonValue v : w["messages"].toArray()) {
            const QJsonArray m = v.toArray();
            if (m[3].toString().contains(text, Qt::CaseInsensitive)) {
                const double t = m[0].toDouble(), span = qMax(to - from, 2e6);
                cursorAt = t;
                show(t - span / 2, t + span / 2);
                if (onSay)
                    onSay(QString("%1  %2 %3 %4").arg(timeText(t), m[1].toString(), m[2].toString(), m[3].toString()));
                return true;
            }
        }
        return false;
    }

protected:
    void resizeEvent(QResizeEvent *) override { later.start(); }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), ground());
        p.setPen(faint());
        if (dir.isEmpty()) {
            p.drawText(rect(), Qt::AlignCenter, tr("No capture selected. Record one, or pick one above."));
            return;
        }
        if (!said.isEmpty()) {
            p.drawText(rect().adjusted(8, 8, -8, -8), Qt::AlignCenter | Qt::TextWordWrap, said);
            return;
        }
        const QFontMetrics fm(font());
        const int rowH = fm.height() + 8, top = rowH + 4;
        rows.clear();
        // the ruler
        p.setPen(faint());
        const double span = qMax(1.0, to - from);
        const double step = niceStep(span / qMax(1, plotWidth() / 110));
        for (double t = std::ceil(from / step) * step; t <= to; t += step) {
            const int x = xOf(t);
            p.drawLine(x, rowH - 4, x, height());
            p.drawText(x + 3, rowH - 6, timeText(t));
        }
        p.drawText(4, rowH - 6, tr("%1 shown").arg(timeText(span)));
        // the rows: per chip its messages each way, then its tracks
        int y = top;
        QString chip;
        const QJsonArray tracks = win["tracks"].toArray(), msgs = win["messages"].toArray();
        auto label = [&](const QString &name, const QString &how, const QColor &c) {
            p.fillRect(0, y, labelW, rowH, labelGround());
            p.setPen(c);
            p.drawText(QRect(6, y, labelW - 12, rowH), Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(name, Qt::ElideMiddle, labelW - 12 - fm.horizontalAdvance(how) - 8));
            p.setPen(faint());
            p.drawText(QRect(6, y, labelW - 12, rowH), Qt::AlignVCenter | Qt::AlignRight, how);
        };
        for (const QJsonValue tv : tracks) {
            const QJsonObject tr0 = tv.toObject();
            if (tr0["chip"].toString() != chip) {
                chip = tr0["chip"].toString();
                for (const bool fromIt : {false, true}) {     // its messages each way
                    label(fromIt ? tr("%1 messages ←").arg(chip) : tr("%1 messages →").arg(chip), "decoded", fromIt ? fromChip() : toChip());
                    p.save();
                    p.setClipRect(QRect(labelW, y, width() - labelW, rowH));
                    drawMessages(p, msgs, chip, fromIt, y, rowH);
                    p.restore();
                    rows.append({y, rowH, QJsonObject{{"messages", chip}, {"from", fromIt}}});
                    y += rowH;
                }
            }
            label(tr0["name"].toString(), tr0["how"].toString(), ink());
            p.save();
            p.setClipRect(QRect(labelW, y, width() - labelW, rowH));     // (a stretch still being read: what is known, inside its row)
            drawTrack(p, tr0, y, rowH);
            p.restore();
            rows.append({y, rowH, tr0});
            y += rowH;
            if (y > height())
                break;
        }
        // the marks
        for (const QJsonValue mv : win["marks"].toArray()) {
            const QJsonArray m = mv.toArray();
            const int x = xOf(m[0].toDouble());
            p.setPen(QPen(markColor(), 1, Qt::DashLine));
            p.drawLine(x, rowH, x, height());
            p.drawText(x + 3, rowH + fm.ascent(), m[1].toString());
        }
        // the cursor
        if (cursorAt >= from && cursorAt <= to) {
            const int x = xOf(cursorAt);
            p.setPen(QPen(ink(), 1));
            p.drawLine(x, 0, x, height());
            p.fillRect(x + 1, 0, fm.horizontalAdvance(timeText(cursorAt)) + 12, rowH - 2, ground());
            p.drawText(x + 5, rowH - 6, timeText(cursorAt));
        }
        if (busyFetching) {
            p.setPen(faint());
            p.drawText(rect().adjusted(0, 0, -6, -4), Qt::AlignRight | Qt::AlignBottom, tr("loading…"));
        }
    }

    void wheelEvent(QWheelEvent *e) override
    {
        if (to <= from)
            return;
        const double at = tOf(e->position().x()), k = e->angleDelta().y() > 0 ? 0.6 : 1 / 0.6;
        double a = at - (at - from) * k, b = at + (to - at) * k;
        if (b - a < 200)        // (at most a fifth of a microsecond across)
            return;
        show(qMax(0.0, a), qMin(qMax(tEnd, 1.0), b));
        e->accept();
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        dragX = e->position().x(), dragFrom = from, dragTo = to;
        moved = false;
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (e->buttons() & Qt::LeftButton && to > from) {
            const double dt = (e->position().x() - dragX) * (dragTo - dragFrom) / qMax(1, plotWidth());
            if (qAbs(e->position().x() - dragX) > 3)
                moved = true;
            if (moved)
                show(dragFrom - dt, dragTo - dt);
            return;
        }
        if (e->position().x() > labelW) {
            cursorAt = tOf(e->position().x());
            update();
        }
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (moved || e->position().x() <= labelW)
            return;
        cursorAt = tOf(e->position().x());
        if (onSay)
            onSay(reading(e->position()));
        update();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override { all(); }

private:
    struct Row {
        int y, h;
        QJsonObject what;
    };
    QString dir, said;
    QJsonObject win;
    double from = 0, to = 0, tEnd = 0, cursorAt = -1;
    QTimer later;
    QVector<Row> rows;
    bool busyFetching = false, again = false, moved = false;
    double dragX = 0, dragFrom = 0, dragTo = 0;
    const int labelW = 230;

    int plotWidth() const { return qMax(1, width() - labelW - 4); }
    int xOf(double t) const { return labelW + int((t - from) / qMax(1.0, to - from) * plotWidth()); }
    double tOf(double x) const { return from + (x - labelW) / plotWidth() * (to - from); }
    static double niceStep(double raw)
    {
        const double e = std::pow(10.0, std::floor(std::log10(qMax(raw, 1.0))));
        for (const double m : {1.0, 2.0, 5.0})
            if (m * e >= raw)
                return m * e;
        return 10 * e;
    }

    // the stretch shown, at the view's width (a second one waits for the first)
    void fetch()
    {
        if (dir.isEmpty())
            return;
        if (busyFetching) {
            again = true;
            return;
        }
        busyFetching = true;
        const QByteArray d = dir.toUtf8();
        const qint64 a = qint64(from), b = qint64(to);
        const quint32 n = quint32(plotWidth());
        async(this, [d, a, b, n] { return take(nvm_capture_window_json(d.constData(), a, b, n)); }, [this, d](const QJsonObject &r) {
            busyFetching = false;
            if (QString::fromUtf8(d) != dir) {      // (another capture chosen meanwhile)
                again = false;
                fetch();
                return;
            }
            if (!r["ok"].toBool()) {
                said = tr("Can't read this capture: %1").arg(r["error"].toString());
            } else {
                said.clear();
                win = r;
                tEnd = win["t_end"].toDouble();
                if (to <= from) {       // (all of it: the window said where it ends)
                    from = 0;
                    to = qMax(tEnd, 1.0);
                }
            }
            update();
            if (again) {
                again = false;
                fetch();
            }
        });
    }

    void drawMessages(QPainter &p, const QJsonArray &msgs, const QString &chip, bool fromIt, int y, int h)
    {
        const QColor c = fromIt ? fromChip() : toChip();
        const QFontMetrics fm(font());
        int lastRight = -1;
        for (const QJsonValue v : msgs) {
            const QJsonArray m = v.toArray();
            if (m[1].toString() != chip || (m[2].toString() == "<-") != fromIt)
                continue;
            const int x = xOf(m[0].toDouble());
            const QString name = m[3].toString().section(' ', 0, 0);
            const int w = fm.horizontalAdvance(name) + 6;
            if (x - w > lastRight) {        // room for its name: a box ending at its last byte
                QRect r(x - w, y + 2, w, h - 4);
                p.fillRect(r, boxFill(c));
                p.setPen(c);
                p.drawRect(r);
                p.drawText(r, Qt::AlignCenter, name);
                lastRight = x;
            } else {                        // else a tick
                p.setPen(c);
                p.drawLine(x, y + 3, x, y + h - 3);
            }
        }
    }

    void drawTrack(QPainter &p, const QJsonObject &t, int y, int h)
    {
        const QString kind = t["kind"].toString();
        const QJsonArray pts = t["points"].toArray(), busy = t["busy"].toArray();
        const int lo = y + h - 4, hi = y + 4, mid = y + h / 2;
        const QColor c = kind == "bytes" ? (t["name"].toString().contains("from") ? fromChip() : toChip()) : wire();
        // where it changes more often than a pixel shows: a band
        for (const QJsonValue bv : busy) {
            const QJsonArray b = bv.toArray();
            const int x0 = xOf(b[0].toDouble()), x1 = qMax(x0 + 1, xOf(b[1].toDouble()));
            p.fillRect(QRect(x0, hi, x1 - x0, lo - hi), QColor(c.red(), c.green(), c.blue(), 110));
        }
        p.setPen(QPen(c, 1));
        if (kind == "wire") {
            auto yOf = [&](double v) { return v >= 2 ? mid : v > 0 ? hi : lo; };
            double level = t["before"].isNull() ? -1 : t["before"].toDouble();
            int x = labelW;
            for (const QJsonValue pv : pts) {
                const QJsonArray pt = pv.toArray();
                const int nx = xOf(pt[0].toDouble());
                if (level >= 0)
                    p.drawLine(x, yOf(level), nx, yOf(level));
                if (level >= 0 && pt[1].toDouble() != level)
                    p.drawLine(nx, yOf(level), nx, yOf(pt[1].toDouble()));
                level = pt[1].toDouble();
                x = nx;
            }
            if (level >= 0) {
                const double endAt = qMin(to, tEnd);
                p.drawLine(x, yOf(level), qMax(x, xOf(endAt)), yOf(level));
            }
        } else if (kind == "bytes") {
            const QFontMetrics fm(font());
            int lastRight = -1;
            for (const QJsonValue pv : pts) {
                const QJsonArray pt = pv.toArray();
                const int x = xOf(pt[0].toDouble());
                const QString hex = QString("%1").arg(pt[1].toInt(), 2, 16, QLatin1Char('0'));
                if (x > lastRight + 2 && x + fm.horizontalAdvance(hex) < width()) {
                    p.drawText(x + 1, mid + fm.ascent() / 2 - 1, hex);
                    lastRight = x + fm.horizontalAdvance(hex);
                }
                p.drawLine(x, hi, x, lo);
            }
        } else {        // values: a step line between the least and greatest shown
            double vmin = 1e300, vmax = -1e300;
            for (const QJsonValue pv : pts) {
                const double v = pv.toArray()[1].toDouble();
                vmin = qMin(vmin, v), vmax = qMax(vmax, v);
            }
            if (!t["before"].isNull())
                vmin = qMin(vmin, t["before"].toDouble()), vmax = qMax(vmax, t["before"].toDouble());
            auto yOf = [&](double v) { return vmax > vmin ? lo - int((v - vmin) / (vmax - vmin) * (lo - hi)) : mid; };
            int x = labelW;
            double v = t["before"].isNull() ? qQNaN() : t["before"].toDouble();
            for (const QJsonValue pv : pts) {
                const QJsonArray pt = pv.toArray();
                const int nx = xOf(pt[0].toDouble());
                if (!qIsNaN(v))
                    p.drawLine(x, yOf(v), nx, yOf(v));
                p.drawLine(nx, yOf(qIsNaN(v) ? pt[1].toDouble() : v), nx, yOf(pt[1].toDouble()));
                v = pt[1].toDouble();
                x = nx;
            }
            if (!qIsNaN(v))
                p.drawLine(x, yOf(v), qMax(x, xOf(qMin(to, tEnd))), yOf(v));
        }
    }

    // what is under the pointer: a message's text, or a track's level or value at that time
    QString reading(QPointF at) const
    {
        const double t = tOf(at.x());
        for (const Row &r : rows) {
            if (at.y() < r.y || at.y() >= r.y + r.h)
                continue;
            if (r.what.contains("messages")) {
                const bool fromIt = r.what["from"].toBool();
                double best = 1e300;
                QString text;
                for (const QJsonValue v : win["messages"].toArray()) {
                    const QJsonArray m = v.toArray();
                    if (m[1].toString() != r.what["messages"].toString() || (m[2].toString() == "<-") != fromIt)
                        continue;
                    const double d = qAbs(m[0].toDouble() - t);
                    if (d < best)
                        best = d, text = QString("%1  %2 %3 %4").arg(timeText(m[0].toDouble()), m[1].toString(), m[2].toString(), m[3].toString());
                }
                return text;
            }
            double v = r.what["before"].isNull() ? qQNaN() : r.what["before"].toDouble();
            for (const QJsonValue pv : r.what["points"].toArray()) {
                if (pv.toArray()[0].toDouble() > t)
                    break;
                v = pv.toArray()[1].toDouble();
            }
            const QString kind = r.what["kind"].toString();
            QString val;
            if (qIsNaN(v))
                val = tr("not seen yet");
            else if (kind == "wire")
                val = v >= 2 ? tr("not driven") : v > 0 ? "1" : "0";
            else if (kind == "bytes")
                val = QString("0x%1").arg(int(v), 2, 16, QLatin1Char('0'));
            else if (r.what["how"].toString() == "transaction") {      // (a datagram: register * 2^32 + value)
                const double reg = std::floor(v / 4294967296.0);
                val = tr("register 0x%1, value 0x%2").arg(int(reg), 2, 16, QLatin1Char('0')).arg(qulonglong(v - reg * 4294967296.0), 8, 16, QLatin1Char('0'));
            } else
                val = QString::number(v, 'g', 12);
            return QString("%1  %2 %3: %4 (%5)").arg(timeText(t), r.what["chip"].toString(), r.what["name"].toString(), val, r.what["how"].toString());
        }
        return timeText(t);
    }
};

}   // namespace capview

// The pane: the controls above, the timeline, what was clicked below.
class CapturePane : public QWidget
{
public:
    std::function<void(bool)> onRecording;      // a capture began or ended (the menu's tick)

    explicit CapturePane(const QString &printer) : id(printer)
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(4, 4, 4, 4);
        auto *row = new QHBoxLayout;
        recordButton = new QPushButton(tr("Record"));
        recordButton->setCheckable(true);
        recordButton->setToolTip(tr("Records the selected signals of every chip, timestamped on the printer's shared clock. Stop writes the VCD, the sigrok .sr file and the decoded messages."));
        connect(recordButton, &QPushButton::clicked, this, [this](bool on) { record(on); });
        row->addWidget(recordButton);
        groupsButton = new QToolButton;
        groupsButton->setText(tr("Signals"));
        groupsButton->setPopupMode(QToolButton::InstantPopup);
        groupsButton->setMenu(new QMenu(groupsButton));
        row->addWidget(groupsButton);
        ring = new QCheckBox(tr("Ring, last"));
        ring->setToolTip(tr("Keeps only the last seconds in memory and saves them when Klipper shuts down or a chip crashes (or when you click Save the ring)"));
        row->addWidget(ring);
        ringSeconds = new QSpinBox;
        ringSeconds->setRange(1, 600);
        ringSeconds->setValue(30);
        ringSeconds->setSuffix(tr(" s"));
        row->addWidget(ringSeconds);
        saveRing = new QPushButton(tr("Save the ring"));
        saveRing->setEnabled(false);
        connect(saveRing, &QPushButton::clicked, this, [this] { run(QJsonArray{"save-ring"}, true); });
        row->addWidget(saveRing);
        markButton = new QPushButton(tr("Mark"));
        markButton->setToolTip(tr("Adds a mark with a short note at this moment in the capture"));
        markButton->setEnabled(false);
        connect(markButton, &QPushButton::clicked, this, [this] {
            bool ok = false;
            const QString t = QInputDialog::getText(this, tr("Mark"), tr("Note for this moment"), QLineEdit::Normal, QString(), &ok).trimmed();
            if (ok)
                run(QJsonArray{"mark", t.isEmpty() ? QString("mark") : t}, false);
        });
        row->addWidget(markButton);
        state = new QLabel;
        row->addWidget(state, 1);
        v->addLayout(row);

        auto *row2 = new QHBoxLayout;
        captures = new QComboBox;
        captures->setMinimumContentsLength(24);
        connect(captures, QOverload<int>::of(&QComboBox::activated), this, [this](int i) { choose(captures->itemData(i).toString()); });
        row2->addWidget(new QLabel(tr("Capture:")));
        row2->addWidget(captures, 1);
        auto *find = new QLineEdit;
        find->setPlaceholderText(tr("Find a message…"));
        find->setClearButtonEnabled(true);
        connect(find, &QLineEdit::returnPressed, this, [this, find] {
            if (!timeline->find(find->text()))
                said(tr("No message with \"%1\" after the cursor.").arg(find->text()));
        });
        row2->addWidget(find);
        auto *pulse = new QPushButton(tr("Open in PulseView"));
        pulse->setToolTip(tr("Opens the capture's .sr file in PulseView (install the Klipper decoder from More); without PulseView, opens the capture's folder"));
        connect(pulse, &QPushButton::clicked, this, [this] { openOutside(); });
        row2->addWidget(pulse);
        auto *more = new QToolButton;
        more->setText(tr("More"));
        more->setPopupMode(QToolButton::InstantPopup);
        auto *menu = new QMenu(more);
        connect(menu->addAction(tr("Open the capture's folder")), &QAction::triggered, this, [this] {
            if (!timeline->folder().isEmpty())
                QDesktopServices::openUrl(QUrl::fromLocalFile(timeline->folder()));
        });
        connect(menu->addAction(tr("Install the Klipper decoder for PulseView")), &QAction::triggered, this, [this] {
            async(this, [] { return take(nvm_capture_json("", "[\"decoder\", \"--install\"]")); }, [this](const QJsonObject &r) {
                said(r["ok"].toBool() ? tr("Decoder installed in %1. Restart PulseView to find it as \"Klipper\" (stacked on UART).").arg(QDir::toNativeSeparators(r["installed"].toString()))
                                      : r["error"].toString());
            });
        });
        more->setMenu(menu);
        row2->addWidget(more);
        v->addLayout(row2);

        timeline = new capview::Timeline;
        timeline->onSay = [this](const QString &s) { below->setText(s); };
        v->addWidget(timeline, 1);
        below = new QLabel;
        below->setTextInteractionFlags(Qt::TextSelectableByMouse);
        below->setWordWrap(true);
        below->setMinimumHeight(below->fontMetrics().height() * 2);
        v->addWidget(below);

        poll.setInterval(1500);
        connect(&poll, &QTimer::timeout, this, [this] { fetchStatus(); });
        loadSignals();
        refresh();
    }

    bool isRecording() const { return recording; }
    QString shown() const { return timeline->folder(); }

    void record(bool on)
    {
        if (asking || on == recording) {
            recordButton->setChecked(recording);
            return;
        }
        QJsonArray args{on ? "start" : "stop"};
        if (on) {
            QStringList g;
            for (QAction *a : groupsButton->menu()->actions())
                if (a->isChecked())
                    g << a->data().toString();
            args << "--signals" << (g.isEmpty() ? QString("line") : g.join(','));
            if (ring->isChecked())
                args << "--ring" << QString::number(ringSeconds->value()) << "--on" << "klipper-shutdown,chip-crash";
        }
        run(args, true);
    }

    // For pictures and tests: "capture record|stop", "capture open DIR", "capture range FROM_S TO_S", "capture find TEXT",
    // "capture click X Y" (in the timeline), "capture grab FILE.png"
    bool play(const QString &what, const QString &arg)
    {
        if (what != "capture")
            return false;
        const QString op = arg.section(' ', 0, 0), rest = arg.section(' ', 1);
        if (op == "record" || op == "stop")
            record(op == "record");
        else if (op == "open")
            choose(rest);
        else if (op == "range")
            timeline->show(rest.section(' ', 0, 0).toDouble() * 1e9, rest.section(' ', 1, 1).toDouble() * 1e9);
        else if (op == "find")
            timeline->find(rest);
        else if (op == "click") {
            const QPointF at(rest.section(' ', 0, 0).toDouble(), rest.section(' ', 1, 1).toDouble());
            QMouseEvent press(QEvent::MouseButtonPress, at, timeline->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, at, timeline->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(timeline, &press);
            QApplication::sendEvent(timeline, &release);
        } else if (op == "grab")
            grab().save(rest);
        return true;
    }

protected:
    void showEvent(QShowEvent *) override
    {
        poll.start();
        fetchStatus();
    }
    void hideEvent(QHideEvent *) override
    {
        if (!recording)
            poll.stop();
    }

private:
    QString id;
    QPushButton *recordButton, *saveRing, *markButton;
    QToolButton *groupsButton;
    QCheckBox *ring;
    QSpinBox *ringSeconds;
    QLabel *state, *below;
    QComboBox *captures;
    capview::Timeline *timeline;
    QTimer poll;
    bool recording = false, asking = false;

    void said(const QString &s) { below->setText(s); }

    // a capture in the timeline (and in the list, when it is there)
    void choose(const QString &dir)
    {
        const int at = captures->findData(dir);
        if (at >= 0)
            captures->setCurrentIndex(at);
        if (dir != timeline->folder())
            timeline->open(dir);
    }

    // the groups of signals, as the printer's hardware gives them (the defaults ticked)
    void loadSignals()
    {
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_capture_json(i.constData(), "[\"signals\"]")); }, [this](const QJsonObject &r) {
            QMenu *m = groupsButton->menu();
            m->clear();
            for (const QJsonValue gv : r["groups"].toArray()) {
                const QJsonObject g = gv.toObject();
                const QString name = g["group"].toString();
                const int pins = g["pins"].toInt();
                auto *a = m->addAction(name == "line" ? tr("line (Klipper's, both directions)") : tr("%1 (%n pin(s))", nullptr, pins).arg(name));
                a->setToolTip(g["about"].toString());
                a->setCheckable(true);
                a->setChecked(g["default"].toBool());
                a->setData(name);
                a->setEnabled(name == "line" || name == "drivers" || name == "adc" || pins > 0);
            }
            m->setToolTipsVisible(true);
        });
    }

    // the captures made, newest first; the newest shown when none is
    void refresh(const QString &show = QString())
    {
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_capture_json(i.constData(), "[\"list\"]")); }, [this, show](const QJsonObject &r) {
            const QString was = show.isEmpty() ? timeline->folder() : show;
            captures->clear();
            for (const QJsonValue cv : r["value"].toArray()) {
                const QJsonObject c = cv.toObject();
                const QString dir = c["dir"].toString();
                QString text = QFileInfo(dir).fileName();
                if (!c["saved_by"].isNull() && !c["saved_by"].toString().isEmpty())
                    text += tr(" (saved by %1)").arg(c["saved_by"].toString());
                text += QString(" – %1 KB").arg(qRound(c["event_bytes"].toDouble() / 1024));
                captures->addItem(text, dir);
            }
            if (captures->findData(was) >= 0)
                choose(was);
            else if (captures->count() && timeline->folder().isEmpty() && !recording)
                choose(captures->itemData(0).toString());
        });
    }

    void run(const QJsonArray &args, bool changes)
    {
        asking = changes;
        recordButton->setEnabled(!changes);
        const QByteArray i = id.toUtf8(), a = QJsonDocument(args).toJson(QJsonDocument::Compact);
        const QString op = args[0].toString();
        async(this, [i, a] { return take(nvm_capture_json(i.constData(), a.constData())); }, [this, op, changes](const QJsonObject &r) {
            if (changes)
                asking = false;
            recordButton->setEnabled(true);
            if (!r["ok"].toBool()) {
                said(r["error"].toString());
                fetchStatus();
                return;
            }
            const QJsonObject &v = r;     // (an object comes back as it is, with "ok")
            if (op == "start")
                said(tr("Recording %1 signals into %2").arg(v["signals"].toInt()).arg(QDir::toNativeSeparators(v["dir"].toString())));
            else if (op == "stop" || op == "save-ring") {
                const QJsonObject e = v["export"].toObject();
                said(e.isEmpty() ? tr("Stopped; nothing was saved.")
                                 : tr("Saved %1 of printer time, %2 messages: %3").arg(capview::timeText(e["duration_s"].toDouble() * 1e9)).arg(e["messages"].toObject()["messages"].toInt()).arg(QDir::toNativeSeparators(v["dir"].toString())));
                refresh(v["dir"].toString());
            } else if (op == "mark")
                said(tr("Marked: %1").arg(v["marked"].toString()));
            fetchStatus();
        });
    }

    void fetchStatus()
    {
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_capture_json(i.constData(), "[\"status\"]")); }, [this](const QJsonObject &r) {
            const QJsonObject &v = r;
            const bool on = r["ok"].toBool() && v["active"].isObject();
            qint64 events = 0, bytes = 0, waited = 0;
            for (const QJsonValue cv : v["chips"].toArray()) {
                const QJsonObject c = cv.toObject()["capture"].toObject();
                events += qint64(c["events"].toDouble()), bytes += qint64(c["bytes"].toDouble()), waited += qint64(c["waited_ns"].toDouble());
            }
            const bool ringOn = on && v["active"].toObject()["ring"].toBool();
            state->setText(!r["ok"].toBool() ? QString() : on ? tr("%1: %2 events, %3 KB%4").arg(ringOn ? tr("ring") : tr("recording")).arg(events).arg(bytes / 1024).arg(waited ? tr(", the chips waited %1 for the disk").arg(capview::timeText(double(waited))) : QString()) : tr("off"));
            if (on != recording) {
                const bool ended = recording && !on;
                recording = on;
                if (ended)
                    refresh();
                if (onRecording)
                    onRecording(on);
            }
            recordButton->setChecked(on);
            recordButton->setText(on ? tr("Stop") : tr("Record"));
            markButton->setEnabled(on);
            saveRing->setEnabled(ringOn);
            ring->setEnabled(!on), ringSeconds->setEnabled(!on), groupsButton->setEnabled(!on);
        });
    }

    void openOutside()
    {
        const QString dir = timeline->folder();
        if (dir.isEmpty())
            return;
        const QString sr = dir + "/capture.sr", pv = QStandardPaths::findExecutable("pulseview");
        if (!pv.isEmpty() && QFileInfo::exists(sr) && QProcess::startDetached(pv, {sr})) {
            said(tr("Opened in PulseView: %1").arg(QDir::toNativeSeparators(sr)));
            return;
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        said(pv.isEmpty() ? tr("PulseView isn't installed, so the capture's folder was opened instead (capture.sr opens in PulseView, capture.vcd in GTKWave).") : tr("This capture has no .sr file yet, so its folder was opened instead."));
    }
};
