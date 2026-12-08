// The printer window's Chips view: the printer's controller chips one by one - what each is,
// how it runs (emulated or simulated), the program it runs (the version in it, its file, where
// it came from), what it is doing while the printer runs, the programs it has run (the flash
// history, hardware.h's and `scribbler chips ID history`) - and what a hand at its board could
// do: Reset, Power cycle, Boot loader, and "Run this one" for a program of its history.
// Everything shown is the core's (nvm_chips_json, scribbler_core::chipsview): what cannot be
// known is said with its reason, never filled in. The view asks every two seconds while shown.
#pragma once
#include "shell.h"
#include "widgets.h"
#include "chipdebug.h"
#include "klipperrestart.h"

class ChipsView : public QWidget
{
public:
    // whether a print is running (the actions ask first then); set by the window
    std::function<bool()> printing;
    // a crashed chip's box: Flash again… (its record), the crash report (its path in the printer's folder)
    std::function<void(const QJsonObject &)> onFlash;
    std::function<void(const QString &)> onReport;

    explicit ChipsView(const QString &id) : id(id)
    {
        const shell::Look l = shell::look();
        look = l;
        auto *top = new QHBoxLayout(this);
        top->setContentsMargins(0, 0, 0, 0);
        top->setSpacing(0);
        auto *split = new QSplitter(Qt::Horizontal);
        split->setChildrenCollapsible(false);
        top->addWidget(split);

        // -- the chips
        list = new QListWidget;
        list->setAccessibleName(tr("Controller chips"));
        list->setMinimumWidth(170);
        list->setIconSize(QSize(12, 12));
        list->setWordWrap(true);
        list->setSpacing(2);
        split->addWidget(list);

        // -- the chosen one
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *page = new QWidget;
        scroll->setWidget(page);
        split->addWidget(scroll);
        split->setStretchFactor(0, 0);
        split->setStretchFactor(1, 1);
        split->setSizes({230, 800});
        auto *v = new QVBoxLayout(page);
        v->setContentsMargins(12, 10, 12, 10);
        v->setSpacing(8);

        auto *head = new QHBoxLayout;
        head->setSpacing(8);
        dot = new QLabel;
        dot->setFixedSize(14, 14);
        head->addWidget(dot);
        name = new QLabel;
        QFont f = name->font();
        f.setPixelSize(l.base + 4);
        f.setWeight(QFont::DemiBold);
        name->setFont(f);
        head->addWidget(name);
        head->addStretch(1);
        reset = button(tr("Reset"));
        power = button(tr("Power cycle"));
        boot = button(tr("Boot loader"));
        debug = button(tr("Debug…"));      // (a debugger on the chip: chipdebug.h)
        copyAll = button(tr("Copy all"));
        copyAll->setToolTip(tr("This chip's full status as text, for a report (no paths outside the printer's folder)"));
        for (QPushButton *b : {reset, power, boot, debug, copyAll})
            head->addWidget(b);
        v->addLayout(head);
        // what the chip is and how it is connected: a line of its own under the name (the view is often narrow)
        what = words();
        what->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
        v->addWidget(what);

        // a crashed chip (the run's crash record, FORMAT.md): its words before everything else, Klipper's reason after
        crashBox = new QFrame;
        crashBox->setObjectName(QStringLiteral("chipCrash"));
        auto *cb = new QVBoxLayout(crashBox);
        cb->setContentsMargins(10, 7, 10, 7);
        cb->setSpacing(6);
        crashWords = words();
        cb->addWidget(crashWords);
        auto *cbr = new QHBoxLayout;
        cbr->setSpacing(6);
        crashFlash = small(tr("Flash again…"));
        crashReport = small(tr("Crash report"));
        cbr->addWidget(crashFlash);
        cbr->addWidget(crashReport);
        cbr->addStretch(1);
        cb->addLayout(cbr);
        crashBox->hide();
        v->addWidget(crashBox);
        connect(crashFlash, &QPushButton::clicked, this, [this] { if (onFlash) onFlash(crashOf(chosen)); });
        connect(crashReport, &QPushButton::clicked, this, [this] { if (onReport) onReport(crashOf(chosen)["report"].toString()); });

        // Klipper's reason when the chip is shut down: before everything else
        shut = words();
        shut->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %2; border-radius: 6px; padding: 6px 10px; font-weight: 500; }")
                                .arg(l.dark ? "#3a1c1c" : "#fde3e3", l.dark ? "#ff9a9a" : "#a12020"));
        shut->hide();
        v->addWidget(shut);

        auto *cards = new QBoxLayout(QBoxLayout::LeftToRight);
        cards->setSpacing(10);
        pair = cards;
        program = new QFormLayout;
        running = new QFormLayout;
        cards->addWidget(card(tr("Program"), program), 1);
        cards->addWidget(card(tr("Running"), running), 1);
        v->addLayout(cards);

        version = row(program, tr("Version"));
        loaderName = row(program, tr("Loader's name"));
        file = row(program, tr("File"));
        auto *fileButtons = new QHBoxLayout;
        fileButtons->setSpacing(6);
        copyPath = small(tr("Copy path"));
        openFolder = small(tr("Open folder"));
        copySha = small(tr("Copy SHA-256"));
        for (QPushButton *b : {copyPath, openFolder, copySha})
            fileButtons->addWidget(b);
        fileButtons->addStretch(1);
        program->addRow(QString(), fileButtons);
        size = row(program, tr("Size, SHA-256"));
        from = row(program, tr("Where from"));
        reports = row(program, tr("Chip reported"));
        reports->setToolTip(tr("The version the chip reported to Klipper when Klipper last connected"));

        state = row(running, tr("State"));
        runAs = row(running, tr("Runs as"));
        klipper = row(running, tr("Klipper"));
        line = row(running, tr("Line"));
        clock = row(running, tr("Clock"));
        lastReset = row(running, tr("Last reset"));
        bytes = row(running, tr("Bytes"));
        simulated = row(running, tr("Simulated"));
        sharesPower = row(running, tr("Shares power"));

        said = words();
        said->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 10px; }")
                                .arg(l.noteBack.name(), l.noteText.name(), l.noteLine.name()));
        said->setText(tr("Reset and Power cycle act like the board's reset button or unplugging its power: Klipper loses the chip and reports an error until you restart Klipper."));
        auto *saidRow = new QHBoxLayout;
        saidRow->setSpacing(8);
        saidRow->addWidget(said, 1);
        auto *restartKlipper = small(klipperrestart::label());
        restartKlipper->setToolTip(klipperrestart::tip());
        connect(restartKlipper, &QPushButton::clicked, this, [this] {
            klipperrestart::run(this, this->id, [this](const QString &line, bool) { said->setText(line.toHtmlEscaped()); });
        });
        saidRow->addWidget(restartKlipper, 0, Qt::AlignTop);
        v->addLayout(saidRow);

        auto *hl = new QVBoxLayout;
        hl->setSpacing(4);
        history = new QTreeWidget;
        history->setAccessibleName(tr("Programs this chip has run"));
        history->setRootIsDecorated(false);
        history->setHeaderLabels({tr("When"), tr("Version"), tr("Where from"), tr("SHA-256"), QString()});
        history->setSelectionMode(QAbstractItemView::NoSelection);
        history->setMinimumHeight(110);
        history->header()->setStretchLastSection(false);
        history->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        history->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        hl->addWidget(history, 1);
        useWords = words();
        useWords->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
        hl->addWidget(useWords);
        v->addWidget(card(tr("Programs this chip has run"), hl), 1);

        connect(list, &QListWidget::currentRowChanged, this, [this](int at) {
            if (!filling && at >= 0 && at < chips.size()) {
                chosen = chips[at].toObject()["name"].toString();
                fill();
            }
        });
        connect(reset, &QPushButton::clicked, this, [this] { act("reset", tr("Reset chip \"%1\"?").arg(chosen)); });
        connect(power, &QPushButton::clicked, this, [this] { act("power-cycle", tr("Turn chip \"%1\" off and on again?").arg(chosen)); });
        connect(boot, &QPushButton::clicked, this, [this] { act("boot", tr("Reset chip \"%1\" into its boot loader?").arg(chosen)); });
        connect(copyAll, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(chip()["text"].toString()); });
        connect(debug, &QPushButton::clicked, this, [this] { ChipDebugDialog::open(this->id, chosen, !crashOf(chosen).isEmpty(), this); });
        connect(copyPath, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(chip()["program"].toObject()["file"].toString()); });
        connect(copySha, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(chip()["program"].toObject()["sha256"].toString()); });
        connect(openFolder, &QPushButton::clicked, this, [this] {
            const QString d = chip()["program"].toObject()["folder"].toString();
            if (!d.isEmpty())
                QDesktopServices::openUrl(QUrl::fromLocalFile(d));
        });
        timer.setInterval(2000);
        connect(&timer, &QTimer::timeout, this, [this] { ask(); });
        fill();
    }

    // the chip to show (the Hardware page's "Details")
    void choose(const QString &chipName)
    {
        chosen = chipName;
        fill();
        ask();
    }

    // the run's current crash records (the status's chip_crashes; crash: its chip_crash, for a status without the list)
    void setCrashes(const QJsonArray &all, const QJsonObject &crash)
    {
        QJsonArray now = all;
        if (now.isEmpty() && !crash.isEmpty() && crash["over"].isNull())
            now.append(crash);
        if (now == crashes)
            return;
        crashes = now;
        fill();
    }

    // (for the window's test commands: "chips reset|power-cycle|boot|use NAME [STAMP]" without the question)
    void command(const QString &op, const QString &chipName, const QString &which = QString())
    {
        chosen = chipName;
        run(op, which);
    }

protected:
    void showEvent(QShowEvent *e) override
    {
        QWidget::showEvent(e);
        ask();
        timer.start();
    }
    void hideEvent(QHideEvent *e) override
    {
        QWidget::hideEvent(e);
        timer.stop();
    }
    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        // the two cards side by side, or one over the other in a narrow view
        pair->setDirection(width() < 880 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    }

private:
    QLabel *words()
    {
        auto *w = new QLabel;
        w->setWordWrap(true);
        w->setTextFormat(Qt::RichText);
        w->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        w->setMinimumWidth(60);
        QSizePolicy sp(QSizePolicy::Preferred, QSizePolicy::Minimum);   // a wrapped line is never cut off: the row grows
        sp.setHeightForWidth(true);
        w->setSizePolicy(sp);
        return w;
    }
    QPushButton *button(const QString &text)
    {
        auto *b = new QPushButton(text);
        b->setProperty("shell", "plain");
        b->setStyleSheet(shell::sheet(look));
        return b;
    }
    QPushButton *small(const QString &text)
    {
        auto *b = new QPushButton(text);
        b->setProperty("shell", "small");
        b->setStyleSheet(shell::sheet(look));
        return b;
    }
    QWidget *card(const QString &title, QLayout *inside)
    {
        auto *box = new QFrame;
        box->setObjectName("chipCard");
        box->setStyleSheet(QStringLiteral("QFrame#chipCard { background: %1; border: 1px solid %2; border-radius: 8px; }").arg(look.card.name(), look.line.name()));
        auto *v = new QVBoxLayout(box);
        v->setContentsMargins(12, 8, 12, 10);
        v->setSpacing(6);
        auto *t = new QLabel(title);
        QFont f = t->font();
        f.setWeight(QFont::DemiBold);
        t->setFont(f);
        t->setStyleSheet(QStringLiteral("color: %1;").arg(look.soft.name()));
        v->addWidget(t);
        v->addLayout(inside, 1);
        return box;
    }
    QLabel *row(QFormLayout *form, const QString &key)
    {
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
        form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(4);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        auto *k = new QLabel(key);
        k->setStyleSheet(QStringLiteral("color: %1;").arg(look.softer.name()));
        auto *w = words();
        form->addRow(k, w);
        return w;
    }

    QJsonObject crashOf(const QString &name) const
    {
        for (const QJsonValue &c : crashes)
            if (c.toObject()["chip"].toString() == name || c.toObject()["klipper_name"].toString() == name)
                return c.toObject();
        return {};
    }

    QJsonObject chip() const
    {
        for (const QJsonValue &c : chips)
            if (c.toObject()["name"].toString() == chosen)
                return c.toObject();
        return {};
    }

    // a value in words: what is not known in a softer, slanted hand with its reason
    QString say(const QJsonValue &v) const
    {
        if (v.isObject() && v.toObject().contains("unknown"))
            return QStringLiteral("<span style=\"color:%1\"><i>%2</i></span>").arg(look.softer.name(), tr("unknown: %1").arg(v.toObject()["unknown"].toString().toHtmlEscaped()));
        if (v.isString())
            return v.toString().toHtmlEscaped();
        if (v.isDouble())
            return QLocale().toString(v.toDouble(), 'f', v.toDouble() == std::floor(v.toDouble()) ? 0 : 1);
        if (v.isBool())
            return v.toBool() ? tr("yes") : tr("no");
        return QStringLiteral("<span style=\"color:%1\"><i>%2</i></span>").arg(look.softer.name(), tr("unknown"));
    }
    static QString mono(const QString &t)
    {
        return QStringLiteral("<span style=\"font-family: monospace\">%1</span>").arg(t.toHtmlEscaped());
    }
    QColor dotColor(const QJsonObject &c) const
    {
        const QString st = c["live"].toObject()["state"].toString();
        if (st == "running")
            return look.dotOn;
        if (st == "shutdown" || st == "dead" || !crashOf(c["name"].toString()).isEmpty())   // (dead: the chip's processor locked up - a broken program; or it keeps resetting)
            return look.dotBad;
        if (st.isEmpty() || st == "unpowered")  // (unpowered: switched off here, or by the printer's computer - a K1's PB28)
            return look.dotOff;
        return look.dotWait;
    }
    static QPixmap disc(const QColor &c, int d)
    {
        QPixmap p(d, d);
        p.fill(Qt::transparent);
        QPainter g(&p);
        g.setRenderHint(QPainter::Antialiasing);
        g.setPen(Qt::NoPen);
        g.setBrush(c);
        g.drawEllipse(1, 1, d - 2, d - 2);
        return p;
    }
    static QString versionShort(const QJsonObject &c)
    {
        const QJsonObject p = c["program"].toObject(), v = p["version"].toObject();
        if (v["version"].isString())
            return v["app"].toString() + " " + v["version"].toString();
        if (p["loader_name"].isString())
            return p["loader_name"].toString();
        return tr("version unknown");
    }

    void ask()
    {
        if (asking)
            return;
        asking = true;
        const QByteArray i = id.toUtf8();
        async(this, [i] {
            QJsonObject r = take(nvm_chips_json(i.constData(), "{\"op\":\"status\"}"));
            const QJsonObject h = take(nvm_chip_flash_json(i.constData(), "{\"op\":\"history\"}"));
            r["history"] = h["chips"];
            return r; }, [this](const QJsonObject &r) {
            asking = false;
            if (r.contains("chips")) {
                chips = r["chips"].toArray();
                histories = r["history"].toArray();
                on = r["running"].toBool();
                error.clear();
            } else {
                error = r["error"].toString();
            }
            fill();
        });
    }

    void fill()
    {
        look = shell::look();       // the colour set may have been switched while the window is open
        filling = true;
        if (chosen.isEmpty() && !chips.isEmpty())
            chosen = chips[0].toObject()["name"].toString();
        // -- the list
        while (list->count() > chips.size())
            delete list->takeItem(list->count() - 1);
        int at = -1;
        for (int n = 0; n < chips.size(); n++) {
            const QJsonObject c = chips[n].toObject();
            if (n >= list->count())
                list->addItem(new QListWidgetItem);
            QListWidgetItem *it = list->item(n);
            const QJsonObject live = c["live"].toObject();
            const QString kind = c["run"].toObject()[on ? QStringLiteral("now") : QStringLiteral("set")].toString();
            QString second = versionShort(c);
            if (live["state"].isString() && live["state"].toString() != "running")
                second = live["state_words"].toString().section(':', 0, 0).section(';', 0, 0).section(" (", 0, 0) + " · " + second;
            it->setText(QStringLiteral("%1  ·  %2\n%3").arg(c["name"].toString(), kind == "simulated" ? tr("simulated") : tr("emulated"), second));
            it->setIcon(QIcon(disc(dotColor(c), 24)));
            it->setToolTip(live["state"].isString() ? live["state_words"].toString() : tr("The printer is off"));
            if (live["state"].toString() == "shutdown" || live["state"].toString() == "dead" || !crashOf(c["name"].toString()).isEmpty())
                it->setForeground(look.dotBad);
            else
                it->setData(Qt::ForegroundRole, QVariant());
            if (c["name"].toString() == chosen)
                at = n;
        }
        list->setCurrentRow(at);
        filling = false;

        const QJsonObject c = chip();
        const bool have = !c.isEmpty();
        for (QPushButton *b : {reset, power, boot, debug, copyAll, copyPath, openFolder, copySha})
            b->setEnabled(have);
        if (!have) {
            name->setText(error.isEmpty() ? (chips.isEmpty() ? tr("No controller chips") : QString()) : tr("Not read"));
            what->setText(error.isEmpty() ? tr("This printer has no emulated controller chips.") : error.toHtmlEscaped());
            dot->setPixmap(disc(look.dotOff, 14));
            return;
        }
        const QJsonObject live = c["live"].toObject(), p = c["program"].toObject(), can = c["can"].toObject(), link = c["link"].toObject();
        dot->setPixmap(disc(dotColor(c), 14));
        name->setText(c["name"].toString());
        what->setText(tr("%1 · %2 · Klipper's %3 · %4").arg(
            c["board"].isString() ? c["board"].toString().toHtmlEscaped() : tr("board unknown"),
            (c["part"].isString() ? c["part"].toString() : c["family"].toString()).toHtmlEscaped(),
            mono("[" + c["klipper_section"].toString() + "]"),
            link["kind"].isString() ? tr("%1 line %2, to %3").arg(link["kind"].toString() == "usb" ? tr("USB") : link["kind"].toString() == "can" ? tr("CAN") : tr("serial"),
                                                                 mono(link["device"].toString()), link["to"].toString().toHtmlEscaped())
                                    : say(c["link"])));
        auto arm = [](QPushButton *b, const QJsonObject &how) {
            b->setEnabled(how["ok"].toBool());
            b->setToolTip(how["ok"].toBool() ? how["words"].toString() : how["why"].toString());
        };
        arm(reset, can["reset"].toObject());
        arm(power, can["power_cycle"].toObject());
        arm(boot, can["boot"].toObject());
        arm(debug, can["debug"].toObject());

        // -- crashed: the run's record first (crashbanner.h has the same words)
        const QJsonObject crash = crashOf(chosen);
        crashBox->setVisible(!crash.isEmpty());
        if (!crash.isEmpty()) {
            crashBox->setStyleSheet(QStringLiteral("QFrame#chipCrash { background: %1; border: 1px solid %2; border-radius: 6px; } QFrame#chipCrash QLabel { color: %3; background: transparent; }")
                                        .arg(look.badBack.name(), look.badText.name(), look.badText.name()));
            const QString at = shell::crashTime(crash);
            crashWords->setText(QStringLiteral("<b>%1</b>%2<br>%3").arg(crash["title"].toString().toHtmlEscaped(),
                                    at.isEmpty() ? QString() : tr(" (seen at %1)").arg(at), shell::crashLocal(crash, crash["more"].toString()).toHtmlEscaped()));
            crashFlash->setVisible(crash["flash_again"].toObject()["offer"].toBool());
            crashReport->setVisible(!crash["report"].toString().isEmpty());
            crashReport->setToolTip(crash["report"].toString());
        }

        // -- shut down: the reason first
        const QJsonObject down = live["shutdown"].toObject();
        shut->setVisible(!down.isEmpty());
        if (!down.isEmpty())
            shut->setText((down["names_this_chip"].toBool() ? tr("This chip is shut down: %1") : tr("Klipper is in %2: %1"))
                              .arg(down["reason"].toString().toHtmlEscaped().replace("\n", "<br>"), down["state"].toString()));

        // -- the program
        const bool hasFile = p["file"].isString();
        const QJsonObject ver = p["version"].toObject();
        version->setText(ver["version"].isString()
                             ? QStringLiteral("%1 %2").arg(ver["app"].toString().toHtmlEscaped(), ver["version"].toString().toHtmlEscaped())
                             : say(hasFile ? p["version"] : c["program"]));
        version->setToolTip(ver["build"].isString() ? tr("Built with %1").arg(ver["build"].toString()) : QString());
        loaderName->setText(p["loader_name"].isString() ? mono(p["loader_name"].toString()) : say(p["loader_name"]));
        file->setText(hasFile ? mono(p["file"].toString()) : say(c["program"]));
        file->setToolTip(p["file_in_printer"].toString());
        size->setText(hasFile ? tr("%1 bytes · %2").arg(QLocale().toString(p["size"].toInteger()), p["sha256"].isString() ? mono(p["sha256"].toString().left(16) + QStringLiteral("…")) : say(p["sha256"]))
                              : say(c["program"]));
        size->setToolTip(p["sha256"].toString());
        from->setText(hasFile ? p["origin"].toObject()["words"].toString().toHtmlEscaped() : say(c["program"]));
        const QJsonObject rep = c["reports"].toObject();
        reports->setText(rep["same"].toBool() ? tr("the same version")
                         : rep["version"].isString() ? tr("<b>%1</b> - not the file's version").arg(rep["version"].toString().toHtmlEscaped())
                         : say(c["reports"]));
        for (QPushButton *b : {copyPath, openFolder, copySha})
            b->setEnabled(hasFile);

        // -- running
        const QJsonObject run = c["run"].toObject();
        runAs->setText(run["note"].toString().toHtmlEscaped() + (run["change"].isString() ? " <i>(" + run["change"].toString().toHtmlEscaped() + ")</i>" : QString()));
        const bool alive = live["state"].isString();
        // (a shut-down chip's whole reason is in the red box above: its first line here)
        state->setText(alive ? live["state_words"].toString().section('\n', 0, 0).toHtmlEscaped() : say(c["live"]));
        const QJsonValue off = c["live"];
        const QJsonObject k = live["klipper"].toObject();
        klipper->setText(!alive ? say(off) : k["state"].isString()
                             ? tr("%1; read %2 and wrote %3 bytes, %4 resent").arg(k["state"].toString().toHtmlEscaped(), say(k["bytes_read"]), say(k["bytes_write"]), say(k["bytes_retransmit"]))
                             : say(live["klipper"]));
        line->setText(!alive ? say(off) : live["baud"].isObject() ? say(live["baud"]) : tr("%1 baud").arg(say(live["baud"])));
        clock->setText(!alive ? say(off) : tr("%1 Hz · behind real time by %2 ms%3").arg(say(live["clock_hz"]), say(live["behind_ms"]),
            live["time_slowed"].toDouble() > 1.005 ? tr(" · time slowed %1x (%2)").arg(live["time_slowed"].toDouble(), 0, 'f', 2).arg(live["slowed_for"].toString()) : QString()));
        const QJsonObject lr = live["last_reset"].toObject();
        lastReset->setText(!alive ? say(off) : lr["cause"].isString()
                               ? (lr["time"].isDouble() ? QDateTime::fromSecsSinceEpoch(qint64(lr["time"].toDouble())).toString("HH:mm:ss") + ", " : QString()) + lr["cause"].toString().toHtmlEscaped()
                               : say(live["last_reset"]));
        bytes->setText(!alive ? say(off) : tr("in %1 · out %2").arg(say(live["bytes_in"]), say(live["bytes_out"])));
        const QJsonObject sim = live["simulated"].toObject();
        simulated->setText(sim.isEmpty() ? (run[on ? QStringLiteral("now") : QStringLiteral("set")].toString() == "simulated" ? say(off) : tr("no: the real program runs"))
                           : tr("%1; %2 commands, %3 steps, %4 late; %5 commands in its dictionary have no model (if one is used, the chip stops with an error naming it)").arg(sim["state"].toString(), say(sim["commands"]), say(sim["steps"]),
                                                                                                           say(sim["late"]), say(sim["commands_without_model"]))
                                 + (sim["chosen_failed"].isString() ? "<br><b>" + sim["chosen_failed"].toString().toHtmlEscaped() + "</b>" : QString())
                                 + (sim["flashed"].isString() ? "<br>" + sim["flashed"].toString().toHtmlEscaped() : QString()));
        sharesPower->setText(say(c["shares_power"]));

        // -- the programs it has run
        const QJsonObject use = can["use"].toObject();
        useWords->setText(tr("Run this one: %1").arg(use["words"].toString().toHtmlEscaped()));
        QJsonArray entries;
        for (const QJsonValue &h : histories)
            if (h.toObject()["chip"].toString() == chosen)
                entries = h.toObject()["entries"].toArray();
        QString key;
        for (const QJsonValue &e : entries)
            key += e.toObject()["stamp"].toString() + (e.toObject()["current"].toBool() ? "*" : "") + ";";
        key += use["now"].toBool() ? "now" : "next";
        if (key == historyKey && historyOf == chosen)
            return;
        historyKey = key;
        historyOf = chosen;
        history->clear();
        if (entries.isEmpty()) {
            auto *it = new QTreeWidgetItem(history, {QString(), tr("Not flashed since the printer was created: it runs the program from the firmware package. The history starts with the first flash.")});
            it->setFirstColumnSpanned(false);
            return;
        }
        for (const QJsonValue &v : entries) {
            const QJsonObject e = v.toObject();
            QString label = e["label"].toString();
            if (e["reports"].isString() && e["reports"].toString() != label)
                label += " · " + e["reports"].toString();
            auto *it = new QTreeWidgetItem(history, {e["date"].toString(), label,
                                                     e["how"].toString() + (e["ref"].isString() ? tr(" (%1)").arg(e["ref"].toString()) : QString()),
                                                     e["sha256"].toString().left(8)});
            it->setToolTip(3, e["sha256"].toString());
            QFont mf = QFontDatabase::systemFont(QFontDatabase::FixedFont);
            it->setFont(3, mf);
            if (e["current"].toBool()) {
                QFont bf = it->font(4);
                bf.setBold(true);
                it->setFont(4, bf);
                it->setText(4, tr("runs now"));
            } else if (e["gone"].toBool()) {
                it->setText(4, tr("file no longer exists"));
            } else {
                auto *b = small(use["now"].toBool() ? tr("Run this one now") : tr("Run from next start"));
                b->setToolTip(use["words"].toString());
                const QString stamp = e["stamp"].toString(), labelNow = label;
                connect(b, &QPushButton::clicked, this, [this, stamp, labelNow] { useEntry(stamp, labelNow); });
                history->setItemWidget(it, 4, b);
                it->setSizeHint(4, b->sizeHint() + QSize(12, 4));
            }
        }
    }

    bool sure(const QString &question, const QString &more)
    {
        const bool print = printing && printing();
        if (!print)
            return true;
        QMessageBox box(QMessageBox::Warning, tr("A print is running"), question, QMessageBox::Cancel, this);
        box.setInformativeText(tr("A print is running. Klipper will lose this chip and stop the print.") + (more.isEmpty() ? QString() : "\n\n" + more));
        auto *go = box.addButton(tr("Continue"), QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        return box.clickedButton() == go;
    }

    void act(const char *op, const QString &question)
    {
        const QString key = QString::fromLatin1(op) == "power-cycle" ? "power_cycle" : QString::fromLatin1(op);
        if (sure(question, chip()["can"].toObject()[key].toObject()["words"].toString()))
            run(op, QString());
    }

    void useEntry(const QString &stamp, const QString &label)
    {
        const QJsonObject use = chip()["can"].toObject()["use"].toObject();
        if (use["now"].toBool()) {
            if (!sure(tr("Run %1 in chip \"%2\" now?").arg(label, chosen), use["words"].toString()))
                return;
        } else if (on) {
            // from the next start only: said before anything is done, and nothing is while the printer runs
            QMessageBox::information(this, tr("From the printer's next start"),
                                     use["words"].toString() + "\n\n" + tr("Switch the printer off, choose the program here, and start it again."));
            return;
        }
        run("use", stamp);
    }

    void run(const QString &op, const QString &which)
    {
        QJsonObject o{{"op", op}, {"chip", chosen}};
        if (op == "use") {
            o["which"] = which;
            o["now"] = on;
        }
        const QByteArray i = id.toUtf8(), j = QJsonDocument(o).toJson(QJsonDocument::Compact);
        said->setText(tr("Working…"));
        async(this, [i, j] { return take(nvm_chips_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            QStringList lines;
            for (const QJsonValue &l : r["lines"].toArray())
                lines << l.toString().toHtmlEscaped();
            said->setText(r["ok"].toBool(true) && !lines.isEmpty() ? lines.join("<br>") : tr("Failed: %1").arg(r["error"].toString().toHtmlEscaped()));
            historyKey.clear();
            ask();
        });
    }

    QString id, chosen, error, historyKey, historyOf;
    shell::Look look;
    QJsonArray chips, histories, crashes;
    QFrame *crashBox;
    QLabel *crashWords;
    QPushButton *crashFlash, *crashReport;
    bool on = false, asking = false, filling = false;
    QTimer timer;
    QListWidget *list;
    QLabel *dot, *name, *what, *shut, *said, *useWords;
    QLabel *version, *loaderName, *file, *size, *from, *reports;
    QLabel *state, *runAs, *klipper, *line, *clock, *lastReset, *bytes, *simulated, *sharesPower;
    QPushButton *reset, *power, *boot, *debug, *copyAll, *copyPath, *openFolder, *copySha;
    QBoxLayout *pair;
    QFormLayout *program, *running;
    QTreeWidget *history;
};
