// The New printer dialog's part for a Klipper printer of the user's own (models.json "generic": the
// BTT CB1 for now): the card image, the printer.cfg and one Klipper firmware for each [mcu] section,
// each read as soon as it is chosen (nvm_generic_read_json: how Klipper finds the chip, what the file
// is for, whether scribbler can run it), a note when a board is on CAN, and why Create waits.
// What `scribbler create NAME generic-cb1 CARD.img cfg=printer.cfg fw.NAME=klipper.bin ...` takes.
// Under them, before the printer is made: the hardware scribbler reads out of that printer.cfg, as the
// draft of the printer's hardware file has it (nvm_hw_draft_json: `scribbler hw import`) - how many parts
// on which boards, each chip's board with how well it fits and the next best, what is undecided and which
// sections were left unread; "Details…" has all of it.
#pragma once
#include "widgets.h"
#include "shell.h"
#include "hwdialogs.h"
#include <functional>

class GenericFiles : public QObject
{
public:
    explicit GenericFiles(QWidget *parent) : QObject(parent), owner(parent)
    {
        auto fileRow = [this](QLineEdit *&field, const QString &placeholder, const QString &hint, std::function<void()> choose) {
            auto *w = new QWidget;
            auto *v = new QVBoxLayout(w);
            v->setContentsMargins(0, 0, 0, 0);
            v->setSpacing(3);
            auto *h = new QHBoxLayout;
            field = new QLineEdit;
            field->setReadOnly(true);
            field->setPlaceholderText(placeholder);
            auto *b = new QPushButton(tr("Choose…"));
            connect(b, &QPushButton::clicked, this, choose);
            h->addWidget(field, 1);
            h->addWidget(b);
            v->addLayout(h);
            v->addWidget(hintLabel(hint));
            return w;
        };
        // the operating system: a card image found in the firmware folder (`os_choice`), or one of the user's own
        cardRow = new QWidget;
        {
            auto *v = new QVBoxLayout(cardRow);
            v->setContentsMargins(0, 0, 0, 0);
            v->setSpacing(3);
            cardBox = new QComboBox;
            cardBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
            connect(cardBox, &QComboBox::activated, this, [this](int i) { chooseCard(i); });
            auto *h = new QHBoxLayout;
            h->addWidget(cardBox);
            h->addStretch(1);
            v->addLayout(h);
            cardHint = hintLabel(QString());
            v->addWidget(cardHint);
        }
        cfgRow = fileRow(cfg, tr("No file chosen"),
                         tr("Copied onto the card once, when the printer is made, just as you'd copy it yourself. scribbler never changes it after that - edit it on the printer, in Mainsail or Fluidd."),
                         [this] {
                             const QString f = QFileDialog::getOpenFileName(owner, tr("The printer's printer.cfg"), lastDir(), tr("Klipper configuration (*.cfg);;All files (*)"));
                             if (!f.isEmpty())
                                 setCfg(f);
                         });
        fwRow = new QWidget;
        auto *fv = new QVBoxLayout(fwRow);
        fv->setContentsMargins(0, 0, 0, 0);
        fv->setSpacing(3);
        chipsFrame = new QFrame;
        chipsFrame->setFrameShape(QFrame::StyledPanel);
        chipsLayout = new QVBoxLayout(chipsFrame);
        chipsLayout->setContentsMargins(8, 6, 8, 6);
        fv->addWidget(chipsFrame);
        fwHint = hintLabel(QString());
        fv->addWidget(fwHint);
        // the note for a board on CAN: amber, with what to write on the card ("Show how")
        canNote = new QFrame;
        canNote->setObjectName("canNote");
        auto *cv = new QVBoxLayout(canNote);
        cv->setContentsMargins(10, 7, 10, 7);
        canText = new QLabel;
        canText->setWordWrap(true);
        canText->setTextFormat(Qt::RichText);
        connect(canText, &QLabel::linkActivated, this, [this] { how->setVisible(!how->isVisible()); });
        cv->addWidget(canText);
        how = new QLabel(QStringLiteral("# /etc/network/interfaces.d/can0\nallow-hotplug can0\niface can0 can static\n    bitrate 1000000\n"
                                        "    up ip link set can0 txqueuelen 1024\n\nifup can0"));
        how->setTextInteractionFlags(Qt::TextSelectableByMouse);
        how->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        how->setContentsMargins(8, 6, 8, 6);
        how->setAutoFillBackground(true);
        how->hide();
        cv->addWidget(how);
        // what the draft of the hardware file says: a few lines, and the rest behind "Details…"
        draftRow = new QFrame;
        draftRow->setObjectName("draftRow");
        auto *dv = new QVBoxLayout(draftRow);
        dv->setContentsMargins(10, 7, 10, 7);
        dv->setSpacing(4);
        draftText = new QLabel;
        draftText->setWordWrap(true);
        draftText->setTextFormat(Qt::RichText);
        connect(draftText, &QLabel::linkActivated, this, [this] { draftDetails(); });
        dv->addWidget(draftText);
        restyle();
        show();
    }

    // Its rows into the dialog's form, under the given row; shown or hidden together (`setShown`).
    void addTo(QFormLayout *form, int row)
    {
        form->insertRow(row, tr("Operating system"), cardRow);
        form->insertRow(row + 1, tr("printer.cfg"), cfgRow);
        form->insertRow(row + 2, tr("Firmware"), fwRow);
        form->insertRow(row + 3, QString(), canNote);
        form->insertRow(row + 4, tr("Hardware"), draftRow);
        for (QWidget *w : QList<QWidget *>{cardRow, cfgRow, fwRow, canNote, draftRow})
            rows << w << form->labelForField(w);
        draftLabel = form->labelForField(draftRow);
        // Wrapped texts: the form gives a row the height its text needs at the form's whole width, so the row has to be
        // that wide. One that is not "expanding" stays at its narrower hint and loses lines (on macOS every row does,
        // unless the form is told otherwise).
        for (QWidget *w : {fwRow, static_cast<QWidget *>(draftRow)})
            w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        if (form->fieldGrowthPolicy() == QFormLayout::FieldsStayAtSizeHint)
            form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    }

    // The model the printer is made as (models.json's id: the import prefers its boards among equals)
    void setModel(const QString &id)
    {
        if (model == id)
            return;
        model = id;
        if (!model.isEmpty() && !cfg->text().isEmpty())
            read();
    }

    void setShown(bool on)
    {
        shown = on;
        for (QWidget *w : std::as_const(rows))
            if (w)
                w->setVisible(on);
        canNote->setVisible(on && onCan);
        setDraftShown();
    }

    // The operating systems found for the model (its "systems"): the card images in the firmware folder, then "Your own
    // card image..."; the default chosen. Asked again with each pick of the dialog: refilled when they change.
    void setSystems(const QJsonArray &systems)
    {
        if (systems == shownSystems)
            return;
        shownSystems = systems;
        cardBox->clear();
        cardPath.clear();
        cardOs.clear();
        QString missing;
        for (const auto &v : systems) {
            const QJsonObject e = v.toObject();
            if (e["where"].toString() == "here")
                cardBox->addItem(e["name"].toString(), QStringList{e["file"].toString(), e["id"].toString()});
            else if (e["where"].toString() == "missing")
                missing = e["note"].toString();
        }
        cardBox->addItem(tr("Your own card image..."), QStringList{QStringLiteral("?"), QString()});
        int at = 0;
        for (int i = 0; i < systems.size(); i++)
            if (systems.at(i).toObject()["default"].toBool() && cardBox->findText(systems.at(i).toObject()["name"].toString()) >= 0)
                at = cardBox->findText(systems.at(i).toObject()["name"].toString());
        cardBox->setCurrentIndex(at);
        const QStringList d = cardBox->currentData().toStringList();
        if (d.value(0) != "?")
            setCard(d.value(0), d.value(1), false);
        cardHint->setText(cardBox->count() > 1 ? tr("The system on the printer's SD card. The printer gets its own copy; the file is never changed.")
                                                : tr("The file you'd write to the printer's SD card. The printer gets its own copy; your file is never changed. %1").arg(missing));
        if (changed)
            changed();
    }

    // The card image (create's source; empty when it is one of the systems found: osId), and create's options: cfg=FILE, fw.NAME=FILE.
    QString image() const { return cardPath; }
    QString osId() const { return cardOs; }
    QJsonObject options() const
    {
        QJsonObject o;
        o["cfg"] = cfgPath;
        for (auto it = fw.begin(); it != fw.end(); ++it)
            if (!it.value().isEmpty() && names.contains(it.key()))
                o["fw." + it.key()] = it.value();
        return o;
    }

    // Why Create waits, in a few words (empty: ready).
    QString waiting() const
    {
        if (cardPath.isEmpty() && cfg->text().isEmpty())
            return tr("Choose a card image and a printer.cfg.");
        if (cardPath.isEmpty())
            return tr("Choose a card image.");
        if (cfg->text().isEmpty())
            return tr("Choose a printer.cfg.");
        if (!error.isEmpty())
            return error;
        if (names.isEmpty())
            return tr("Reading printer.cfg…");
        for (const QString &n : names)
            if (fw.value(n).isEmpty())
                return tr("%1 has no firmware yet.").arg(n);
        for (const QString &n : names)
            if (!problems.value(n).isEmpty())
                return tr("%1: %2").arg(n, problems.value(n));
        return QString();
    }

    std::function<void()> changed;      // (the dialog's Create and its reason follow)

    // For the selftest (NewPrinterDialog::play): "card PATH", "cfg PATH", "fw NAME PATH", as if chosen in the file dialog.
    bool play(const QString &what, const QString &arg)
    {
        if (what == "card")
            ownCard(arg);
        else if (what == "cfg")
            setCfg(arg);
        else if (what == "fw")
            setFirmware(arg.section(' ', 0, 0), arg.section(' ', 1));
        else if (what == "details")         // the draft's "Details…" (closed by "sheet press Close")
            QTimer::singleShot(0, this, [this] { draftDetails(); });
        else if (what == "sheet") {
            if (auto *s = dynamic_cast<hwk::Sheet *>(QApplication::activeModalWidget()))
                s->play(arg.section(' ', 0, 0), arg.section(' ', 1));
        } else
            return false;
        return true;
    }

private:
    QLabel *hintLabel(const QString &text)
    {
        auto *l = new QLabel(text);
        l->setWordWrap(true);
        hints << l;
        return l;
    }

    // The colours of the moment (light or dark): the hints, the CAN note
    void restyle()
    {
        const shell::Look l = shell::look();
        for (QLabel *h : std::as_const(hints)) {
            QPalette p = h->palette();
            p.setColor(QPalette::WindowText, l.softer);
            h->setPalette(p);
        }
        canNote->setStyleSheet(QStringLiteral("QFrame#canNote { background: %1; border-left: 3px solid %2; border-radius: 3px; }").arg(l.noteBack.name(), l.waitText.name()));
        draftRow->setStyleSheet(QStringLiteral("QFrame#draftRow { border: 1px solid %1; border-radius: 3px; } QFrame#draftRow QLabel { color: %2; }").arg(l.line.name(), l.text.name()));
        canText->setText(tr("<span style=\"color:%1\"><b>One board is on CAN.</b></span> <span style=\"color:%2\">As on a real CB1, bring up can0 on the printer "
                            "once it runs - in its Shell tab or over adb - then restart Klipper. scribbler doesn't write it for you: the only file it "
                            "puts on your card is your printer.cfg.</span> <a href=\"#how\" style=\"color:%3\">Show how</a>")
                             .arg(l.waitText.name(), l.noteText.name(), l.link.name()));
        QPalette p = how->palette();
        p.setColor(QPalette::Window, l.dark ? l.window.darker(130) : QColor(Qt::white));
        p.setColor(QPalette::WindowText, l.text);
        how->setPalette(p);
    }

    static QString lastDir() { return QSettings().value("new-printer/generic-dir").toString(); }
    static void keepDir(const QString &f) { QSettings().setValue("new-printer/generic-dir", QFileInfo(f).absolutePath()); }

    // A card image: one of the systems found (`os`, its id) or the user's own (os empty; `keep`: its folder is the next file dialog's)
    void setCard(const QString &f, const QString &os = QString(), bool keep = true)
    {
        if (keep)
            keepDir(f);
        cardPath = QDir::toNativeSeparators(f);
        cardOs = os;
        cardBox->setToolTip(cardPath);
        if (changed)
            changed();
    }
    // The user's own card image, put in the menu before "Your own card image..."
    void ownCard(const QString &f)
    {
        const int at = cardBox->count() - 1;
        cardBox->insertItem(at, QFileInfo(f).fileName(), QStringList{f, QString()});
        cardBox->setCurrentIndex(at);
        setCard(f);
    }
    void chooseCard(int i)
    {
        const QStringList d = cardBox->itemData(i).toStringList();
        if (d.value(0) != "?")
            return setCard(d.value(0), d.value(1));
        const QString f = QFileDialog::getOpenFileName(owner, tr("The card image"), lastDir(), tr("Card images (*.img);;All files (*)"));
        if (!f.isEmpty())
            return ownCard(f);
        // (nothing chosen: back to what was)
        for (int j = 0; j < cardBox->count(); j++)
            if (QDir::toNativeSeparators(cardBox->itemData(j).toStringList().value(0)) == cardPath && !cardPath.isEmpty())
                cardBox->setCurrentIndex(j);
    }
    void setCfg(const QString &f)
    {
        keepDir(f);
        cfgPath = QDir::toNativeSeparators(f);
        cfg->setText(QFileInfo(f).fileName());
        cfg->setToolTip(cfgPath);
        names.clear();
        chips = QJsonArray();
        error.clear();
        draft = QJsonObject();
        read();
    }
    void setFirmware(const QString &chip, const QString &f)
    {
        keepDir(f);
        fw[chip] = QDir::toNativeSeparators(f);
        read();
    }

    // printer.cfg and the firmware files read again (off the window's thread); the rows follow
    void read()
    {
        if (cfg->text().isEmpty())
            return show();
        QJsonObject o;
        for (auto it = fw.begin(); it != fw.end(); ++it)
            o["fw." + it.key()] = it.value();
        const QByteArray c = cfgPath.toUtf8(), j = QJsonDocument(o).toJson(QJsonDocument::Compact);
        const int asked = ++reads;
        async(this, [c, j] { return take(nvm_generic_read_json(c.constData(), j.constData())); }, [this, asked](const QJsonObject &r) {
            if (asked != reads)
                return;     // (a newer read is on its way)
            error = r["ok"].toBool() ? QString() : r["error"].toString();
            chips = r["chips"].toArray();
            show();
        });
        // ... and the hardware the draft of its hardware file reads out of it
        o["model"] = model;
        const QByteArray d = QJsonDocument(o).toJson(QJsonDocument::Compact);
        drafting = true;
        async(this, [c, d] { return take(nvm_hw_draft_json(c.constData(), d.constData())); }, [this, asked](const QJsonObject &r) {
            if (asked != reads)
                return;
            drafting = false;
            draft = r;
            showDraft();
        });
        show();
    }

    static QString count(int n, const QString &one, const QString &many) { return n == 1 ? one : many.arg(n); }

    // "21 of 23 lines of the configuration are on its connectors" -> "21 of its 23 pins are on this board's connectors"
    static QString fitWords(const QString &fit)
    {
        static const QRegularExpression counted(QStringLiteral("^(\\d+) of (\\d+) lines of the configuration are on its connectors$"));
        const auto m = counted.match(fit);
        return m.hasMatch() ? tr("%1 of its %2 pins in printer.cfg are on this board's connectors").arg(m.captured(1), m.captured(2)) : fit;
    }
    static QString boardWords(const QJsonObject &c, const char *key)
    {
        const QString id = c[QLatin1String(key)].toString();
        return c[QLatin1String(key) + QStringLiteral("_name")].toString(id);
    }
    // how many values the draft marks, in words: "5 guessed, 4 inferred, 5 taken from printer.cfg"
    QStringList markedWords(int *total = nullptr) const
    {
        const QJsonObject marks = draft["marks"].toObject();
        QStringList out;
        int n = 0;
        for (const auto &m : {qMakePair(QStringLiteral("guessed"), tr("%1 guessed")), qMakePair(QStringLiteral("inferred"), tr("%1 inferred")),
                              qMakePair(QStringLiteral("from-config"), tr("%1 read from printer.cfg"))})
            if (marks[m.first].toInt() > 0) {
                out << m.second.arg(marks[m.first].toInt());
                n += marks[m.first].toInt();
            }
        if (total)
            *total = n;
        return out;
    }

    // (its label with it: no "Hardware" beside nothing before there is a printer.cfg)
    void setDraftShown()
    {
        const bool on = shown && !cfg->text().isEmpty() && error.isEmpty() && (drafting || !draft.isEmpty());
        draftRow->setVisible(on);
        if (draftLabel)
            draftLabel->setVisible(on);
    }

    // The draft in a few lines: what was recognised, each chip's board, what to check, what was left unread
    void showDraft()
    {
        const shell::Look l = shell::look();
        setDraftShown();
        if (draft.isEmpty()) {
            draftText->setText(QStringLiteral("<span style=\"color:%1\">%2</span>").arg(l.softer.name(), tr("Reading the hardware out of printer.cfg…")));
            return;
        }
        if (!draft["ok"].toBool()) {
            draftText->setText(QStringLiteral("<span style=\"color:%1\">%2</span>")
                                   .arg(l.waitText.name(), tr("The hardware could not be read out of this printer.cfg: %1").arg(draft["error"].toString().toHtmlEscaped())));
            return;
        }
        QStringList lines;
        lines << tr("<b>Recognised:</b> %1 on %2.").arg(count(draft["parts"].toInt(), tr("1 part"), tr("%1 parts")), count(draft["boards"].toInt(), tr("1 board"), tr("%1 boards")));
        for (const auto &v : draft["chips"].toArray()) {
            const QJsonObject c = v.toObject();
            QString line = tr("<b>%1:</b> %2").arg(c["chip"].toString().toHtmlEscaped(), boardWords(c, "board").toHtmlEscaped());
            if (!c["fit"].toString().isEmpty())
                line += QStringLiteral(" <span style=\"color:%1\">· %2</span>").arg(l.softer.name(), fitWords(c["fit"].toString()).toHtmlEscaped());
            if (!c["runner_up"].toString().isEmpty())
                line += QStringLiteral(" <span style=\"color:%1\">· %2</span>").arg(l.softer.name(), tr("next best: %1").arg(boardWords(c, "runner_up")).toHtmlEscaped());
            lines << line;
        }
        int marked = 0;
        const QStringList marks = markedWords(&marked);
        const int undecided = int(draft["undecided"].toArray().size()), unread = int(draft["unread"].toArray().size());
        QStringList check;
        if (undecided)
            check << count(undecided, tr("1 thing undecided"), tr("%1 things undecided"));
        if (marked)
            check << tr("%1 (%2)").arg(count(marked, tr("1 value worth a look"), tr("%1 values worth a look")), marks.join(QStringLiteral(", ")));
        if (!check.isEmpty())
            lines << QStringLiteral("<span style=\"color:%1\"><b>%2</b> %3.</span>").arg(l.waitText.name(), tr("To check:"), check.join(QStringLiteral("; ")).toHtmlEscaped());
        if (unread) {
            QStringList sections;
            for (const auto &u : draft["unread"].toArray())
                sections << QStringLiteral("[%1]").arg(u.toObject()["section"].toString());
            lines << QStringLiteral("<span style=\"color:%1\"><b>%2</b> %3.</span>")
                         .arg(l.waitText.name(), tr("Left unread:"), sections.join(QStringLiteral(", ")).toHtmlEscaped());
        }
        lines << QStringLiteral("<span style=\"color:%1\">%2</span> <a href=\"#details\" style=\"color:%3\">%4</a>")
                     .arg(l.softer.name(), tr("This is the hardware the printer starts with. You can review and correct it on its Hardware page once it's made."),
                          l.link.name(), tr("Details…"));
        draftText->setText(lines.join(QStringLiteral("<br>")));
    }

    // Everything the draft says, in a sheet
    void draftDetails()
    {
        if (!draft["ok"].toBool())
            return;
        using namespace hwk;
        const shell::Look l = shell::look();
        Sheet s(owner, QObject::tr("The hardware read from %1").arg(draft["from"].toString(cfg->text())), 700);
        auto head = [&s, &l](const QString &t) {
            auto *w = words(t, l.text, QFont::DemiBold);
            w->setContentsMargins(0, 6, 0, 0);
            s.body->addWidget(w);
        };
        auto bullet = [&s](const QString &t, const QColor &c) {
            auto *w = words(QStringLiteral("•  ") + t, c);
            w->setTextInteractionFlags(Qt::TextSelectableByMouse);
            s.body->addWidget(w);
        };
        int marked = 0;
        const QStringList marks = markedWords(&marked);
        s.body->addWidget(words(QObject::tr("%1 on %2 were recognised.").arg(count(draft["parts"].toInt(), QObject::tr("1 part"), QObject::tr("%1 parts")),
                                                                              count(draft["boards"].toInt(), QObject::tr("1 board"), QObject::tr("%1 boards")))
                                + (marked ? QStringLiteral(" ") + QObject::tr("%1: %2. Each is marked in the hardware file until you confirm or change it.")
                                                                        .arg(count(marked, QObject::tr("1 value is worth a look"), QObject::tr("%1 values are worth a look")),
                                                                             marks.join(QStringLiteral(", ")))
                                          : QString()),
                                l.text));
        head(QObject::tr("Boards"));
        for (const auto &v : draft["chips"].toArray()) {
            const QJsonObject c = v.toObject();
            auto *card = new QFrame;
            card->setObjectName(QStringLiteral("shellCard"));
            auto *cv = new QVBoxLayout(card);
            cv->setContentsMargins(12, 8, 12, 8);
            cv->setSpacing(3);
            cv->addWidget(rich(QStringLiteral("<b>%1</b> <span style=\"color: %2;\">· %3 (%4)</span>")
                                   .arg(c["chip"].toString().toHtmlEscaped(), l.softer.name(), c["family"].toString().toUpper().toHtmlEscaped(),
                                        QObject::tr("told by %1").arg(c["family_by"].toString()).toHtmlEscaped()), l.text));
            cv->addWidget(words(QObject::tr("Board: %1 (%2)").arg(boardWords(c, "board"), fitWords(c["fit"].toString())), l.text));
            if (!c["runner_up"].toString().isEmpty())
                cv->addWidget(words(QObject::tr("Next best: %1").arg(boardWords(c, "runner_up")), l.soft));
            s.body->addWidget(card);
        }
        const QJsonArray undecided = draft["undecided"].toArray(), unread = draft["unread"].toArray(), notCarried = draft["not_carried"].toArray();
        if (!undecided.isEmpty()) {
            head(QObject::tr("Undecided (%1)").arg(undecided.size()));
            for (const auto &u : undecided)
                bullet(u.toObject()["what"].toString(), l.text);
        }
        if (!unread.isEmpty()) {
            head(QObject::tr("Left unread (%1)").arg(unread.size()));
            for (const auto &x : unread) {
                const QJsonObject u = x.toObject();
                QStringList pins;
                for (const auto &p : u["pins"].toArray())
                    pins << p.toString();
                bullet(QStringLiteral("[%1]: %2%3").arg(u["section"].toString(), u["why"].toString(), pins.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(pins.join(QStringLiteral("; ")))), l.text);
            }
        }
        if (!notCarried.isEmpty()) {
            head(QObject::tr("Simulated, but not in the hardware file yet (%1)").arg(notCarried.size()));
            for (const auto &x : notCarried)
                bullet(QStringLiteral("%1: %2").arg(x.toObject()["what"].toString(), x.toObject()["why"].toString()), l.text);
        }
        // (what the reading of printer.cfg assumed: the import's own lines)
        QStringList assumed;
        for (const auto &x : draft["said"].toArray())
            if (x.toString().startsWith(QStringLiteral("guessed by cfg.rs: ")))
                assumed << x.toString().mid(19);
        if (!assumed.isEmpty()) {
            head(QObject::tr("Assumed"));
            for (const QString &a : std::as_const(assumed))
                bullet(a.left(1).toUpper() + a.mid(1), l.text);
        }
        s.body->addWidget(words(QObject::tr("Nothing is written yet. When the printer is made this becomes its hardware file, as a draft: its Hardware page lists these things for you to confirm or correct. printer.cfg is only read."),
                                l.softer));
        auto *close = s.addButton(QObject::tr("Close"), "main");
        QObject::connect(close, &QPushButton::clicked, &s, &QDialog::accept);
        s.fit(720);
        s.exec();
    }

    // The chip rows, the hint and the CAN note, as the last read has them
    void show()
    {
        while (QLayoutItem *it = chipsLayout->takeAt(0)) {
            if (it->widget())
                it->widget()->deleteLater();
            delete it;
        }
        const shell::Look l = shell::look();
        names.clear();
        problems.clear();
        onCan = false;
        for (const auto &v : chips) {
            const QJsonObject c = v.toObject();
            const QString n = c["name"].toString();
            names << n;
            onCan = onCan || c["on_can"].toBool();
            auto *row = new QWidget;
            auto *g = new QGridLayout(row);
            g->setContentsMargins(0, 4, 0, 4);
            g->setHorizontalSpacing(10);
            g->setVerticalSpacing(3);
            auto *name = new QLabel(QStringLiteral("<b>%1</b>").arg(n.toHtmlEscaped()));
            name->setMinimumWidth(70);
            g->addWidget(name, 0, 0, Qt::AlignTop);
            auto *field = new QLineEdit(QFileInfo(fw.value(n)).fileName());
            field->setToolTip(fw.value(n));
            field->setReadOnly(true);
            field->setPlaceholderText(tr("No file chosen"));
            auto *b = new QPushButton(tr("Choose…"));
            connect(b, &QPushButton::clicked, this, [this, n] {
                const QString f = QFileDialog::getOpenFileName(owner, tr("The Klipper firmware for %1").arg(n), lastDir(), tr("Klipper firmware (*.bin);;All files (*)"));
                if (!f.isEmpty())
                    setFirmware(n, f);
            });
            auto *h = new QHBoxLayout;
            h->addWidget(field, 1);
            h->addWidget(b);
            g->addLayout(h, 0, 1);
            const QString where = c["on_can"].toBool() ? tr("Klipper finds it on CAN, uuid %1").arg(c["canbus_uuid"].toString())
                                  : !c["serial"].toString().isEmpty() ? tr("Klipper finds it at %1").arg(c["serial"].toString())
                                                                      : tr("printer.cfg doesn't say where Klipper finds it");
            auto *w = new QLabel(where);
            w->setWordWrap(true);
            QPalette wp = w->palette();
            wp.setColor(QPalette::WindowText, l.softer);
            w->setPalette(wp);
            g->addWidget(w, 1, 1);
            QString found;
            QColor colour = l.waitText;
            if (fw.value(n).isEmpty()) {
                found = tr("Needs the Klipper firmware you built for this board (make menuconfig, then make: out/klipper.bin).");
            } else if (!c.contains("mcu") && !c.contains("problem")) {
                found = tr("Reading…");
                colour = l.softer;
            } else if (!c["problem"].toString().isEmpty()) {
                found = c["problem"].toString();
                problems[n] = found;
            } else {
                const QString what = c["board"].toString().isEmpty() ? c["mcu"].toString().toUpper() : c["board"].toString();
                found = c["on_can"].toBool() ? tr("✓ %1, on CAN through a USB-CAN adapter").arg(what) : tr("✓ %1, on USB").arg(what);
                colour = l.okText;
            }
            auto *f = new QLabel(found);
            f->setWordWrap(true);
            QPalette fp = f->palette();
            fp.setColor(QPalette::WindowText, colour);
            f->setPalette(fp);
            g->addWidget(f, 2, 1);
            if (chipsLayout->count() > 0) {
                auto *line = new QFrame;
                line->setFrameShape(QFrame::HLine);
                line->setFrameShadow(QFrame::Plain);
                chipsLayout->addWidget(line);
            }
            chipsLayout->addWidget(row);
        }
        chipsFrame->setVisible(!chips.isEmpty());
        fwHint->setText(chips.isEmpty() ? (error.isEmpty() ? tr("Choose your printer.cfg first: there's one firmware file for each [mcu] section in it.") : error)
                                        : tr("One row for each [mcu] section in your printer.cfg. The chip is read from each firmware file, so a file built for the wrong board is caught here."));
        canNote->setVisible(shown && onCan);
        showDraft();
        if (changed)
            changed();
    }

    QWidget *owner;
    QWidget *cardRow, *cfgRow, *fwRow;
    QLineEdit *cfg;
    QComboBox *cardBox;
    QLabel *cardHint;
    QString cardPath, cfgPath;          // (the fields show the files' names; these are the files)
    QString cardOs;                     // the card image's system id, when it is one found (create's os=)
    QJsonArray shownSystems;            // the systems the menu was filled from
    QFrame *chipsFrame, *canNote, *draftRow;
    QLabel *draftText;
    QPointer<QWidget> draftLabel;       // the form's "Hardware" beside draftRow
    QString model;                      // the model the printer is made as
    QJsonObject draft;                  // the last draft of its hardware file (nvm_hw_draft_json)
    bool drafting = false;
    QVBoxLayout *chipsLayout;
    QLabel *fwHint, *canText, *how;
    QList<QLabel *> hints;
    QList<QPointer<QWidget>> rows;
    QMap<QString, QString> fw;          // firmware chosen, by the chip's name in printer.cfg
    QJsonArray chips;                   // the last read (nvm_generic_read_json)
    QStringList names;
    QMap<QString, QString> problems;
    QString error;
    int reads = 0;
    bool shown = false, onCan = false;
};
