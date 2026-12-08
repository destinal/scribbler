// Klipper's console in the printer's window, as Mainsail's shows it: what Klipper said (echo and
// "//" lines, RESPOND output, "!!" errors in red) and what it was told, from Moonraker's
// gcode_store, and a line to give it a command (nvm_klipper_messages_json). Where Moonraker does
// not answer (Creality's own LAN protocol only: the stock K1 family; or not yet: a slow start)
// there is no store: there Klipper's output comes live from its own API socket through our adb (a
// printer made with adb=), or from its log, and the commands sent from this window are shown here
// as they go. Once Moonraker answers, its store again.
// While a chip of the printer has crashed (the run's crash record), Klipper's words for it ("Lost
// communication with MCU 'mcu'", "Unable to connect") get scribbler's line under them, in its own
// look (nvm_crash_json "annotate": the core decides which lines). Drawn here only; Klipper's log
// and Moonraker's store are never changed. A fault set, fired or cleared (faults.h) gets scribbler's
// line in amber at the time the window saw it.
#pragma once
#include "widgets.h"
#include "shell.h"

class KlipperLog : public QWidget
{
public:
    std::function<void(const QString &)> onShowChips, onReport;      // an annotation's links: the chip; the report's path

    explicit KlipperLog(const QString &printer, QWidget *parent = nullptr) : QWidget(parent), id(printer)
    {
        auto *l = new QVBoxLayout(this);
        l->setContentsMargins(4, 4, 4, 4);
        text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setMaximumBlockCount(4500);       // the oldest lines go (3000 messages, and notes under some)
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        text->viewport()->installEventFilter(this);     // (an annotation's links)
        text->viewport()->setMouseTracking(true);
        l->addWidget(text, 1);
        auto *row = new QHBoxLayout;
        line = new QLineEdit;
        line->setPlaceholderText(tr("G-code for Klipper: G28, M115, STATUS …"));
        row->addWidget(line, 1);
        auto *clear = new QPushButton(tr("Clear"));
        row->addWidget(clear);
        l->addLayout(row);
        note = new QLabel;
        note->setWordWrap(true);
        l->addWidget(note);
        connect(clear, &QPushButton::clicked, this, [this] {
            text->clear();
            entries.clear();
            notes = QJsonArray();
        });
        connect(line, &QLineEdit::returnPressed, this, [this] {
            const QString c = line->text().trimmed();
            if (c.isEmpty())
                return;
            line->clear();
            send(c);
        });
        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { fetch(); });
        setActive(false);
    }

    // The printer runs and is on a network: ask Moonraker every second or two while the window
    // is shown; else nothing at all.
    void setActive(bool on)
    {
        if (on == active)
            return;
        active = on;
        line->setEnabled(on);
        if (on) {
            timer->start(1500);
            fetch();
        } else {
            timer->stop();
            note->setText(tr("Klipper's messages appear here while the printer is running on a network."));
        }
    }

    // Whether a chip of the printer has a current crash record: then Klipper's lines are annotated
    void setCrash(bool on)
    {
        if (on == crashed)
            return;
        crashed = on;
        if (on) {
            annotate();
        } else if (!notes.isEmpty()) {
            notes = QJsonArray();
            redraw();
        }
    }

    // A command sent from elsewhere in the window (the Machine panel's Command line), and its answer.
    void sent(const QString &command, const QJsonObject &answer)
    {
        if (!fromStore)         // (Moonraker's store has the command and Klipper's answer itself)
            add(QDateTime::currentDateTime(), "command", command);
        if (!answer["ok"].toBool() && !fromStore)
            add(QDateTime::currentDateTime(), "response", "!! " + answer["error"].toString());
        if (answer["ok"].toBool() && !fromStore) {
            for (const auto &a : answer["answer"].toArray())
                add(QDateTime::currentDateTime(), "response", a.toString());
        }
        fetchSoon();
    }

    // scribbler's own line (a fault set, fired, cleared): amber, among Klipper's, here only
    void scribblerLine(const QString &words) { add(QDateTime::currentDateTime(), "scribbler", words); }

private:
    void send(const QString &c)
    {
        QByteArray i = id.toUtf8(), g = c.toUtf8();
        if (!fromStore)
            add(QDateTime::currentDateTime(), "command", c);
        async(this, [i, g] { return take(nvm_gcode_json(i.constData(), g.constData())); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool() && !fromStore)
                add(QDateTime::currentDateTime(), "response", "!! " + r["error"].toString());
            fetchSoon();
        });
        fetchSoon();
    }
    void fetchSoon() { QTimer::singleShot(300, this, [this] { fetch(); }); }
    void fetch()
    {
        if (!active || asking || !window()->isVisible())
            return;
        asking = true;
        QByteArray i = id.toUtf8();
        const double since = last;
        async(this, [i, since] { return take(nvm_klipper_messages_json(i.constData(), since)); }, [this](const QJsonObject &r) {
            asking = false;
            if (!r["ok"].toBool()) {
                fromStore = false;
                note->setText(r["error"].toString());
                timer->setInterval(5000);       // (not up yet, or never: ask seldom)
                return;
            }
            const QString v = r["via"].toString();
            if (v != via) {
                // another way, another clock: from its start (Klipper's socket and its log, both through
                // our adb, are this computer's clock: their lines are not given again)
                if (v == "moonraker" || via == "moonraker")
                    last = 0;
                // said in the text too, where lines of the other way stand above (the socket's first line
                // says "Moonraker does not answer ... from now on": no longer so once it does)
                if (!via.isEmpty() && v != "adb")       // (the socket's way says its own line)
                    add(QDateTime::currentDateTime(), "note", v == "moonraker" ? tr("// Moonraker is responding now: from here on, its copy of Klipper's console (earlier messages it kept are shown again)")
                                                                              : tr("// from here on: Klipper's log, followed over adb"));
                via = v;
                note->setText(v == "moonraker" ? tr("From Moonraker's copy of Klipper's console")
                              : v == "adb" ? tr("Live from Klipper's socket over adb (Moonraker is not responding)")
                                           : tr("Klipper's log, followed over adb"));
            }
            fromStore = v == "moonraker";
            timer->setInterval(1500);
            for (const auto &v : r["messages"].toArray()) {
                const QJsonObject m = v.toObject();
                const double t = m["time"].toDouble();
                if (t <= last)
                    continue;
                last = t;
                add(QDateTime::fromMSecsSinceEpoch(qint64(t * 1000)), m["type"].toString(), m["message"].toString(), m["error"].toBool());
            }
        });
    }
    struct Entry {
        QDateTime when;
        QString type, message;
        bool error;
    };

    // one message, kept (for the annotations) and shown
    void add(const QDateTime &when, const QString &type, const QString &message, bool error = false)
    {
        entries.append({when, type, message, error});
        if (entries.size() > 3000) {
            entries.removeFirst();
            if (!notes.isEmpty())
                notes.removeFirst();
        }
        QScrollBar *bar = text->verticalScrollBar();
        const bool atEnd = bar->value() >= bar->maximum() - 4;
        draw(entries.last());
        if (atEnd)
            bar->setValue(bar->maximum());
        if (crashed)
            annotateSoon();
    }

    // The core's notes for the lines shown (one per line, null for most); drawn again where they changed
    void annotateSoon()
    {
        if (!annotateDue) {
            annotateDue = true;
            QTimer::singleShot(200, this, [this] {
                annotateDue = false;
                annotate();
            });
        }
    }
    void annotate()
    {
        if (annotating || entries.isEmpty())
            return;
        annotating = true;
        QJsonArray lines;
        for (const Entry &e : std::as_const(entries))
            lines.append(QJsonObject{{"text", e.message}, {"time", double(e.when.toMSecsSinceEpoch()) / 1000.0}});
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "annotate"}, {"lines", lines}}).toJson(QJsonDocument::Compact);
        const qsizetype asked = entries.size();
        async(this, [i, j] { return take(nvm_crash_json(i.constData(), j.constData())); }, [this, asked](const QJsonObject &r) {
            annotating = false;
            if (!crashed || asked != entries.size())
                return annotateSoon();      // (more came meanwhile: asked again)
            const QJsonArray got = r["ok"].toBool() ? r["notes"].toArray() : QJsonArray();
            if (got == notes)
                return;
            notes = got;
            redraw();
        });
    }

    // everything again, with the notes under their lines
    void redraw()
    {
        QScrollBar *bar = text->verticalScrollBar();
        const bool atEnd = bar->value() >= bar->maximum() - 4;
        const int at = bar->value();
        text->clear();
        for (qsizetype n = 0; n < entries.size(); n++) {
            draw(entries[n]);
            const QJsonObject note = n < notes.size() ? notes[n].toObject() : QJsonObject();
            if (!note.isEmpty())
                drawNote(note);
        }
        bar->setValue(atEnd ? bar->maximum() : at);
    }

    // scribbler's line under one of Klipper's: its own look, with the chip and the report as links
    void drawNote(const QJsonObject &note)
    {
        const shell::Look l = shell::look();
        const bool dark = text->palette().color(QPalette::Base).lightness() < 128;
        const QString words = shell::crashLocal(note, note["first"].toBool(true) ? note["text"].toString() : note["again"].toString(note["text"].toString()));
        const QString link = dark ? QStringLiteral("#7db8ff") : QStringLiteral("#1d58b0");
        QString html = QStringLiteral("<span style=\"background-color:%1; color:%2; font-family:sans-serif;\">&nbsp;<b style=\"color:%3\">▍</b> scribbler: %4&nbsp;</span>")
                           .arg(dark ? "#2a1a1d" : "#fbe7e7", dark ? "#f1c4c4" : "#6b2222", l.dotBad.name(), words.toHtmlEscaped());
        html += QStringLiteral(" &nbsp;<a href=\"chips:%1\" style=\"color:%2\">%3</a>").arg(note["chip"].toString().toHtmlEscaped(), link, tr("Show chips"));
        if (!note["report"].toString().isEmpty())
            html += QStringLiteral(" &nbsp;<a href=\"report:%1\" style=\"color:%2\">%3</a>").arg(note["report"].toString().toHtmlEscaped(), link, tr("Crash report"));
        text->appendHtml(html);
    }

    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == text->viewport() && (e->type() == QEvent::MouseButtonRelease || e->type() == QEvent::MouseMove)) {
            const QString a = text->anchorAt(static_cast<QMouseEvent *>(e)->position().toPoint());
            if (e->type() == QEvent::MouseMove) {
                text->viewport()->setCursor(a.isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
            } else if (a.startsWith(QLatin1String("chips:")) && onShowChips) {
                onShowChips(a.mid(6));
                return true;
            } else if (a.startsWith(QLatin1String("report:")) && onReport) {
                onReport(a.mid(7));
                return true;
            }
        }
        return QWidget::eventFilter(o, e);
    }

    // one message: commands after "> " in blue, Klipper's errors in red, the rest as it came
    void draw(const Entry &en)
    {
        const QDateTime &when = en.when;
        const QString &type = en.type, &message = en.message;
        const bool error = en.error || message.startsWith("!!");
        // (light or dark as the field is now: readable in both, 4.5:1 and more)
        const bool dark = text->palette().color(QPalette::Base).lightness() < 128;
        if (type == QLatin1String("scribbler")) {
            const shell::Look l = shell::look();
            text->appendHtml(QStringLiteral("<span style=\"color:%1\">%2</span> <span style=\"background-color:%3; color:%4; font-family:sans-serif;\">&nbsp;<b style=\"color:%5\">▍</b> scribbler: %6&nbsp;</span>")
                                 .arg(dark ? "#8a919d" : "#646c77", when.toString("HH:mm:ss"), l.waitBack.name(), l.waitText.name(), l.dotWait.name(), message.toHtmlEscaped()));
            return;
        }
        const QString colour = type == "command" ? (dark ? "#5fa8ff" : "#1d58b0") : error ? (dark ? "#ff6b6b" : "#c62828") : QString();
        // (web interfaces render a message's own little HTML, as AFC's "<span class=success--text>": here its text)
        QString plain = message;
        plain.remove(QRegularExpression("</?(span|b|i|a|strong|em)\\b[^>]*>"));
        QString body = plain.toHtmlEscaped().replace('\n', "<br>");
        if (type == "command")
            body = "&gt; " + body;
        if (!colour.isEmpty())
            body = QStringLiteral("<span style=\"color:%1;%2\">%3</span>").arg(colour, error ? "font-weight:bold" : "", body);
        text->appendHtml(QStringLiteral("<span style=\"color:%1\">%2</span> %3").arg(dark ? "#8a919d" : "#646c77", when.toString("HH:mm:ss"), body));
    }

    QString id;
    QPlainTextEdit *text;
    QLineEdit *line;
    QLabel *note;
    QTimer *timer;
    bool active = true, asking = false, fromStore = false;
    QList<Entry> entries;       // the messages shown, oldest first (as many as the text keeps)
    QJsonArray notes;           // the core's annotation for each (null for most); empty without a crash
    bool crashed = false, annotating = false, annotateDue = false;
    double last = 0;        // the time of the last message shown (Moonraker's, or this computer's on the adb way)
    QString via;            // which way they come: moonraker, adb, log
};
