// A crashed chip made impossible to miss (DESIGN crashvis 3.1): the banner across the printer's
// window, under its name and the layouts - a toolbar of its own, so no arrangement of the panels
// can hide it - and the "Flash again" dialog behind its first button.
//
// The banner is red while a chip of the printer is dead (its processor locked up) or keeps
// resetting: the status's chip_crash (the run's run/chip-crash.json record, FORMAT.md). It names
// the chip and the diagnosis in its title, says in its text what happened and what to do, and
// opens the evidence ("Details"). It can be made smaller, and dismissed: "Dismiss" takes the
// banner and the window's "chip keeps resetting" away for this crash of this chip (the core keeps
// that for the run: crash.rs "alerts dismissed"); the chip's record, its report and the Chips view
// stay, and the banner is back when the chip runs again and then crashes again, or another chip
// does. Without that it goes when the chip runs again. Amber, quieter, where Klipper shut a healthy chip
// down (status's klipper_stop: "Timer too close"): without Flash again, and that one can be
// closed (until Klipper says something else).
//
// Nothing here acts without a click: the chip stays crashed as a real one would; Flash again is
// the user's own, and says what it does.
#pragma once
#include "shell.h"
#include "widgets.h"
#include "klipperrestart.h"

class CrashBanner : public QFrame
{
public:
    std::function<void(const QJsonObject &)> onFlash;      // Flash again…: the record
    std::function<void(const QString &)> onShowChips;      // Show chips: scribbler's chip name
    std::function<void(const QString &)> onCopy;           // Copy details: the chip (its crash report's text)
    std::function<void()> onLog;                           // Klipper's log (the amber one)
    std::function<void(const QString &)> onReport;         // the report file's link: its path in the printer's folder
    std::function<void(const QString &)> onDebug;          // Debug…: the chip (a debugger reads its memory and registers: chipdebug.h)
    std::function<void()> onRestartKlipper;                // Restart Klipper (the amber one: klipperrestart.h)
    std::function<void(const QJsonObject &)> onDismiss;    // Dismiss (the red one): the record whose alert goes

    CrashBanner()
    {
        setObjectName(QStringLiteral("crashBanner"));
        setAccessibleName(tr("A chip crashed"));
        auto *h = new QHBoxLayout(this);
        h->setContentsMargins(14, 10, 14, 10);
        h->setSpacing(12);
        icon = new QLabel(QStringLiteral("!"));
        icon->setFixedSize(22, 22);
        icon->setAlignment(Qt::AlignCenter);
        h->addWidget(icon, 0, Qt::AlignTop);
        auto *v = new QVBoxLayout;
        v->setSpacing(4);
        title = text(true);
        more = text(false);
        v->addWidget(title);
        v->addWidget(more);
        grid = new QGridLayout;
        grid->setHorizontalSpacing(14);
        grid->setVerticalSpacing(4);
        grid->setColumnStretch(1, 1);
        rowsBox = new QWidget;
        rowsBox->setLayout(grid);
        rowsBox->hide();
        v->addWidget(rowsBox);
        h->addLayout(v, 1);
        auto *b = new QHBoxLayout;
        b->setSpacing(6);
        flash = button(tr("Flash again…"), "primary");
        flash->setToolTip(tr("Write a complete program to the chip, as a programmer on its debug pins would; you choose which one first"));
        chips = button(tr("Show chips"), "plain");
        chips->setToolTip(tr("Open the Chips panel at this chip"));
        copy = button(tr("Copy details"), "plain");
        copy->setToolTip(tr("The crash report's text, for a bug report"));
        log = button(tr("Klipper's log"), "plain");
        debug = button(tr("Debug…"), "plain");
        debug->setToolTip(tr("Attach gdb to the crashed chip: its memory and registers are kept as they were when it failed"));
        restartKlipper = button(klipperrestart::label(), "primary");
        restartKlipper->setToolTip(klipperrestart::tip());
        details = button(tr("Details"), "link");
        smaller = button(QString(), "link");
        dismiss = button(tr("Dismiss"), "plain");
        dismiss->setToolTip(tr("Hide this alert. It comes back if the chip fails again. The chip's crash report and its entry in the Chips panel stay."));
        for (QPushButton *x : {flash, restartKlipper, chips, copy, log, debug, details, smaller, dismiss})
            b->addWidget(x);
        h->addLayout(b);
        h->setAlignment(b, Qt::AlignTop);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(flash, &QPushButton::clicked, this, [this] { if (onFlash) onFlash(record); });
        connect(chips, &QPushButton::clicked, this, [this] { if (onShowChips) onShowChips(record.value(QLatin1String("chip")).toString(stop.value(QLatin1String("chip")).toString())); });
        connect(copy, &QPushButton::clicked, this, [this] {
            if (onCopy && !record.isEmpty())
                onCopy(record.value(QLatin1String("chip")).toString());
            else if (!stop.isEmpty())
                QGuiApplication::clipboard()->setText(stop.value(QLatin1String("title")).toString() + "\n\n" + stop.value(QLatin1String("more")).toString());
            copy->setText(tr("Copied"));
            QTimer::singleShot(1500, copy, [this] { copy->setText(tr("Copy details")); });
        });
        connect(log, &QPushButton::clicked, this, [this] { if (onLog) onLog(); });
        connect(restartKlipper, &QPushButton::clicked, this, [this] { if (onRestartKlipper) onRestartKlipper(); });
        connect(debug, &QPushButton::clicked, this, [this] { if (onDebug) onDebug(record.value(QLatin1String("chip")).toString()); });
        connect(details, &QPushButton::clicked, this, [this] {
            open = !open;
            small_ = false;
            follow();
        });
        // red: made smaller and larger again (Dismiss is the button beside it); amber: closed
        connect(smaller, &QPushButton::clicked, this, [this] {
            if (!record.isEmpty()) {
                small_ = !small_;
                open = false;
                follow();
            } else {
                closedStop = stop.value(QLatin1String("message")).toString() + stop.value(QLatin1String("state")).toString();
                stop = QJsonObject();
                follow();
                if (onClosed)
                    onClosed();
            }
        });
        connect(dismiss, &QPushButton::clicked, this, [this] { if (onDismiss && !record.isEmpty()) onDismiss(record); });
        connect(more, &QLabel::linkActivated, this, [this](const QString &href) { if (onReport) onReport(href); });
        // (shown and hidden by its toolbar: the window's, as set() says; a widget in a toolbar is not hidden itself)
    }

    std::function<void()> onClosed;     // (the amber one closed: its toolbar goes too)

    // crash: the status's chip_crash (a current record) or empty; klipperStop: the status's klipper_stop or empty.
    // Returns whether there is something to show.
    bool set(const QJsonObject &crash, const QJsonObject &klipperStop)
    {
        const QJsonObject wasRecord = record, wasStop = stop;
        record = crash["over"].isNull() ? crash : QJsonObject();
        // (the amber one again only when Klipper says something other than what was closed)
        stop = record.isEmpty() && !klipperStop.isEmpty() && klipperStop["message"].toString() + klipperStop["state"].toString() != closedStop ? klipperStop : QJsonObject();
        if (record.isEmpty() && klipperStop.isEmpty())
            closedStop.clear();
        // a new crash opens at its normal size
        if (record.value(QLatin1String("since")) != wasRecord.value(QLatin1String("since")) || record.value(QLatin1String("chip")) != wasRecord.value(QLatin1String("chip")))
            small_ = false;
        if (record != wasRecord || stop != wasStop)
            follow();
        return !record.isEmpty() || !stop.isEmpty();
    }

    bool showing() const { return !record.isEmpty() || !stop.isEmpty(); }

    // as high as its words need at the width it has (a toolbar asks for the size, not the height for a width)
    QSize sizeHint() const override
    {
        const int w = qMax(width(), 600);
        return QSize(w, layout()->hasHeightForWidth() ? layout()->heightForWidth(w) : layout()->sizeHint().height());
    }
    QSize minimumSizeHint() const override { return QSize(300, sizeHint().height()); }
    QJsonObject current() const { return record; }

    // (for the self-test's pictures: the evidence opened)
    void setOpen(bool on)
    {
        open = on;
        small_ = false;
        follow();
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QFrame::resizeEvent(e);
        if (e->size().width() != e->oldSize().width())
            QTimer::singleShot(0, this, [this] {
                if (height() != sizeHint().height()) {
                    setFixedHeight(sizeHint().height());
                    updateGeometry();
                }
            });
    }
    void changeEvent(QEvent *e) override
    {
        QFrame::changeEvent(e);
        if (e->type() == QEvent::PaletteChange && !restyling)
            follow();       // (light or dark switched while it shows)
    }

private:
    QLabel *text(bool head)
    {
        auto *l = new QLabel;
        l->setWordWrap(true);
        l->setTextFormat(head ? Qt::PlainText : Qt::RichText);
        l->setTextInteractionFlags(head ? Qt::TextSelectableByMouse : Qt::TextBrowserInteraction);
        l->setOpenExternalLinks(false);
        l->setMinimumWidth(120);
        QSizePolicy sp(QSizePolicy::Preferred, QSizePolicy::Minimum);
        sp.setHeightForWidth(true);
        l->setSizePolicy(sp);
        if (head) {
            QFont f = l->font();
            f.setWeight(QFont::DemiBold);
            l->setFont(f);
        }
        return l;
    }
    QPushButton *button(const QString &words, const char *kind)
    {
        auto *b = new QPushButton(words);
        b->setProperty("bb", kind);
        b->setCursor(Qt::PointingHandCursor);
        return b;
    }

    QString local(const QString &words) const { return shell::crashLocal(record, words); }

    void follow()
    {
        const shell::Look l = shell::look();
        const bool red = !record.isEmpty();
        if (!red && stop.isEmpty())
            return;
        const QColor back = red ? l.badBack : l.waitBack, line = red ? l.badLine : l.noteLine, head = red ? l.badText : l.waitText,
                     body = red ? l.badMore : l.noteText, key = shell::blend(body, back, 0.28);
        restyling = true;
        setStyleSheet(QStringLiteral(
            "QFrame#crashBanner { background: %1; border: 0; border-bottom: 1px solid %2; }"
            "QFrame#crashBanner QLabel { background: transparent; }"
            "QPushButton[bb=\"plain\"] { background: transparent; color: %4; border: 1px solid %2; border-radius: 6px; padding: 0 11px; min-height: 28px; }"
            "QPushButton[bb=\"plain\"]:hover, QPushButton[bb=\"plain\"]:focus { border-color: %3; }"
            "QPushButton[bb=\"primary\"] { background: %5; color: white; border: 1px solid %5; border-radius: 6px; padding: 0 11px; min-height: 28px; font-weight: 500; }"
            "QPushButton[bb=\"primary\"]:hover, QPushButton[bb=\"primary\"]:focus { background: %6; border-color: %6; }"
            "QPushButton[bb=\"link\"] { background: transparent; color: %7; border: 0; padding: 0 4px; min-height: 28px; }"
            "QPushButton[bb=\"link\"]:hover, QPushButton[bb=\"link\"]:focus { text-decoration: underline; }")
                          .arg(back.name(), line.name(), head.name(), l.text.name(), l.accent.name(), l.accentOver.name(), l.link.name()));
        icon->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border-radius: 11px; font-weight: 700; }").arg(head.name(), back.name()));
        QPalette tp = title->palette();
        tp.setColor(QPalette::WindowText, head);
        title->setPalette(tp);
        QPalette mp = more->palette();
        mp.setColor(QPalette::WindowText, body);
        more->setPalette(mp);
        restyling = false;

        // the words
        if (red) {
            title->setText(record.value(QLatin1String("title")).toString());
            QString m = local(record.value(QLatin1String("more")).toString()).toHtmlEscaped();
            const QString report = record.value(QLatin1String("report")).toString();
            if (!report.isEmpty())
                m += QStringLiteral(" <a href=\"%1\" style=\"color: %2; text-decoration: none\">%3</a>").arg(report.toHtmlEscaped(), l.link.name(), tr("The crash report"));
            more->setText(m);
        } else {
            title->setText(stop.value(QLatin1String("title")).toString());
            more->setText(stop.value(QLatin1String("more")).toString().toHtmlEscaped());
        }
        more->setVisible(!small_);
        setAccessibleDescription(title->text());

        // the evidence: the record's rows (FORMAT.md "rows")
        while (QLayoutItem *it = grid->takeAt(0)) {
            delete it->widget();
            delete it;
        }
        const QJsonArray rows = record.value(QLatin1String("rows")).toArray();
        int n = 0;
        for (const QJsonValue &v : rows) {
            const QJsonObject r = v.toObject();
            auto *k = new QLabel(r["k"].toString());
            k->setStyleSheet(QStringLiteral("color: %1;").arg(key.name()));
            k->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            auto *w = new QLabel(local(r["v"].toString()));
            w->setWordWrap(true);
            w->setTextFormat(Qt::PlainText);
            w->setTextInteractionFlags(Qt::TextSelectableByMouse);
            w->setStyleSheet(QStringLiteral("color: %1;").arg(body.name()));
            QSizePolicy sp(QSizePolicy::Preferred, QSizePolicy::Minimum);
            sp.setHeightForWidth(true);
            w->setSizePolicy(sp);
            grid->addWidget(k, n, 0);
            grid->addWidget(w, n, 1);
            n++;
        }
        rowsBox->setVisible(red && open && n > 0 && !small_);

        // the buttons: Flash again where the record offers it; the amber one's own
        const QJsonObject offer = record.value(QLatin1String("flash_again")).toObject();
        flash->setVisible(red && offer["offer"].toBool() && !small_);
        if (red)
            flash->setToolTip(offer["words"].toString().isEmpty() ? tr("Write a complete program to the chip, as a programmer on its debug pins would; you choose which one first") : offer["words"].toString());
        chips->setVisible(!small_ && (red || !stop.value(QLatin1String("chip")).toString().isEmpty()));
        copy->setVisible(!small_);
        log->setVisible(!red && !small_);
        restartKlipper->setVisible(!red && !small_ && onRestartKlipper);
        debug->setVisible(red && !small_ && onDebug);
        details->setVisible(red && n > 0 && !small_);
        details->setText(open ? tr("Less") : tr("Details"));
        details->setToolTip(open ? tr("Hide details") : tr("What the chip's processor and program show: where it stopped, its fault registers, and the program compared with the expected one"));
        if (red) {
            smaller->setText(small_ ? tr("Larger") : tr("Smaller"));
            smaller->setToolTip(small_ ? tr("Show the full banner") : tr("Title only: the banner stays while the chip is crashed"));
        } else {
            smaller->setText(QStringLiteral("✕"));
            smaller->setToolTip(tr("Close: Klipper's message stays in its log; Restart Klipper brings the chip back"));
        }
        smaller->setAccessibleName(red ? smaller->text() : tr("Close"));
        dismiss->setVisible(red && onDismiss);      // (while it is small too)
        QTimer::singleShot(0, this, [this] {
            setFixedHeight(sizeHint().height());
            updateGeometry();
        });
    }

    QJsonObject record, stop;
    QString closedStop;
    bool open = false, small_ = false, restyling = false;
    QLabel *icon, *title, *more;
    QGridLayout *grid;
    QWidget *rowsBox;
    QPushButton *flash, *chips, *copy, *log, *debug, *restartKlipper, *details, *smaller, *dismiss;
};

// "Flash chip "mcu" again": the chip's whole programs from its flash history, the one the record
// preselects (the program the broken file began, else the last whole one), and another file.
// Flash = the Chips view's "Run this one" in place (the chip held, its flash replaced, let go:
// chipsview::use_program). Where the chip has a loader the printer's own updater uses, "Boot
// loader instead". Says before anything is done that the printer's updater is not run and that
// Klipper must be restarted after.
class FlashAgainDialog : public QDialog
{
public:
    QString said;       // what was done, for the window's status line (empty: nothing)

    // ask: the chip's programs read from the core (else given by fake(), for the self-test's picture)
    FlashAgainDialog(const QString &printer, const QJsonObject &record, QWidget *parent, bool ask = true) : QDialog(parent), id(printer), rec(record)
    {
        chip = rec.value(QLatin1String("chip")).toString();
        const QString kname = rec.value(QLatin1String("klipper_name")).toString(chip);
        setWindowTitle(tr("Flash chip \"%1\" again").arg(kname));
        setMinimumWidth(620);
        const shell::Look l = shell::look();
        setStyleSheet(shell::sheet(l));
        auto *v = new QVBoxLayout(this);
        v->setSpacing(10);
        v->setSizeConstraint(QLayout::SetMinimumSize);      // (never smaller than its choices: they come later, from the core)
        const QString board = rec.value(QLatin1String("board")).toString(), part = rec.value(QLatin1String("part")).toString();
        lead = new QLabel(board.isEmpty() && part.isEmpty() ? tr("Choose the complete program to write to the chip:")
                          : tr("The %1's chip%2. Choose the complete program to write to it:").arg(board.isEmpty() ? tr("printer") : board, part.isEmpty() ? QString() : QStringLiteral(", ") + part));
        lead->setWordWrap(true);
        lead->setMinimumWidth(596);         // (the dialog's width: its layout keeps it at least as large as its contents)
        v->addWidget(lead);
        choices = new QVBoxLayout;
        choices->setSpacing(6);
        v->addLayout(choices);
        waiting = new QLabel(tr("Reading the chip's programs…"));
        choices->addWidget(waiting);
        group = new QButtonGroup(this);
        auto *note = new QLabel(tr("Written directly to the chip's flash, as a programmer on its debug pins would, and the chip is reset. The printer's own updater is not run, and nothing on the printer's storage changes. Klipper loses the chip and reports an error until you restart Klipper (offered once the chip is written)."));
        note->setWordWrap(true);
        note->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 7px 10px; }").arg(l.noteBack.name(), l.noteText.name(), l.noteLine.name()));
        v->addWidget(note);
        hint = new QLabel(tr("Or use the printer's own way: <b>Boot loader</b> starts the chip in its boot loader; then run the printer's updater as you did before. The chip stays crashed until you do one or the other - scribbler never flashes it automatically."));
        hint->setWordWrap(true);
        hint->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        v->addWidget(hint);
        auto *foot = new QHBoxLayout;
        boot = new QPushButton(tr("Boot loader instead"));
        boot->setProperty("shell", "plain");
        boot->setEnabled(false);
        foot->addWidget(boot);
        foot->addStretch(1);
        auto *cancel = new QPushButton(tr("Cancel"));
        cancel->setProperty("shell", "plain");
        foot->addWidget(cancel);
        go = new QPushButton(tr("Flash"));
        go->setProperty("shell", "main");
        go->setEnabled(false);
        go->setDefault(true);
        foot->addWidget(go);
        v->addLayout(foot);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(go, &QPushButton::clicked, this, [this] { flashNow(); });
        connect(boot, &QPushButton::clicked, this, [this] { bootNow(); });
        if (ask)
            load();
    }

    // (the self-test's: the choices as given, without asking the core)
    // for the self-test: choose the entry with this stamp (empty: the one chosen already) and press Flash
    void press(const QString &stamp)
    {
        for (QAbstractButton *b : group->buttons())
            if (!stamp.isEmpty() && b->property("stamp").toString() == stamp)
                b->setChecked(true);
        flashNow();
    }

    void fake(const QJsonArray &entries, bool bootOk)
    {
        fill(entries, bootOk, QString());
    }

private:
    void load()
    {
        const QByteArray i = id.toUtf8();
        async(this, [i] {
            const QJsonObject h = take(nvm_chip_flash_json(i.constData(), "{\"op\":\"history\"}"));
            const QJsonObject c = take(nvm_chips_json(i.constData(), "{\"op\":\"status\"}"));
            return QJsonObject{{"history", h}, {"chips", c}}; }, [this](const QJsonObject &r) {
            QJsonArray entries;
            for (const QJsonValue &c : r["history"].toObject()["chips"].toArray())
                if (c.toObject()["chip"].toString() == chip)
                    entries = c.toObject()["entries"].toArray();
            bool bootOk = false;
            QString bootWhy;
            for (const QJsonValue &c : r["chips"].toObject()["chips"].toArray())
                if (c.toObject()["name"].toString() == chip) {
                    const QJsonObject b = c.toObject()["can"].toObject()["boot"].toObject();
                    bootOk = b["ok"].toBool();
                    bootWhy = b["ok"].toBool() ? b["words"].toString() : b["why"].toString();
                }
            fill(entries, bootOk, bootWhy);
        });
    }

    void fill(const QJsonArray &entries, bool bootOk, const QString &bootWhy)
    {
        const shell::Look l = shell::look();
        delete waiting;
        waiting = nullptr;
        const QJsonObject offer = rec.value(QLatin1String("flash_again")).toObject(), prog = rec.value(QLatin1String("program")).toObject();
        const QString pick = offer["stamp"].toString(), why = offer["why"].toString();
        int n = int(entries.size());
        QAbstractButton *chosen = nullptr;
        for (const QJsonValue &v : entries) {
            const QJsonObject e = v.toObject();
            const QString stamp = e["stamp"].toString();
            const bool factory = stamp == "factory" || e["how"].toString() == "factory";
            QString head = e["label"].toString(e["version"].toString());
            if (factory)
                head = tr("From the firmware package (factory)");
            QString tag;
            if (!pick.isEmpty() && stamp.startsWith(pick.left(qMax(8, int(pick.size())))))
                tag = why == "prefix" ? tr("the interrupted program") : why == "last-whole" ? tr("the last complete program") : tr("suggested");
            QStringList second;
            if (e["size"].isDouble())
                second << tr("%1 bytes").arg(QLocale().toString(e["size"].toInteger()));
            // when: the entry's Unix time in this computer's local time (else its words as given)
            if (e["time"].isDouble() && e["time"].toDouble() > 0) {
                const QDateTime at = QDateTime::fromMSecsSinceEpoch(qint64(e["time"].toDouble() * 1000));
                second << (factory ? at.toString(QStringLiteral("yyyy-MM-dd")) : tr("flashed %1 at %2").arg(at.toString(QStringLiteral("yyyy-MM-dd")), at.toString(QStringLiteral("HH:mm"))));
            } else if (!e["date"].toString().isEmpty()) {
                second << (factory ? e["date"].toString() : tr("flashed %1%2").arg(e["date"].toString(), e["time"].toString().isEmpty() ? QString() : tr(" at %1").arg(e["time"].toString().left(5))));
            }
            if (!e["how"].toString().isEmpty() && !factory)
                second << e["how"].toString();
            second << tr("flash history entry %1").arg(n--);
            QString third;
            if (tag == tr("the interrupted program") && prog["size"].isDouble())
                third = tr("The interrupted flash wrote the first %1 bytes of this program.").arg(QLocale().toString(prog["size"].toInteger()));
            if (e["gone"].toBool())
                third = tr("Its file no longer exists, so it cannot be flashed again.");
            QAbstractButton *b = choice(head, tag, second.join(QStringLiteral(" · ")), third, l);
            b->setProperty("stamp", stamp);
            b->setEnabled(!e["gone"].toBool());
            if (!tag.isEmpty() && b->isEnabled())
                chosen = b;
        }
        if (entries.isEmpty()) {
            auto *none = new QLabel(tr("This chip has no flash history (it has not been flashed since the printer was created): it runs the program from the firmware package."));
            none->setWordWrap(true);
            choices->addWidget(none);
            QAbstractButton *b = choice(tr("From the firmware package (factory)"), QString(), QString(), QString(), l);
            b->setProperty("stamp", QStringLiteral("factory"));
        }
        QAbstractButton *other = choice(tr("Another file…"), QString(), tr("a .bin or .hex for this chip"), QString(), l);
        other->setProperty("stamp", QStringLiteral("file"));
        if (!chosen)
            for (QAbstractButton *b : group->buttons())
                if (b->isEnabled() && b != other) {
                    chosen = b;
                    break;
                }
        if (chosen)
            chosen->setChecked(true);
        go->setEnabled(chosen);
        connect(group, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *) { go->setEnabled(group->checkedButton()); });
        boot->setEnabled(bootOk);
        boot->setToolTip(bootWhy);
        hint->setVisible(bootOk);
        // (a wrapped label's minimum is one line: at least what its lines take at the dialog's width, so that
        // the layout's minimum - the dialog's, SetMinimumSize - is what all of it needs)
        const int w = qMax(width(), 620) - layout()->contentsMargins().left() - layout()->contentsMargins().right();
        for (QLabel *q : findChildren<QLabel *>())
            if (q->wordWrap() && q->isVisibleTo(this))
                q->setMinimumHeight(q->heightForWidth(w));
        layout()->activate();
        adjustSize();
    }

    // one choice: a round button with a bold first line (and a tag), and its lines under it
    QAbstractButton *choice(const QString &head, const QString &tag, const QString &second, const QString &third, const shell::Look &l)
    {
        auto *box = new QFrame;
        box->setObjectName(QStringLiteral("flashChoice"));
        box->setStyleSheet(QStringLiteral("QFrame#flashChoice { border: 1px solid %1; border-radius: 6px; }").arg(l.line.name()));
        auto *h = new QHBoxLayout(box);
        h->setContentsMargins(10, 8, 10, 8);
        auto *r = new QRadioButton;
        r->setAccessibleName(head);
        h->addWidget(r, 0, Qt::AlignTop);
        auto *v = new QVBoxLayout;
        v->setSpacing(2);
        auto *t = new QLabel(QStringLiteral("<b>%1</b>%2").arg(head.toHtmlEscaped(), tag.isEmpty() ? QString()
            : QStringLiteral(" &nbsp;<span style=\"background: %1; color: %2;\">&nbsp;%3&nbsp;</span>").arg(l.okBack.name(), l.okText.name(), tag.toHtmlEscaped())));
        v->addWidget(t);
        for (const QString &s : {second, third})
            if (!s.isEmpty()) {
                auto *w = new QLabel(s);        // (one line each, not wrapped: the dialog grows to the longest)
                w->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
                v->addWidget(w);
            }
        h->addLayout(v, 1);
        choices->addWidget(box);
        group->addButton(r);
        // (a click anywhere on the box chooses it)
        box->installEventFilter(this);
        box->setProperty("radio", QVariant::fromValue<QObject *>(r));
        return r;
    }

    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::MouseButtonRelease)
            if (auto *r = qobject_cast<QRadioButton *>(o->property("radio").value<QObject *>()); r && r->isEnabled()) {
                r->setChecked(true);
                go->setEnabled(true);
            }
        return QDialog::eventFilter(o, e);
    }

    void flashNow()
    {
        QAbstractButton *b = group->checkedButton();
        if (!b)
            return;
        const QString stamp = b->property("stamp").toString();
        QJsonObject op{{"chip", chip}, {"now", true}};
        if (stamp == "file") {
            const QString f = QFileDialog::getOpenFileName(this, tr("A program for chip \"%1\"").arg(chip), QString(), tr("Programs (*.bin *.hex);;All files (*)"));
            if (f.isEmpty())
                return;
            op["op"] = QStringLiteral("use-file");
            op["file"] = f;
        } else {
            op["op"] = QStringLiteral("use");
            op["which"] = stamp;
        }
        run(op);
    }

    void bootNow() { run(QJsonObject{{"op", "boot"}, {"chip", chip}}); }

    void run(const QJsonObject &op)
    {
        go->setEnabled(false);
        boot->setEnabled(false);
        setCursor(Qt::BusyCursor);
        const QByteArray i = id.toUtf8(), j = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_chips_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            unsetCursor();
            if (!r["ok"].toBool(true) || r.contains("error")) {
                QString e = r["error"].toString();
                if (e.contains(QLatin1String("no such chips operation")))
                    e = tr("This build can't flash a file that is not yet in the chip's history: choose one of its programs, or install the file with the printer's own updater.");
                QMessageBox::warning(this, windowTitle(), tr("Nothing was flashed: %1").arg(e));
                go->setEnabled(group->checkedButton());
                boot->setEnabled(!boot->toolTip().isEmpty());
                return;
            }
            QStringList lines;
            for (const QJsonValue &v : r["lines"].toArray())
                lines << v.toString();
            said = lines.join(QStringLiteral(" "));
            accept();
        });
    }

    QString id, chip;
    QJsonObject rec;
    QLabel *lead, *waiting = nullptr, *hint;
    QVBoxLayout *choices;
    QButtonGroup *group;
    QPushButton *boot, *go;
};
