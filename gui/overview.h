// The manager's Overview page for the marked printer: a note while it waits for something, and
// four boxes - what it is doing now, how to reach it, what it is, how it differs from the real
// printer. All of it is read from the printer's status (nvm_status_json) and its job.
#pragma once
#include "shell.h"

class OverviewPage : public QScrollArea
{
public:
    std::function<void()> onHardware, onDiffers, onLog;     // the links: the Hardware tab, where the tweaks are, Klipper's log
    std::function<void()> onOpen;                           // a crashed chip's note: the printer's window (with its banner)
    std::function<void(const QString &)> onReport;          // ... and its crash report (the path in the printer's folder)
    // the hardware update's note: what changes (the dialog), Update, Not now, and Undo once it is applied
    std::function<void()> onUpdateWhat, onUpdate, onUpdateLater, onUpdateUndo;

    OverviewPage()
    {
        const shell::Look l = shell::look();
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *page = new QWidget;
        page->setStyleSheet(shell::sheet(l));
        auto *v = new QVBoxLayout(page);
        v->setContentsMargins(28, 22, 28, 22);
        v->setSpacing(18);

        // the note: what it waits for
        note = new QFrame;
        note->setObjectName(QStringLiteral("shellNote"));
        auto *nl = new QHBoxLayout(note);
        nl->setContentsMargins(16, 12, 16, 12);
        nl->setSpacing(12);
        auto *nv = new QVBoxLayout;
        nv->setSpacing(4);
        noteTitle = words(QString(), l.noteTitle, QFont::DemiBold);
        noteMore = words(QString(), l.noteText);
        nv->addWidget(noteTitle);
        nv->addWidget(noteMore);
        nl->addLayout(nv, 1);
        noteLog = new QPushButton(tr("See the Klipper log"));
        noteLog->setProperty("shell", "notelink");
        noteLog->setCursor(Qt::PointingHandCursor);
        connect(noteLog, &QPushButton::clicked, this, [this] { if (onLog) onLog(); });
        nl->addWidget(noteLog, 0, Qt::AlignVCenter);
        // (a crashed chip: the note is red, with the printer's window and the crash report)
        noteOpen = new QPushButton(tr("Open screen"));
        noteReport = new QPushButton(tr("Crash report"));
        for (QPushButton *b : {noteOpen, noteReport}) {
            b->setProperty("shell", "bad");
            b->setCursor(Qt::PointingHandCursor);
            b->hide();
            nl->addWidget(b, 0, Qt::AlignVCenter);
        }
        connect(noteOpen, &QPushButton::clicked, this, [this] { if (onOpen) onOpen(); });
        connect(noteReport, &QPushButton::clicked, this, [this] { if (onReport) onReport(report); });
        note->hide();
        v->addWidget(note);

        // the hardware update: offered (what it changes, in the library's words), or applied and not started since
        upd = new QFrame;
        upd->setObjectName(QStringLiteral("shellNote"));
        auto *ul = new QHBoxLayout(upd);
        ul->setContentsMargins(16, 12, 16, 12);
        ul->setSpacing(12);
        auto *uv = new QVBoxLayout;
        uv->setSpacing(4);
        updTitle = words(QString(), l.noteTitle, QFont::DemiBold);
        updText = words(QString(), l.noteText);
        uv->addWidget(updTitle);
        uv->addWidget(updText);
        ul->addLayout(uv, 1);
        updWhat = new QPushButton(tr("What changes"));
        updLater = new QPushButton(tr("Not now"));
        updUndo = new QPushButton(tr("Undo"));
        for (QPushButton *b : {updWhat, updLater, updUndo}) {
            b->setProperty("shell", "notelink");
            b->setCursor(Qt::PointingHandCursor);
            ul->addWidget(b, 0, Qt::AlignVCenter);
        }
        updGo = new QPushButton(tr("Update"));
        updGo->setProperty("shell", "main");
        ul->addWidget(updGo, 0, Qt::AlignVCenter);
        connect(updWhat, &QPushButton::clicked, this, [this] { if (onUpdateWhat) onUpdateWhat(); });
        connect(updGo, &QPushButton::clicked, this, [this] { if (onUpdate) onUpdate(); });
        connect(updLater, &QPushButton::clicked, this, [this] { if (onUpdateLater) onUpdateLater(); });
        connect(updUndo, &QPushButton::clicked, this, [this] { if (onUpdateUndo) onUpdateUndo(); });
        upd->hide();
        v->addWidget(upd);

        grid = new QGridLayout;
        grid->setSpacing(16);
        v->addLayout(grid);
        v->addStretch(1);

        // Now
        QVBoxLayout *c = card(tr("Now"));
        now = words(QString(), l.text, QFont::DemiBold, 1.45);
        c->addWidget(now);
        nowMore = words(QString(), l.soft);
        c->addWidget(nowMore);
        bar = new QProgressBar;
        bar->setRange(0, 100);
        bar->setTextVisible(false);
        bar->setFixedHeight(6);
        bar->setStyleSheet(QStringLiteral("QProgressBar { background: %1; border: 0; border-radius: 3px; } QProgressBar::chunk { background: %2; border-radius: 3px; }").arg(l.line.name(), l.mark.name()));
        c->addWidget(bar);
        speed = words(QString(), l.softer);
        c->addWidget(speed);
        c->addStretch(1);

        // Reach it
        c = card(tr("Connect"));
        reach = new QVBoxLayout;
        reach->setSpacing(8);
        c->addLayout(reach);
        reachNote = words(QString(), l.softer);
        c->addWidget(reachNote);
        c->addStretch(1);

        // What it is
        c = card(tr("About"));
        what = new QVBoxLayout;
        what->setSpacing(8);
        c->addLayout(what);
        c->addStretch(1);
        c->addWidget(link(tr("View and edit hardware"), [this] { if (onHardware) onHardware(); }), 0, Qt::AlignLeft);

        // How it differs
        c = card(tr("How it differs from the real printer"));
        differs = new QVBoxLayout;
        differs->setSpacing(8);
        c->addLayout(differs);
        faithful = words(tr("None: every chip is emulated (running the device's actual firmware), and nothing is sped up."), l.soft);
        c->addWidget(faithful);
        c->addStretch(1);
        c->addWidget(link(tr("Change them"), [this] { if (onDiffers) onDiffers(); }), 0, Qt::AlignLeft);

        setWidget(page);
        place();
    }

    // The hardware update's note (status "hardware_file": "update", "last_update"): offered, unless "Not now" was
    // said to it; once applied, until the printer is started, with Undo
    void showUpdate(const QJsonObject &s, bool on)
    {
        const QJsonObject hf = s["hardware_file"].toObject(), u = hf["update"].toObject(), last = hf["last_update"].toObject();
        const bool offer = u["available"].toBool() && !u["not_now"].toBool();
        const bool done = !offer && !last.isEmpty() && s["started"].toDouble() < last["at"].toDouble() / 1000.0;
        upd->setVisible(offer || done);
        updWhat->setVisible(offer);
        updLater->setVisible(offer);
        updGo->setVisible(offer);
        updUndo->setVisible(done);
        if (offer) {
            const QJsonArray plain = u["plain"].toArray();
            QStringList lines;
            for (int i = 0; i < plain.size() && i < 2; i++)
                lines << plain[i].toString();
            if (plain.size() > 2)
                lines << tr("and %n more", nullptr, int(plain.size() - 2));
            const int mine = u["conflicts"].toInt();
            if (mine)
                lines << tr("%n of your own changes stay as they are.", nullptr, mine);
            updTitle->setText(tr("Hardware update available"));
            updText->setText(lines.join('\n'));
            updGo->setEnabled(!on);
            updGo->setToolTip(on ? tr("Stop the printer to update its hardware") : tr("Bring this printer's hardware up to date. Your own changes stay, and you can undo it."));
        } else if (done) {
            updTitle->setText(tr("Hardware updated"));
            updText->setText(tr("It takes effect the next time you start the printer."));
            updUndo->setEnabled(!on);
        }
    }

    // status: nvm_status_json's answer (empty: not read yet); st: shell::describe's words for it
    void show(const QJsonObject &s, const shell::State &st)
    {
        const shell::Look l = shell::look();
        note->setVisible(!st.wait.isEmpty());
        noteTitle->setText(st.wait);
        noteMore->setText(st.waitMore);
        const bool bad = st.kind == shell::State::Trouble;
        noteLog->setVisible(st.waitLog && !bad);
        noteOpen->setVisible(bad);
        report = st.crash["report"].toString();
        noteReport->setVisible(bad && !report.isEmpty());
        noteReport->setToolTip(report);
        const QString look = bad ? QStringLiteral("shellBad") : QStringLiteral("shellNote");
        if (note->objectName() != look || noteTitle->palette().color(QPalette::WindowText) != (bad ? l.badText : l.noteTitle)) {
            note->setObjectName(look);
            note->style()->unpolish(note);
            note->style()->polish(note);
            for (auto [w, c] : {std::pair<QLabel *, QColor>{noteTitle, bad ? l.badText : l.noteTitle}, {noteMore, bad ? l.badMore : l.noteText}}) {
                QPalette p = w->palette();
                p.setColor(QPalette::WindowText, c);
                w->setPalette(p);
            }
        }
        now->setText(s.isEmpty() ? QString() : st.now);
        nowMore->setText(st.more);
        nowMore->setVisible(!st.more.isEmpty());
        bar->setVisible(st.progress >= 0);
        bar->setValue(int(qBound(0.0, st.progress, 100.0)));
        speed->setText(st.speed);
        speed->setVisible(!st.speed.isEmpty());

        const QJsonObject set = s["settings"].toObject(), svc = s["services"].toObject();
        const bool on = s["running"].toBool();
        showUpdate(s, on);
        const QString net = set["network"].toString("none");

        // Reach it: its web page, adb, the Wi-Fi it can join - while it runs
        QList<QStringList> rows;
        if (on) {
            const int web = svc["web_port"].toInt(s["net_port"].toInt());
            if (net != "none" && web)
                rows << QStringList{tr("Web interface"), QStringLiteral("http://127.0.0.1:%1/").arg(web), QStringLiteral("link")};
            if (set["adb"].toBool() && s["adb_port"].toInt())
                rows << QStringList{tr("adb"), QStringLiteral("127.0.0.1:%1").arg(s["adb_port"].toInt()), QString()};
            if (net == "wifi" || net == "both")
                rows << QStringList{tr("Wi-Fi name"), QStringLiteral("scribbler-open"), QString()};
        }
        fill(reach, reachRows, rows, true);
        reachNote->setText(s.isEmpty() ? QString() : !on ? tr("Available once the printer is running.") : rows.isEmpty() ? tr("No network and no adb: you can turn them on in Settings.") : QString());
        reachNote->setVisible(!reachNote->text().isEmpty());

        // What it is
        rows.clear();
        if (!s.isEmpty()) {
            rows << QStringList{tr("Model"), s["state"].toString() == "works" ? s["model_name"].toString() : tr("%1 (untested in emulation)").arg(s["model_name"].toString())};
            // (the file's own name: a download is kept as "<md5>_name")
            const QString fw = s["firmware"].toString().remove(QRegularExpression(QStringLiteral("^[0-9a-f]{32}_")));
            rows << QStringList{tr("Firmware"), s["boot_loader"].toString() == "nocryboot" ? tr("%1, started by nocryboot").arg(fw) : fw};
            const QJsonObject board = s["board"].toObject();
            if (!board["name"].toString().isEmpty())
                rows << QStringList{tr("Host board"), board["soc"].toString().isEmpty() ? board["name"].toString() : QStringLiteral("%1, %2").arg(board["name"].toString(), board["soc"].toString())};
            rows << QStringList{tr("Created"), shell::whenShort(s["created"].toDouble())};
            const double bytes = s["disk_bytes"].toDouble();
            rows << QStringList{tr("Disk"), tr("%1 on this computer").arg(bytes >= 1e9 ? QStringLiteral("%1 GB").arg(bytes / 1e9, 0, 'f', 1) : QStringLiteral("%1 MB").arg(bytes / 1e6, 0, 'f', 0))};
            const QStringList mods = s["mods"].toObject().keys();
            if (!mods.isEmpty())
                rows << QStringList{tr("Added parts"), mods.join(", ")};
        }
        fill(what, whatRows, rows, false);

        // How it differs: the chips that are simulated, and the tweaks that are on
        rows.clear();
        int simulated = 0;
        for (const auto &v : s["chips"].toArray()) {
            const QJsonObject c = v.toObject();
            simulated += c["running_as"].toString(c["kind"].toString()) == "simulated";
        }
        if (simulated)
            rows << QStringList{simulated == 1 ? tr("1 controller chip simulated: our own translation of its firmware's code, not the firmware itself (fast, only as accurate as our translation)")
                                                : tr("%1 controller chips simulated: our own translation of their firmware's code, not the firmware itself (fast, only as accurate as our translation)").arg(simulated)};
        {
            // a boot image of the user's own in place of its system (status's boot_image: this run's, else the next start's)
            const QJsonObject b = s["boot_image"].toObject();
            const QString now = b["now"].toString(), file = b["file"].toString();
            if (on && !now.isEmpty())
                rows << QStringList{tr("Started from the boot image %1, not its own system (the disk stays connected)").arg(now)};
            else if (!file.isEmpty())
                rows << QStringList{on ? tr("From the next start: the boot image %1, not its own system").arg(file)
                                       : tr("Starts from the boot image %1, not its own system (the disk stays connected)").arg(file)};
        }
        for (const auto &v : s["tweaks_on"].toArray()) {
            const QJsonObject t = v.toObject();
            const QString value = t["value"].toString();
            // ("on (20x)" reads "Fast heating (20x)")
            rows << QStringList{value.isEmpty() || value == "on" ? t["label"].toString()
                                : value.startsWith("on (") ? QStringLiteral("%1 %2").arg(t["label"].toString(), value.mid(3))
                                : QStringLiteral("%1: %2").arg(t["label"].toString(), value)};
        }
        fillDots(rows, l);
        faithful->setVisible(rows.isEmpty() && !s.isEmpty());
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QScrollArea::resizeEvent(e);
        place();
    }

private:
    QLabel *words(const QString &text, const QColor &color, int weight = QFont::Normal, double scale = 1)
    {
        auto *w = new QLabel(text);
        w->setWordWrap(true);
        w->setTextFormat(Qt::PlainText);
        w->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPalette p = w->palette();
        p.setColor(QPalette::WindowText, color);
        w->setPalette(p);
        QFont f = w->font();
        f.setWeight(QFont::Weight(weight));
        if (scale != 1)
            f.setPixelSize(qRound(shell::look().base * scale));
        w->setFont(f);
        return w;
    }

    QPushButton *link(const QString &text, std::function<void()> go)
    {
        auto *b = new QPushButton(text);
        b->setProperty("shell", "link");
        b->setCursor(Qt::PointingHandCursor);
        connect(b, &QPushButton::clicked, this, go);
        return b;
    }

    QVBoxLayout *card(const QString &title)
    {
        const shell::Look l = shell::look();
        auto *f = new QFrame;
        f->setObjectName(QStringLiteral("shellCard"));
        auto *v = new QVBoxLayout(f);
        v->setContentsMargins(18, 16, 18, 16);
        v->setSpacing(10);
        QLabel *t = words(title, l.softer, QFont::Medium);
        QFont tf = t->font();
        tf.setPixelSize(l.small());
        t->setFont(tf);
        v->addWidget(t);
        cards << f;
        return v;
    }

    // the boxes side by side as the width allows: four, two or one in a row
    void place()
    {
        const int w = viewport()->width() - 56;
        const int cols = w >= 4 * 290 + 3 * 16 ? 4 : w >= 2 * 290 + 16 ? 2 : 1;
        if (cols == columns)
            return;
        columns = cols;
        for (QFrame *c : std::as_const(cards))
            grid->removeWidget(c);
        for (int i = 0; i < 4; i++)
            grid->setColumnStretch(i, i < cols ? 1 : 0);
        for (int i = 0; i < cards.size(); i++)
            grid->addWidget(cards[i], i / cols, i % cols);
    }

    static void clear(QLayout *l)
    {
        while (QLayoutItem *it = l->takeAt(0)) {
            if (it->widget()) {
                it->widget()->hide();       // (at once: a menu that is open holds the deleting up)
                it->widget()->deleteLater();
            }
            if (it->layout())
                clear(it->layout());
            delete it;
        }
    }

    // rows of "what   value [Copy]"; made again only when they changed
    void fill(QVBoxLayout *to, QList<QStringList> &had, const QList<QStringList> &rows, bool copy)
    {
        if (rows == had)
            return;
        had = rows;
        clear(to);
        const shell::Look l = shell::look();
        for (const QStringList &r : rows) {
            auto *h = new QHBoxLayout;
            h->setSpacing(12);
            auto *k = new shell::OneLine(r[0]);
            k->setColor(l.soft);
            k->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
            k->setFixedWidth(qRound(l.base * 7.6));
            h->addWidget(k);
            if (copy) {
                auto *v = new QLabel;
                v->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
                v->setTextInteractionFlags(Qt::TextBrowserInteraction);
                v->setOpenExternalLinks(true);
                v->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                if (r.value(2) == "link") {
                    v->setTextFormat(Qt::RichText);
                    v->setText(QStringLiteral("<a href=\"%1\" style=\"color: %2; text-decoration: none\">%1</a>").arg(r[1].toHtmlEscaped(), l.link.name()));
                    v->setToolTip(tr("Open in browser"));
                } else {
                    v->setTextFormat(Qt::PlainText);
                    v->setText(r[1]);
                }
                h->addWidget(v, 1);
                auto *b = new QPushButton(tr("Copy"));
                b->setProperty("shell", "small");
                b->setAccessibleName(tr("Copy %1").arg(r[0]));
                const QString text = r[1];
                connect(b, &QPushButton::clicked, b, [b, text] {
                    QGuiApplication::clipboard()->setText(text);
                    b->setText(tr("Copied"));
                    QTimer::singleShot(1500, b, [b] { b->setText(tr("Copy")); });
                });
                h->addWidget(b);
            } else {
                auto *v = new shell::OneLine(r[1]);
                h->addWidget(v, 1);
            }
            to->addLayout(h);
        }
    }

    void fillDots(const QList<QStringList> &rows, const shell::Look &l)
    {
        if (rows == differRows)
            return;
        differRows = rows;
        clear(differs);
        for (const QStringList &r : rows) {
            auto *h = new QHBoxLayout;
            h->setSpacing(10);
            auto *dot = new QLabel;
            dot->setFixedSize(8, 8);
            dot->setStyleSheet(QStringLiteral("background: %1; border-radius: 4px;").arg(l.dotWait.name()));
            auto *dv = new QVBoxLayout;      // (beside the first line of a text that takes two)
            dv->setContentsMargins(0, qMax(0, (fontMetrics().height() - 8) / 2 + 1), 0, 0);
            dv->addWidget(dot);
            dv->addStretch(1);
            h->addLayout(dv);
            h->addWidget(words(r[0], l.text), 1);
            differs->addLayout(h);
        }
    }

    QFrame *note, *upd;
    QLabel *noteTitle, *noteMore, *now, *nowMore, *speed, *reachNote, *faithful, *updTitle, *updText;
    QPushButton *noteLog, *noteOpen, *noteReport, *updWhat, *updLater, *updUndo, *updGo;
    QString report;
    QProgressBar *bar;
    QGridLayout *grid;
    QVBoxLayout *reach, *what, *differs;
    QList<QFrame *> cards;
    QList<QStringList> reachRows, whatRows, differRows;
    int columns = 0;
};
