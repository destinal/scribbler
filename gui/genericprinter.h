// The New printer dialog's part for a Klipper printer of the user's own (models.json "generic": the
// BTT CB1 for now): the card image, the printer.cfg and one Klipper firmware for each [mcu] section,
// each read as soon as it is chosen (nvm_generic_read_json: how Klipper finds the chip, what the file
// is for, whether scribbler can run it), a note when a board is on CAN, and why Create waits.
// What `scribbler create NAME generic-cb1 CARD.img cfg=printer.cfg fw.NAME=klipper.bin ...` takes.
#pragma once
#include "widgets.h"
#include "shell.h"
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
        cardRow = fileRow(card, tr("No file chosen"),
                          tr("The file you'd write to the CB1's SD card: BTT's CB1 image or MainsailOS for the CB1. The printer gets its own copy; your file is never changed."),
                          [this] {
                              const QString f = QFileDialog::getOpenFileName(owner, tr("The card image"), lastDir(), tr("Card images (*.img);;All files (*)"));
                              if (!f.isEmpty())
                                  setCard(f);
                          });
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
        restyle();
        show();
    }

    // Its rows into the dialog's form, under the given row; shown or hidden together (`setShown`).
    void addTo(QFormLayout *form, int row)
    {
        form->insertRow(row, tr("Card image"), cardRow);
        form->insertRow(row + 1, tr("printer.cfg"), cfgRow);
        form->insertRow(row + 2, tr("Firmware"), fwRow);
        form->insertRow(row + 3, QString(), canNote);
        for (QWidget *w : QList<QWidget *>{cardRow, cfgRow, fwRow, canNote})
            rows << w << form->labelForField(w);
    }

    void setShown(bool on)
    {
        shown = on;
        for (QWidget *w : std::as_const(rows))
            if (w)
                w->setVisible(on);
        canNote->setVisible(on && onCan);
    }

    // The card image (create's source), and create's options: cfg=FILE, fw.NAME=FILE.
    QString image() const { return cardPath; }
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
        if (card->text().isEmpty() && cfg->text().isEmpty())
            return tr("Choose a card image and a printer.cfg.");
        if (card->text().isEmpty())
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
            setCard(arg);
        else if (what == "cfg")
            setCfg(arg);
        else if (what == "fw")
            setFirmware(arg.section(' ', 0, 0), arg.section(' ', 1));
        else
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

    void setCard(const QString &f)
    {
        keepDir(f);
        cardPath = QDir::toNativeSeparators(f);
        card->setText(QFileInfo(f).fileName());
        card->setToolTip(cardPath);
        if (changed)
            changed();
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
        show();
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
        if (changed)
            changed();
    }

    QWidget *owner;
    QWidget *cardRow, *cfgRow, *fwRow;
    QLineEdit *card, *cfg;
    QString cardPath, cfgPath;          // (the fields show the files' names; these are the files)
    QFrame *chipsFrame, *canNote;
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
