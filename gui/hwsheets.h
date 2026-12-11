// The Hardware page's smaller sheets (hardware.h): Move, Replace, Swap a board, Config lines, Rename, the
// changes from the template, a correction's "What changes", a hand edit's "What changed", a question.
// Each changes the printer's hardware file only (nvm_hw_do_json); printer.cfg is never written.
#pragma once
#include "hwdialogs.h"

namespace hwk {

// A question in a sheet: true when the user goes ahead
inline bool ask(QWidget *parent, const QString &title, const QString &html, const QString &go, bool danger = false, int width = 580)
{
    Sheet s(parent, title, width);
    auto *t = rich(html, shell::look().text);
    t->setObjectName(QStringLiteral("hwAskText"));
    s.body->addWidget(t);
    auto *c = s.addButton(tr("Cancel"), "plain");
    QObject::connect(c, &QPushButton::clicked, &s, &QDialog::reject);
    auto *g = s.addButton(go, danger ? "bad" : "main");
    QObject::connect(g, &QPushButton::clicked, &s, &QDialog::accept);
    s.fit(width);
    return s.exec() == QDialog::Accepted;
}

// "p" paragraphs of an HTML question: the first in the text's colour, the rest quieter
inline QString paras(const QStringList &ps)
{
    QString out;
    for (int i = 0; i < ps.size(); i++)
        out += i == 0 ? QStringLiteral("<p>%1</p>").arg(ps[i]) : QStringLiteral("<p style=\"color: %1;\">%2</p>").arg(shell::look().soft.name(), ps[i]);
    return out;
}

// what a command said, without the command-line hints: its first line
inline QString saidOf(const QJsonObject &r)
{
    QStringList lines;
    for (const auto &l : r["lines"].toArray())
        if (!l.toString().startsWith("from the printer's next start") && !l.toString().startsWith("config check:"))
            lines << l.toString().trimmed();
    return lines.join('\n');
}

// ---- Move

class MoveSheet : public Sheet
{
public:
    std::function<void(const QJsonObject &)> onDone;

    MoveSheet(QWidget *parent, const View &view, const QString &printer, const QString &part) : Sheet(parent, QString(), 780), v(view), id(printer), pid(part)
    {
        const QJsonObject p = v.part(pid);
        setTitle(tr("Move: %1").arg(v.partName(p)));
        type = v.typeOf(p["is"].toString());
        build();
        fit(800);
    }
    void play(const QString &what, const QString &arg) override
    {
        if (what == "to") {
            chosen = arg;
            build();
        } else {
            Sheet::play(what, arg);
        }
    }

private:
    View v;
    QString id, pid, chosen;
    QJsonObject type;

    void build()
    {
        const shell::Look l = shell::look();
        clearBody();
        clearFoot();
        const QJsonObject p = v.part(pid);
        const QList<Place> list = places(v, type, pid, true);
        QString nowPins;
        for (const auto &x : v.connector(v.on(p))["pins"].toArray())
            nowPins += x.toString() + QStringLiteral(" · ");
        nowPins.chop(3);
        body->addWidget(rich(tr("Now on %1 %2").arg(v.whereWords(p).toHtmlEscaped(), k(nowPins.isEmpty() ? v.klipperPin(p) : nowPins)), l.soft));
        body->addWidget(placeList(list, chosen, [this](const QString &on) {
            chosen = on;
            QTimer::singleShot(0, this, [this] { build(); });
        }, false));
        Place pick;
        for (const Place &q : list)
            if (q.on == chosen)
                pick = q;
        if (!pick.on.isEmpty()) {
            auto *card = new QFrame;
            card->setObjectName(QStringLiteral("shellCard"));
            auto *cv = new QVBoxLayout(card);
            cv->setContentsMargins(12, 10, 12, 10);
            cv->setSpacing(4);
            cv->addWidget(rich(tr("<b>Then:</b> %1 on %2: %3.").arg(v.partName(p).toHtmlEscaped(), pick.label.toHtmlEscaped(), k(pick.means)), l.text));
            if (pick.raw)
                cv->addWidget(words(tr("A raw pin: the part is wired straight to the chip's pin, with nothing of the board's in between."), l.soft));
            // the pin printer.cfg will need
            QString chip, pin;
            if (pick.raw) {
                chip = pick.on.section('.', 1, 1);
                pin = pick.on.section('.', 2);
            } else {
                const QJsonObject c = v.connector(pick.on);
                chip = c["chip"].toString();
                pin = c["pins"].toArray().isEmpty() ? QString() : c["pins"].toArray()[0].toString().section(' ', -1);
            }
            const QString was = v.klipperPin(p), will = v.klipperPrefix(chip) + pin;
            if (!p["cfg"].toString().isEmpty() && !pin.isEmpty())
                cv->addWidget(rich(was == will ? tr("printer.cfg's %1 already names %2: after the move the two agree.").arg(k(QStringLiteral("[%1]").arg(p["cfg"].toString())), k(will))
                                               : tr("printer.cfg's %1 names %2: the config check will report it until that line reads %3. Config lines… gives the line.")
                                                     .arg(k(QStringLiteral("[%1]").arg(p["cfg"].toString())), k(was), k(will)),
                                   l.soft));
            body->addWidget(card);
            // (taller now, so that the card shows with the list; where the screen is too short, scrolled to)
            grow();
            bringIntoView(card);
        }
        if (list.size() <= 1)
            body->addWidget(words(tr("No other place of its kind on this printer's boards."), l.soft));
        auto *c = addButton(tr("Cancel"), "plain");
        connect(c, &QPushButton::clicked, this, &QDialog::reject);
        auto *go = addButton(tr("Move"), "main");
        go->setEnabled(!pick.on.isEmpty() && !pick.here && pick.usedBy.isEmpty());
        connect(go, &QPushButton::clicked, this, [this, where = pick.label] {
            send(id, QJsonObject{{"op", "plug"}, {"part", pid}, {"to", chosen}}, [this, where](const QJsonObject &r) {
                QJsonObject said = r;
                said["lines"] = QJsonArray{tr("Moved the %1 to %2.").arg(inSentence(v.partName(pid)), where)};
                if (onDone)
                    onDone(said);
                accept();
            });
        });
    }
};

// ---- Replace with another type

class ReplaceSheet : public Sheet
{
public:
    std::function<void(const QJsonObject &)> onDone;

    // the types a part can be replaced with: the same kind of plug, as many lines
    static QList<QJsonObject> candidates(const View &v, const QJsonObject &p)
    {
        QList<QJsonObject> out;
        const QJsonObject t = v.typeOf(p["is"].toString());
        if (t.isEmpty() || t["plugs"].toString().isEmpty())
            return out;
        for (const auto &x : v.choices()["types"].toArray()) {
            const QJsonObject c = x.toObject();
            if (c["id"] != t["id"] && c["plugs"] == t["plugs"] && c["kind"] == t["kind"] && c["signals"].toArray().size() == t["signals"].toArray().size())
                out << c;
        }
        return out;
    }

    ReplaceSheet(QWidget *parent, const View &view, const QString &printer, const QString &part) : Sheet(parent, QString(), 700), v(view), id(printer), pid(part)
    {
        setTitle(tr("Replace: %1").arg(v.partName(part)));
        const QList<QJsonObject> c = candidates(v, v.part(pid));
        if (!c.isEmpty())
            to = c[0]["id"].toString();
        build();
        fit(720);
    }
    void play(const QString &what, const QString &arg) override
    {
        if (what == "to") {
            to = arg;
            build();
        } else {
            Sheet::play(what, arg);
        }
    }

private:
    View v;
    QString id, pid, to;

    void build()
    {
        const shell::Look l = shell::look();
        clearBody();
        clearFoot();
        const QJsonObject p = v.part(pid), now = v.typeOf(p["is"].toString()), next = v.typeOf(to);
        auto *form = new QFormLayout;
        form->setHorizontalSpacing(16);
        form->addRow(tr("Now"), words(now["name"].toString(), l.text));
        auto *pickType = new QComboBox;
        pickType->setObjectName(QStringLiteral("hwReplaceTo"));
        for (const QJsonObject &c : candidates(v, p))
            pickType->addItem(c["name"].toString(), c["id"].toString());
        pickType->setCurrentIndex(qMax(0, pickType->findData(to)));
        connect(pickType, &QComboBox::activated, this, [this, pickType] {
            to = pickType->currentData().toString();
            QTimer::singleShot(0, this, [this] { build(); });
        });
        form->addRow(tr("Replace with"), pickType);
        body->addLayout(form);
        // what stays and what changes
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(16);
        grid->setVerticalSpacing(6);
        int row = 0;
        auto line = [&](const QString &what, const QString &was, const QString &after, const QColor &c) {
            grid->addWidget(words(what, row == 0 ? l.soft : l.text), row, 0);
            grid->addWidget(words(was, l.soft), row, 1);
            grid->addWidget(words(after, c), row, 2);
            row++;
        };
        line(tr("What"), tr("Now"), tr("After"), l.soft);
        line(tr("Plugged into"), v.whereWords(p), tr("kept"), l.text);
        if (!p["senses"].toString().isEmpty())
            line(tr("Measures"), v.partName(p["senses"].toString()), tr("kept"), l.text);
        const QJsonObject set = p["set"].toObject(), had = p["params"].toObject(), will = next["params"].toObject();
        for (auto it = had.begin(); it != had.end(); ++it) {
            const QJsonValue val = set.contains(it.key()) ? set[it.key()] : it.value().toObject()["default"];
            if (will.contains(it.key()))
                line(human(it.key()), valueText(val), set.contains(it.key()) ? tr("kept") : tr("the new type's own: %1").arg(valueText(will[it.key()].toObject()["default"])), l.text);
            else
                line(human(it.key()), valueText(val), tr("dropped: the new type has no such value"), l.waitText);
        }
        for (auto it = will.begin(); it != will.end(); ++it)
            if (!had.contains(it.key()))
                line(human(it.key()), QStringLiteral("—"), tr("the new type's own: %1").arg(valueText(it.value().toObject()["default"])), l.text);
        line(tr("Name and Klipper section"), QStringLiteral("%1 · [%2]").arg(v.partName(p), p["cfg"].toString()), tr("kept"), l.text);
        grid->setColumnStretch(2, 1);
        body->addLayout(grid);
        body->addWidget(rich(tr("Values that mean the same on both types are carried over; the rest come from the new type. printer.cfg's %1 may then no longer match: "
                                "the config check will say so, and Config lines… gives the new lines.").arg(k(QStringLiteral("[%1]").arg(p["cfg"].toString()))), l.soft));
        auto *c = addButton(tr("Cancel"), "plain");
        connect(c, &QPushButton::clicked, this, &QDialog::reject);
        auto *go = addButton(tr("Replace"), "main");
        go->setEnabled(!to.isEmpty());
        connect(go, &QPushButton::clicked, this, [this] {
            send(id, QJsonObject{{"op", "replace"}, {"part", pid}, {"type", to}, {"values", QJsonObject()}}, [this](const QJsonObject &r) {
                QJsonObject said = r;
                const QString name = v.typeOf(to)["name"].toString();
                said["lines"] = QJsonArray{tr("Replaced the %1. New type: %2.").arg(inSentence(v.partName(pid)), name.isEmpty() ? to : name)};
                if (onDone)
                    onDone(said);
                accept();
            });
        });
    }
};

// ---- Swap a board

class SwapSheet : public Sheet
{
public:
    std::function<void(const QJsonObject &)> onDone;

    SwapSheet(QWidget *parent, const View &view, const QString &printer, const QString &board) : Sheet(parent, QString(), 800), v(view), id(printer), b(board)
    {
        setTitle(tr("Swap the %1").arg(inSentence(v.boardName(b))));
        build();
        fit(820);
    }
    void play(const QString &what, const QString &arg) override
    {
        if (what == "to") {
            to = arg;
            build();
        } else {
            Sheet::play(what, arg);
        }
    }

private:
    View v;
    QString id, b, to;

    struct Fit {
        QJsonObject board;
        int fits = 0, all = 0;
        QStringList missing;        // the parts that find no socket of their name
    };
    // how the board's parts would sit on another board: by connector name and kind
    Fit fitOf(const QJsonObject &cand) const
    {
        Fit f;
        f.board = cand;
        const QJsonObject conns = cand["connectors"].toObject();
        for (const QJsonObject &p : v.parts()) {
            if (v.boardOf(p) != b || !v.hostPart(p).isEmpty())
                continue;
            f.all++;
            if (v.rawPin(p)) {
                f.fits++;       // (the same chip pin)
                continue;
            }
            const QString name = v.connName(p);
            const QJsonObject c = v.connector(v.on(p));
            if (conns.contains(name) && conns[name].toString() == c["type"].toString())
                f.fits++;
            else
                f.missing << p["id"].toString();
        }
        return f;
    }
    QList<Fit> fits() const
    {
        QList<Fit> out;
        const QString is = v.board(b)["is"].toString();
        for (const auto &x : v.choices()["boards"].toArray()) {
            const QJsonObject c = x.toObject();
            if (c["id"].toString() == is || c["host"].toBool())
                continue;
            const Fit f = fitOf(c);
            if (f.fits > 0)
                out << f;
        }
        std::stable_sort(out.begin(), out.end(), [](const Fit &x, const Fit &y) { return x.missing.size() < y.missing.size(); });
        return out.mid(0, 8);
    }

    void build()
    {
        const shell::Look l = shell::look();
        clearBody();
        clearFoot();
        body->addWidget(words(tr("Boards that can take this one's place. Parts follow by connector name; the ones that don't fit are listed."), l.soft));
        const QList<Fit> list = fits();
        auto *g = new QButtonGroup(this);
        Fit chosen;
        for (const Fit &f : list) {
            auto *o = new Option;
            o->name = dotted(f.board["name"].toString());
            o->line = f.missing.isEmpty() ? tr("Same connectors: all %1 parts follow").arg(f.all) : tr("%1 of %2 parts find their socket").arg(f.fits).arg(f.all);
            o->value = f.board["id"].toString();
            o->setObjectName(QStringLiteral("hwSwap:") + o->value);
            o->setChecked(o->value == to);
            if (o->value == to)
                chosen = f;
            g->addButton(o);
            connect(o, &QAbstractButton::clicked, this, [this, val = o->value] {
                to = val;
                QTimer::singleShot(0, this, [this] { build(); });
            });
            body->addWidget(o);
        }
        if (list.isEmpty())
            body->addWidget(words(tr("No board in the library has sockets of the same names."), l.soft));
        if (!to.isEmpty()) {
            auto *grid = new QGridLayout;
            grid->setHorizontalSpacing(16);
            grid->setVerticalSpacing(5);
            grid->addWidget(words(tr("Part"), l.soft), 0, 0);
            grid->addWidget(words(tr("Now"), l.soft), 0, 1);
            grid->addWidget(words(tr("On the new board"), l.soft), 0, 2);
            int row = 1;
            for (const QJsonObject &p : v.parts()) {
                if (v.boardOf(p) != b || !v.hostPart(p).isEmpty())
                    continue;
                grid->addWidget(words(v.partName(p), l.text), row, 0);
                grid->addWidget(rich(k(v.connName(p))), row, 1);
                const bool lost = chosen.missing.contains(p["id"].toString());
                grid->addWidget(lost ? words(tr("no %1 socket of its kind").arg(v.connName(p)), l.waitText)
                                     : rich(v.rawPin(p) ? tr("raw pin %1 (the same chip pin)").arg(v.connName(p)).toHtmlEscaped() : tr("%1 follows").arg(k(v.connName(p)))),
                                row, 2);
                row++;
            }
            grid->setColumnStretch(2, 1);
            body->addLayout(grid);
            body->addWidget(words(chosen.missing.isEmpty() ? tr("The chip keeps its name; its firmware is the new board's. Takes effect at the next start; Undo takes it back.")
                                                           : tr("%1 parts find no socket of that name: move or remove them first, or choose another board.").arg(chosen.missing.size()),
                                  chosen.missing.isEmpty() ? l.soft : l.waitText));
        }
        auto *c = addButton(tr("Cancel"), "plain");
        connect(c, &QPushButton::clicked, this, &QDialog::reject);
        auto *go = addButton(tr("Swap"), "main");
        go->setEnabled(!to.isEmpty() && chosen.missing.isEmpty());
        connect(go, &QPushButton::clicked, this, [this] {
            send(id, QJsonObject{{"op", "board"}, {"board", b}, {"type", to}}, [this](const QJsonObject &r) {
                if (onDone)
                    onDone(r);
                accept();
            });
        });
    }
};

// ---- Config lines: what printer.cfg needs for a part, or for the whole machine

class LinesSheet : public Sheet
{
public:
    LinesSheet(QWidget *parent, const View &view, const QString &printer, const QString &part) : Sheet(parent, QString(), 760), v(view), id(printer), pid(part)
    {
        setTitle(pid.isEmpty() ? tr("Config lines for this printer") : tr("Config lines"));
        resize(780, 560);
        build();
    }
    void play(const QString &what, const QString &arg) override
    {
        if (what == "whole") {
            whole = arg != "0";
            build();
        } else if (what == "saveto") {      // "Save as…" with the file already chosen
            saveTo(arg);
        } else {
            Sheet::play(what, arg);
        }
    }

private:
    View v;
    QString id, pid;
    bool whole = false;

    void saveTo(const QString &f)
    {
        QFile out(f);
        if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
            out.write(text->toPlainText().toUtf8() + '\n');
            left->setText(tr("Saved as %1").arg(QFileInfo(f).fileName()));
        } else {
            left->setText(tr("Couldn't save: %1").arg(out.errorString()));
        }
    }
    QPlainTextEdit *text = nullptr;
    QLabel *head = nullptr;

    // the parts the check finds printer.cfg lacking or saying otherwise
    QStringList differing() const
    {
        QStringList out;
        for (const auto &x : v.findings()) {
            const QJsonObject f = x.toObject();
            const QString p = f["part"].toString();
            if (!f["acknowledged"].toBool() && f["class"].toString() != "note" && f["class"].toString() != "disabled" && !p.isEmpty() && !out.contains(p) && !v.part(p).isEmpty())
                out << p;
        }
        return out;
    }

    void build()
    {
        const shell::Look l = shell::look();
        clearBody();
        clearFoot();
        auto *note = new QFrame;
        note->setObjectName(QStringLiteral("shellNote"));
        auto *nl = new QVBoxLayout(note);
        nl->setContentsMargins(12, 9, 12, 9);
        nl->addWidget(words(tr("scribbler never writes printer.cfg. Copy these lines into it yourself (on the Files tab, in Mainsail or Fluidd), then restart Klipper. "
                               "The config check confirms it at the next start, or with Check now."), l.noteText));
        body->addWidget(note);
        QStringList parts;
        if (pid.isEmpty()) {
            auto *h = new QHBoxLayout;
            auto *diff = new QRadioButton(tr("Only what differs"));
            auto *all = new QRadioButton(tr("The whole configuration for this hardware"));
            diff->setObjectName(QStringLiteral("hwLinesDiffer"));
            all->setObjectName(QStringLiteral("hwLinesWhole"));
            (whole ? all : diff)->setChecked(true);
            connect(all, &QRadioButton::toggled, this, [this](bool on) {
                if (on != whole) {
                    whole = on;
                    QTimer::singleShot(0, this, [this] { build(); });
                }
            });
            h->addWidget(diff);
            h->addWidget(all);
            h->addStretch(1);
            body->addLayout(h);
            parts = whole ? QStringList() : differing();
        } else {
            parts << pid;
        }
        head = words(QString(), l.text);
        body->addWidget(head);
        text = new QPlainTextEdit;
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        text->setObjectName(QStringLiteral("hwLinesText"));
        text->setReadOnly(true);
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        text->setMinimumHeight(260);
        body->addWidget(text, 1);
        if (!pid.isEmpty())
            head->setText(tr("The lines printer.cfg needs for the %1:").arg(inSentence(v.partName(pid))));
        else if (whole)
            head->setText(tr("printer.cfg for this hardware, whole:"));
        else
            head->setText(parts.isEmpty() ? tr("printer.cfg already matches this hardware.") : parts.size() == 1 ? tr("What printer.cfg lacks or has differently: 1 part.")
                                                                                                                : tr("What printer.cfg lacks or has differently: %1 parts.").arg(parts.size()));
        if (pid.isEmpty() && !whole && parts.isEmpty()) {
            text->setPlainText(tr("# nothing: printer.cfg already matches"));
        } else {
            text->setPlainText(tr("Reading…"));
            QJsonArray ps;
            for (const QString &p : std::as_const(parts))
                ps << p;
            const QByteArray i = id.toUtf8(), o = QJsonDocument(QJsonObject{{"op", "export"}, {"parts", ps}}).toJson(QJsonDocument::Compact);
            QPointer<QPlainTextEdit> t = text;
            async(this, [i, o] { return take(nvm_hw_do_json(i.constData(), o.constData())); }, [this, t](const QJsonObject &r) {
                if (!t)
                    return;
                if (!r["ok"].toBool()) {
                    t->clear();
                    refuse(r["error"].toString());
                    return;
                }
                t->setPlainText(r["text"].toString().trimmed());
            });
        }
        left->setTextFormat(Qt::PlainText);
        left->setText(QString());
        auto *save = addButton(tr("Save as…"), "plain");
        connect(save, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getSaveFileName(this, tr("Save the config lines"), QStringLiteral("printer-cfg-lines.cfg"), tr("Klipper configuration (*.cfg);;All files (*)"));
            if (!f.isEmpty())
                saveTo(f);
        });
        auto *copy = addButton(tr("Copy"), "plain");
        connect(copy, &QPushButton::clicked, this, [this] {
            QGuiApplication::clipboard()->setText(text->toPlainText());
            left->setText(tr("Copied"));
        });
        auto *close = addButton(tr("Close"), "main");
        connect(close, &QPushButton::clicked, this, &QDialog::accept);
    }
};

// ---- Rename

class RenameSheet : public Sheet
{
public:
    std::function<void(const QJsonObject &)> onDone;

    RenameSheet(QWidget *parent, const View &v, const QString &printer, const QString &pid) : Sheet(parent, tr("Rename: %1").arg(v.partName(pid)), 520), id(printer), part(pid)
    {
        const shell::Look l = shell::look();
        auto *form = new QFormLayout;
        name = new QLineEdit(v.partName(pid));
        name->setObjectName(QStringLiteral("hwRenameName"));
        name->setMaxLength(60);
        name->setMinimumWidth(260);
        form->addRow(tr("Name"), name);
        body->addLayout(form);
        const QString cfg = v.part(pid)["cfg"].toString();
        body->addWidget(rich(cfg.isEmpty() ? tr("What refers to it follows.") : tr("What refers to it follows. Klipper's section stays %1, so printer.cfg needs no change.").arg(k(QStringLiteral("[%1]").arg(cfg))), l.soft));
        auto *c = addButton(tr("Cancel"), "plain");
        connect(c, &QPushButton::clicked, this, &QDialog::reject);
        auto *go = addButton(tr("Rename"), "main");
        go->setDefault(true);
        connect(go, &QPushButton::clicked, this, [this] {
            send(id, QJsonObject{{"op", "set"}, {"part", part}, {"values", QJsonObject{{"label", name->text().trimmed()}}}}, [this](const QJsonObject &r) {
                if (onDone)
                    onDone(r);
                accept();
            });
        });
        fit(540);
        name->selectAll();
        name->setFocus();
    }

private:
    QString id, part;
    QLineEdit *name;
};

// ---- the changes from the template

// "parts.hotend_temp" -> "Hot end thermistor"; "boards.nozzle" -> "Tool head board"
inline QString changeWords(const View &v, const QString &path)
{
    const QString kind = path.section('.', 0, 0), what = path.section('.', 1, 1), rest = path.section('.', 2);
    QString name = path;
    if (kind == "parts")
        name = v.part(what).isEmpty() ? tr("%1 (removed)").arg(human(what)) : v.added(what) ? tr("%1 (added)").arg(v.partName(what)) : v.partName(what);
    else if (kind == "boards")
        name = v.boardName(what);
    else if (kind == "nets")
        name = tr("Lines between the boards");
    else if (kind == "mechanics")
        name = tr("Mechanics");
    return rest.isEmpty() ? name : QStringLiteral("%1: %2").arg(name, rest);
}

// a save of the history in words: "Added 7 parts; changed Filament sensor 2" (the core's "parts.X (added)" list)
inline QString historyWords(const View &v, const QString &list)
{
    QStringList added, removed, changed;
    for (QString item : list.split(QStringLiteral(", "))) {
        item = item.trimmed();
        QString note;
        if (item.endsWith(')') && item.contains(QStringLiteral(" ("))) {
            note = item.section(QStringLiteral(" ("), 1).chopped(1);
            item = item.section(QStringLiteral(" ("), 0, 0);
        }
        QString name;
        if (item.startsWith(QStringLiteral("parts."))) {
            const QString id = item.section('.', 1, 1);
            name = v.part(id).isEmpty() ? human(id) : v.partName(id);
        } else {
            name = changeWords(v, item);
        }
        (note == "added" ? added : note == "removed" ? removed : changed) << name;
    }
    auto some = [](const QStringList &l) {
        return l.size() > 3 ? QObject::tr("%1 parts").arg(l.size()) : l.join(QStringLiteral(", "));
    };
    QStringList out;
    if (!added.isEmpty())
        out << QObject::tr("added %1").arg(some(added));
    if (!removed.isEmpty())
        out << QObject::tr("removed %1").arg(some(removed));
    if (!changed.isEmpty())
        out << QObject::tr("changed %1").arg(some(changed));
    QString t = out.join(QStringLiteral("; "));
    return t.left(1).toUpper() + t.mid(1);
}

inline void changesSheet(QWidget *parent, const View &v, std::function<void()> backToTemplate)
{
    const shell::Look l = shell::look();
    const QString tpl = v.file()["template"].toString();
    Sheet s(parent, tr("Changes from the %1 template").arg(tpl.section('/', -1).toUpper()), 600);
    const QStringList ch = v.changes();
    if (ch.isEmpty())
        s.body->addWidget(words(tr("None: the hardware is the template's."), l.text));
    for (const QString &c : ch) {
        auto *row = new QHBoxLayout;
        row->addWidget(words(QStringLiteral("•  ") + changeWords(v, c), l.text), 1);
        row->addWidget(rich(k(c)));
        s.body->addLayout(row);
    }
    s.body->addWidget(words(tr("Template %1, rev %2. When scribbler improves the template, the printer is offered a hardware update; values you set yourself stay.")
                                .arg(tpl).arg(v.file()["template_rev"].toInt()), l.soft));
    auto *back = s.addButton(tr("Back to the template…"), "plain");
    back->setEnabled(!ch.isEmpty());
    QObject::connect(back, &QPushButton::clicked, &s, [&s, backToTemplate] {
        s.accept();
        QTimer::singleShot(0, [backToTemplate] { backToTemplate(); });
    });
    auto *close = s.addButton(tr("Close"), "main");
    QObject::connect(close, &QPushButton::clicked, &s, &QDialog::accept);
    s.fit(620);
    s.exec();
}

// ---- a correction offered: what it changes

// "connectors.USB null -> {...}, pins.PA9 ... -> ..." as (what, was, now)
inline QList<QStringList> correctionLines(const QString &changes)
{
    QList<QStringList> out;
    static const QRegularExpression item(QStringLiteral("(?:^|, )([A-Za-z_][\\w.\\[\\]-]*) (.*?) -> (.*?)(?=, [A-Za-z_][\\w.\\[\\]-]* .*? -> |$)"));
    auto it = item.globalMatch(changes);
    while (it.hasNext()) {
        const auto m = it.next();
        out << QStringList{m.captured(1), m.captured(2), m.captured(3)};
    }
    if (out.isEmpty() && !changes.isEmpty())
        out << QStringList{changes, QString(), QString()};
    return out;
}

// true: take it
inline bool correctionSheet(QWidget *parent, const View &v, const QJsonObject &c)
{
    const shell::Look l = shell::look();
    const bool board = c["kind"].toString() == "board";
    Sheet s(parent, board ? tr("%1: rev %2 → rev %3").arg(v.boardName(c["board"].toString())).arg(c["from"].toInt()).arg(c["to"].toInt())
                          : tr("Template correction: %1").arg(changeWords(v, c["path"].toString())), 640);
    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(5);
    grid->addWidget(words(tr("What"), l.soft), 0, 0);
    grid->addWidget(words(board ? tr("Your copy (rev %1)").arg(c["from"].toInt()) : tr("Yours"), l.soft), 0, 1);
    grid->addWidget(words(board ? tr("Library (rev %1)").arg(c["to"].toInt()) : tr("The template now"), l.soft), 0, 2);
    int row = 1;
    if (board) {
        for (const QStringList &x : correctionLines(c["changes"].toString())) {
            auto *what = words(x[0], l.text);
            what->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            grid->addWidget(what, row, 0);
            grid->addWidget(words(x[1] == "null" || x[1] == "nothing" ? QStringLiteral("—") : x[1], l.soft), row, 1);
            grid->addWidget(words(x[2] == "null" || x[2] == "nothing" ? tr("(gone)") : x[2], l.text), row, 2);
            row++;
        }
    } else {
        grid->addWidget(rich(k(c["path"].toString())), row, 0);
        grid->addWidget(words(valueText(c["yours"]), l.soft), row, 1);
        grid->addWidget(words(valueText(c["template"]), l.text), row, 2);
    }
    grid->setColumnStretch(2, 1);
    s.body->addLayout(grid);
    s.body->addWidget(words(board ? tr("Parts you changed yourself keep your values. The next start takes it by itself; Undo takes it back.")
                                  : tr("Was %1 in the template when this printer's file was made. Your own values stay.").arg(valueText(c["was"])),
                            l.soft));
    if (!c["why"].toString().isEmpty())
        s.body->addWidget(words(tr("Not taken by itself: %1.").arg(c["why"].toString()), l.waitText));
    auto *later = s.addButton(tr("Not now"), "plain");
    QObject::connect(later, &QPushButton::clicked, &s, &QDialog::reject);
    auto *take = s.addButton(tr("Take it"), "main");
    QObject::connect(take, &QPushButton::clicked, &s, &QDialog::accept);
    s.fit(660);
    return s.exec() == QDialog::Accepted;
}

// ---- the hardware update: what it changes, in the library's words (the status's "update": update.rs's plan)

struct UpdateChoice {
    int answer = 0;         // 1: update, 2: not now, 0: closed
    QStringList take;       // changes where the user's own value was in the way, to take all the same
};

inline UpdateChoice updateSheet(QWidget *parent, const QString &name, const QJsonObject &plan, bool running)
{
    const shell::Look l = shell::look();
    UpdateChoice out;
    Sheet s(parent, tr("Hardware update for %1").arg(name), 640);
    s.body->addWidget(words(tr("scribbler's description of this printer has improved since you made it. These changes bring yours up to date. Your own changes stay."), l.soft));
    QList<QPair<QCheckBox *, QString>> boxes;
    for (const auto &iv : plan["items"].toArray()) {
        const QJsonObject it = iv.toObject();
        if (!it["blocked"].toString().isEmpty()) {
            s.body->addWidget(words(QStringLiteral("⚠  ") + tr("%1: left as it is - %2.").arg(it["name"].toString(), it["blocked"].toString()), l.waitText));
            continue;
        }
        for (const auto &p : it["plain"].toArray())
            s.body->addWidget(words(QStringLiteral("✓  ") + p.toString(), l.text));
        // the technical lines, folded away
        QStringList tech;
        if (it["kind"].toString() != "template")
            tech << tr("%1: revision %2 → %3").arg(it["name"].toString()).arg(it["from"].toInt()).arg(it["to"].toInt());
        for (const auto &dv : it["details"].toArray()) {
            const QJsonObject d = dv.toObject();
            if (!d["kept"].toBool())
                tech << d["words"].toString();
        }
        if (!tech.isEmpty()) {
            auto *more = new QPushButton(tr("Details ▸"));
            more->setProperty("shell", "link");
            more->setCursor(Qt::PointingHandCursor);
            auto *text = words(tech.join('\n'), l.soft);
            text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            text->setContentsMargins(24, 0, 0, 0);
            text->hide();
            QObject::connect(more, &QPushButton::clicked, &s, [more, text] {
                text->setVisible(!text->isVisible());
                more->setText(text->isVisible() ? tr("Details ▾") : tr("Details ▸"));
            });
            auto *row = new QHBoxLayout;
            row->setContentsMargins(24, 0, 0, 0);
            row->addWidget(more);
            row->addStretch(1);
            s.body->addLayout(row);
            s.body->addWidget(text);
        }
        // where the user's own edit is in the way: his stays, unless he ticks it
        for (const auto &dv : it["details"].toArray()) {
            const QJsonObject d = dv.toObject();
            if (!d["kept"].toBool())
                continue;
            const QJsonValue y = d["yours"];
            const QString gone = y.toObject()["taken_out"].toString();
            s.body->addWidget(words(QStringLiteral("⚠  ") + d["words"].toString(), l.text));
            if (!gone.isEmpty()) {
                s.body->addWidget(words(tr("You took this part out, so it stays out."), l.soft));
                continue;
            }
            s.body->addWidget(words(tr("You changed this to %1. Yours stays.").arg(valueText(y)), l.soft));
            auto *box = new QCheckBox(tr("Use %1 instead").arg(valueText(d["now"])));
            box->setContentsMargins(24, 0, 0, 0);
            s.body->addWidget(box);
            boxes << qMakePair(box, d["path"].toString());
        }
    }
    s.body->addWidget(words(tr("The current hardware file is kept, so you can undo the update."), l.soft));
    if (running)
        s.body->addWidget(words(tr("Stop the printer to update its hardware."), l.waitText));
    auto *later = s.addButton(tr("Not now"), "plain");
    QObject::connect(later, &QPushButton::clicked, &s, [&s, &out] {
        out.answer = 2;
        s.reject();
    });
    auto *go = s.addButton(tr("Update"), "main");
    go->setEnabled(!running);
    QObject::connect(go, &QPushButton::clicked, &s, [&s, &out, &boxes] {
        out.answer = 1;
        for (const auto &b : std::as_const(boxes))
            if (b.first->isChecked())
                out.take << b.second;
        s.accept();
    });
    s.fit(660);
    if (envSet("UPDATE_GRAB"))      // (for a picture of it: taken after a moment, then closed)
        QTimer::singleShot(900, &s, [&s] {
            s.grab().save(envValue("UPDATE_GRAB"));
            s.reject();
        });
    s.exec();
    return out;
}

// ---- a hand edit: the file against its last save; true: undo it

inline bool handEditSheet(QWidget *parent, const QString &diff)
{
    const shell::Look l = shell::look();
    Sheet s(parent, tr("Changed by hand"), 680);
    s.body->addWidget(words(tr("hardware.json, against its last save:"), l.soft));
    QString html = QStringLiteral("<pre style=\"font-family: monospace;\">");
    for (const QString &line : diff.split('\n')) {
        const QString e = line.toHtmlEscaped();
        if (line.startsWith('+') && !line.startsWith(QStringLiteral("+++")))
            html += QStringLiteral("<span style=\"color: %1;\">%2</span>\n").arg(l.okText.name(), e);
        else if (line.startsWith('-') && !line.startsWith(QStringLiteral("---")))
            html += QStringLiteral("<span style=\"color: %1;\">%2</span>\n").arg(l.badText.name(), e);
        else
            html += QStringLiteral("<span style=\"color: %1;\">%2</span>\n").arg(l.soft.name(), e);
    }
    html += QStringLiteral("</pre>");
    auto *t = new QTextBrowser;
    t->setHtml(html);
    t->setMinimumHeight(220);
    s.body->addWidget(t, 1);
    s.body->addWidget(words(tr("It reads, so the printer can run with it. Undo it puts back the file as it was saved, comments included."), l.soft));
    auto *undo = s.addButton(tr("Undo it"), "plain");
    QObject::connect(undo, &QPushButton::clicked, &s, &QDialog::accept);
    auto *close = s.addButton(tr("Close"), "main");
    QObject::connect(close, &QPushButton::clicked, &s, &QDialog::reject);
    s.resize(700, 460);
    return s.exec() == QDialog::Accepted;
}

} // namespace hwk
