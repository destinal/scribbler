// "Debug chip …": a debugger on one of the printer's emulated chips, as an SWD probe on its debug
// pins would be (scribbler_core::chipdebug, `scribbler chips ID debug CHIP`): QEMU's gdb server in
// that chip's emulator, on a port of this computer only (127.0.0.1), added while the chip runs.
// The dialog shows the line to paste into a terminal - the same one the command prints - with the
// program's ELF where scribbler knows one, and what the chip is doing (halted by the debugger,
// held at its reset ...). From the Chips view's "Debug…" and from the crash banner (a chip that
// locked up keeps its memory and registers: gdb reads them).
#pragma once
#include "shell.h"
#include "widgets.h"
#include "klipperrestart.h"

class ChipDebugDialog : public QDialog
{
public:
    // the dialog for a chip, one at a time per chip (shown again if open)
    static ChipDebugDialog *open(const QString &printer, const QString &chip, bool crashed, QWidget *parent)
    {
        static QHash<QString, QPointer<ChipDebugDialog>> shown;
        const QString key = printer + "|" + chip;
        ChipDebugDialog *d = shown.value(key);
        if (!d) {
            d = new ChipDebugDialog(printer, chip, crashed, parent);
            d->setAttribute(Qt::WA_DeleteOnClose);
            shown.insert(key, d);
        }
        d->show();
        d->raise();
        d->activateWindow();
        return d;
    }

    ChipDebugDialog(const QString &printer, const QString &chip, bool crashed, QWidget *parent) : QDialog(parent), id(printer), chip(chip)
    {
        setWindowTitle(tr("Debug chip \"%1\"").arg(chip));
        setMinimumWidth(640);
        const shell::Look l = shell::look();
        setStyleSheet(shell::sheet(l));
        auto *v = new QVBoxLayout(this);
        v->setSpacing(10);
        auto *lead = label(tr("Starts QEMU's gdb server for this chip - like an SWD probe on its debug pins - on a port of this computer only (127.0.0.1). "
                              "It is added while the chip runs: nothing restarts, and nothing changes until gdb halts the chip."));
        v->addWidget(lead);
        if (crashed) {
            auto *c = label(tr("This chip has crashed. Its processor stopped where it failed, and its memory and registers are kept as they were: "
                               "gdb can read them (info registers, x/16xw $sp; with the program's ELF also bt and source lines). gdb can't make it run again: "
                               "a locked-up processor stays locked up until the chip is reset or flashed, so stepi and continue just wait (press Ctrl+C)."));
            c->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 10px; }")
                                 .arg(l.badBack.name(), l.badText.name(), l.badLine.name()));
            v->addWidget(c);
        }

        auto *form = new QFormLayout;
        form->setLabelAlignment(Qt::AlignLeft);
        port = new QSpinBox;
        port->setRange(0, 65535);
        port->setSpecialValueText(tr("First free from 3333"));
        port->setValue(0);
        port->setAccessibleName(tr("Port"));
        form->addRow(tr("Port (127.0.0.1):"), port);
        wait = new QCheckBox(tr("Reset the chip and hold it until gdb continues"));
        wait->setToolTip(tr("To follow the program from its first instruction. Klipper loses the chip in the meantime."));
        form->addRow(QString(), wait);
        v->addLayout(form);

        auto *row = new QHBoxLayout;
        command = new QLineEdit;
        command->setReadOnly(true);
        command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        command->setPlaceholderText(tr("The command to paste into a terminal appears here"));
        command->setAccessibleName(tr("Command to paste into a terminal"));
        row->addWidget(command, 1);
        copy = new QPushButton(tr("Copy"));
        copy->setProperty("shell", "plain");
        copy->setEnabled(false);
        row->addWidget(copy);
        v->addLayout(row);
        elf = label(QString());
        elf->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
        elf->hide();
        v->addWidget(elf);
        state = label(QString());
        state->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 10px; }")
                                 .arg(l.noteBack.name(), l.noteText.name(), l.noteLine.name()));
        state->hide();
        v->addWidget(state);
        auto *faithful = label(tr("Halting the chip in gdb stops its processor and clock, as a real probe does. Klipper may lose the chip "
                                  "(\"Timer too close\", \"Lost communication with MCU\") as on a real board; Restart Klipper brings it back. "
                                  "Stopping the debugger lets a halted chip run again."));
        faithful->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
        v->addWidget(faithful);

        auto *buttons = new QHBoxLayout;
        start = new QPushButton(tr("Start debugger"));
        start->setProperty("shell", "primary");
        off = new QPushButton(tr("Stop debugger"));
        off->setProperty("shell", "plain");
        off->setEnabled(false);
        auto *close = new QPushButton(tr("Close"));
        close->setProperty("shell", "plain");
        buttons->addWidget(start);
        buttons->addWidget(off);
        auto *restartKlipper = klipperrestart::button(id, this, [this](const QString &line, bool) {
            state->setText(line);
            state->show();
        });
        restartKlipper->setProperty("shell", "plain");
        buttons->addWidget(restartKlipper);
        buttons->addStretch(1);
        buttons->addWidget(close);
        v->addLayout(buttons);

        connect(copy, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(command->text()); copy->setText(tr("Copied")); QTimer::singleShot(1500, copy, [this] { copy->setText(tr("Copy")); }); });
        connect(start, &QPushButton::clicked, this, [this] { ask(false); });
        connect(off, &QPushButton::clicked, this, [this] { ask(true); });
        connect(close, &QPushButton::clicked, this, &QDialog::close);
        timer.setInterval(2000);
        connect(&timer, &QTimer::timeout, this, [this] { look(); });
        timer.start();
        look(true);
    }

    // (the self-test: the debugger put on, as if pressed)
    void press(bool hold)
    {
        wait->setChecked(hold);
        ask(false);
    }

private:
    static QLabel *label(const QString &t)
    {
        auto *w = new QLabel(t);
        w->setWordWrap(true);
        w->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return w;
    }

    // what the chip and its debugger are doing; first: a debugger that is on already gets its line
    void look(bool first = false)
    {
        if (looking)
            return;
        looking = true;
        const QByteArray i = id.toUtf8();
        const QString name = chip;
        async(this, [i, name] {
            const QJsonObject s = take(nvm_chips_json(i.constData(), "{\"op\":\"status\"}"));
            for (const QJsonValue &c : s["chips"].toArray())
                if (c.toObject()["name"].toString() == name)
                    return c.toObject();
            return QJsonObject{{"error", s["error"].toString()}};
        }, [this, first](const QJsonObject &c) {
            looking = false;
            const QJsonObject live = c["live"].toObject(), dbg = live["debug"].toObject(), can = c["can"].toObject()["debug"].toObject();
            const bool on = !dbg.isEmpty();
            start->setEnabled(can["ok"].toBool() && !busy);
            start->setToolTip(can["ok"].toBool() ? can["words"].toString() : can["why"].toString());
            start->setText(on ? tr("Apply") : tr("Start debugger"));
            off->setEnabled(on && !busy);
            if (!can["ok"].toBool() && !on) {
                state->setText(can["why"].toString(c["error"].toString()));
                state->show();
            } else if (on) {
                state->setText(dbg["words"].toString());
                state->show();
            } else if (!said) {
                state->hide();
            }
            if (on && first && command->text().isEmpty()) {
                port->setValue(dbg["port"].toInt());
                ask(false);     // (the line again: the same port, nothing changes)
            }
        });
    }

    void ask(bool turnOff)
    {
        QJsonObject o{{"op", "debug"}, {"chip", chip}};
        if (turnOff)
            o["off"] = true;
        else {
            if (port->value() >= 1024)
                o["port"] = port->value();
            o["wait"] = wait->isChecked();
        }
        busy = true;
        start->setEnabled(false);
        off->setEnabled(false);
        const QByteArray i = id.toUtf8(), j = QJsonDocument(o).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_chips_json(i.constData(), j.constData())); }, [this, turnOff](const QJsonObject &r) {
            busy = false;
            said = true;
            if (r.contains("error") && !r["error"].toString().isEmpty()) {
                state->setText(tr("Not done: %1").arg(r["error"].toString()));
                state->show();
            } else if (turnOff) {
                command->clear();
                copy->setEnabled(false);
                elf->clear();
                elf->hide();
                state->setText(r["lines"].toArray().first().toString());
                state->show();
            } else {
                command->setText(r["command"].toString());
                command->setCursorPosition(0);
                copy->setEnabled(true);
                port->setValue(r["port"].toInt());
                QString e = tr("ELF: %1.").arg(r["elf_words"].toString());
                if (!r["gdb_installed"].toBool())
                    e += " " + tr("%1 isn't installed here: any gdb that supports ARM Cortex-M works (arm-none-eabi-gdb, gdb-multiarch).").arg(r["gdb"].toString());
                elf->setText(e);
                elf->show();
                QStringList lines;
                for (const QJsonValue &x : r["lines"].toArray())
                    if (!x.toString().startsWith("  ") && !x.toString().startsWith("ELF:") && !x.toString().startsWith("To stop it:") && !x.toString().startsWith("Halting") && !x.toString().startsWith("("))
                        lines << x.toString();
                state->setText(lines.join("\n"));
                state->show();
            }
            look();
        });
    }

    QString id, chip;
    QSpinBox *port;
    QCheckBox *wait;
    QLineEdit *command;
    QPushButton *copy, *start, *off;
    QLabel *elf, *state;
    QTimer timer;
    bool looking = false, busy = false, said = false;
};
