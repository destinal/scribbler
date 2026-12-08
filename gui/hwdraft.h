// The Hardware page's part for what a hardware file says about itself (docs/hardware-file.md):
// - the marks beside a figure - guessed, inferred, from printer.cfg, measured, or a remark of the
//   user's own - each as a tag with a plain sentence on hover (markTag);
// - the problems the strict check finds in a file from before that check ("3 problems in the
//   hardware file - the printer still starts"), listed (strictSheet);
// - a draft made from printer.cfg (`scribbler hw import`, and every printer of the user's own):
//   its review, least certain first, each item with its line in hardware.json and the line of
//   printer.cfg it came from; Confirm settles one, "Mark as reviewed" ends the draft (ReviewSheet:
//   nvm_hw_review_json, nvm_hw_review_do_json).
// Nothing here writes printer.cfg.
#pragma once
#include "hwdialogs.h"

namespace hwk {

// ---- marks

// a mark as a word: "guessed", "from printer.cfg"; a remark of the user's own as written
inline QString markWord(const QString &mark)
{
    if (mark == "guessed")
        return tr("guessed");
    if (mark == "inferred")
        return tr("inferred");
    if (mark == "from-config")
        return tr("from printer.cfg");
    if (mark == "measured")
        return tr("measured");
    return mark.size() > 28 ? mark.left(27) + QStringLiteral("…") : mark;
}

// ... and what it means, in a sentence
inline QString markMeans(const QString &mark)
{
    if (mark == "guessed")
        return tr("Guessed: a default nobody measured. Nothing in printer.cfg says it.");
    if (mark == "inferred")
        return tr("Inferred: worked out from other figures or from a name, not stated anywhere.");
    if (mark == "from-config")
        return tr("From printer.cfg: Klipper's own setting, taken as the hardware's. It is the firmware's tuning, not a measurement.");
    if (mark == "measured")
        return tr("Measured on a real machine.");
    return tr("A remark in the hardware file: %1").arg(mark);
}

inline Tag::Kind markKind(const QString &mark)
{
    return mark == "guessed" ? Tag::Draft : mark == "inferred" ? Tag::Sim : mark == "measured" ? Tag::Ok : Tag::Plain;
}

// A mark as a tag with its meaning on hover. assumedFor: the template's model, where the file has one - a
// guessed value is then another model's ("assumed for K1C"), with the part's note if it has one.
inline Tags *markTag(const QString &mark, const QString &assumedFor = QString(), const QString &note = QString())
{
    const bool assumed = mark == "guessed" && !assumedFor.isEmpty();
    auto *t = new Tags({{markKind(mark), assumed ? tr("assumed for %1").arg(assumedFor) : markWord(mark)}});
    t->setToolTip(assumed ? (note.isEmpty() ? tr("Not measured on this model: another model's value") : note) : markMeans(mark));
    t->setAccessibleName(markMeans(mark));
    return t;
}

// ---- the strict check's findings in a file from before that check

inline QString problemsWord(int n) { return n == 1 ? tr("1 problem") : tr("%1 problems").arg(n); }

// true: show the hardware file
inline bool strictSheet(QWidget *parent, const QJsonArray &findings)
{
    const shell::Look l = shell::look();
    Sheet s(parent, tr("%1 in the hardware file").arg(problemsWord(int(findings.size()))), 680, tr("the printer still starts"));
    s.body->addWidget(words(tr("This file was written before scribbler checked for these. The printer starts with it as before. "
                               "Changes made here still work, unless one would add another problem of this kind."), l.soft));
    for (const auto &x : findings) {
        const QJsonObject f = x.toObject();
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("shellCard"));
        auto *v = new QVBoxLayout(card);
        v->setContentsMargins(12, 8, 12, 8);
        v->setSpacing(3);
        QString said = f["what"].toString();
        if (!said.isEmpty() && said[0].isLower())
            said[0] = said[0].toUpper();
        auto *what = words(said, l.text);
        what->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(what);
        QString at = f["line"].isDouble() ? tr("hardware.json, line %1").arg(f["line"].toInt()) : tr("hardware.json");
        v->addWidget(rich(QStringLiteral("<span style=\"color: %1;\">%2</span> · %3").arg(l.softer.name(), at.toHtmlEscaped(), k(f["path"].toString()))));
        s.body->addWidget(card);
    }
    s.body->addWidget(words(tr("To fix one, correct that line in the file, or change the part here. Once none is left, a new one stops the printer from starting, as on a new printer."),
                            l.softer));
    auto *file = s.addButton(tr("Show the hardware file"), "plain");
    QObject::connect(file, &QPushButton::clicked, &s, &QDialog::accept);
    auto *close = s.addButton(tr("Close"), "main");
    QObject::connect(close, &QPushButton::clicked, &s, &QDialog::reject);
    s.fit(700);
    return s.exec() == QDialog::Accepted;
}

// ---- a draft's review

// "Draft from printer.cfg - not reviewed (12 items)"
inline QString draftLine(const QJsonObject &draft)
{
    const int n = draft["items"].toInt();
    const QString from = draft["from"].toString(QStringLiteral("printer.cfg")).toHtmlEscaped();
    return n == 0 ? tr("<b>Draft from %1</b>: nothing left to review.").arg(from)
                  : tr("<b>Draft from %1</b>: not reviewed (%2).").arg(from, n == 1 ? tr("1 item") : tr("%1 items").arg(n));
}

class ReviewSheet : public Sheet
{
public:
    std::function<void()> onChanged;            // the file was changed (an item confirmed, the draft ended)
    QString goTo;                               // "part:ID" | "mech": the thing to show on the page after it closes

    // nameOf: a part's plain name by its id in the file ("hotend" -> "Hotend heater")
    ReviewSheet(QWidget *parent, const QString &printer, std::function<QString(const QString &)> nameOf)
        : Sheet(parent, tr("Review the draft"), 760), id(printer), partName(std::move(nameOf))
    {
        load();
        resize(780, 640);
    }

    void play(const QString &what, const QString &arg) override
    {
        if (what == "confirm")              // "confirm N": that item's Confirm
            confirm({items.value(arg.toInt() - 1)["path"].toString()}, QString());
        else if (what == "all")             // "all MARK"
            confirm({}, arg);
        else
            Sheet::play(what, arg);
    }

private:
    QString id;
    std::function<QString(const QString &)> partName;
    QList<QJsonObject> items;
    QJsonObject state;

    // An item in plain words: "Hotend heater: watts = 60" for "parts.hotend.watts = 60", "X axis: range = [0, 235]" for
    // a joint's figure; anything else as the core says it
    QString title(const QJsonObject &it) const
    {
        const QString path = it["path"].toString(), what = it["what"].toString();
        const QStringList w = path.split('.');
        const QString value = what.startsWith(path + QStringLiteral(" = ")) ? what.mid(path.size() + 3) : QString();
        auto with = [&value](const QString &owner, const QString &key) {
            // (the file's own words for two keys say little: "is" is the part's type, "mount" where it sits)
            const QString k = key == "is" ? tr("type") : key == "mount" ? tr("mounted on") : inSentence(human(key));
            return value.isEmpty() ? tr("%1: %2").arg(owner, k) : tr("%1: %2 = %3").arg(owner, k, value);
        };
        if (w.size() == 3 && w[0] == "parts")
            return with(partName ? partName(w[1]) : human(w[1]), w[2]);
        if (w.size() == 4 && w[0] == "mechanics" && w[1] == "joints")
            return with(tr("%1 axis").arg(w[2].toUpper()), w[3]);
        if (w.size() == 4 && w[0] == "mechanics" && w[1] == "bodies")
            return with(human(w[2]), w[3]);
        return what;
    }

    static QString heading(const QString &mark)
    {
        if (mark == "undecided")
            return tr("Undecided");
        if (mark == "unread")
            return tr("Not read");
        if (mark == "not_carried")
            return tr("Not in the hardware file yet");
        if (mark == "guessed")
            return tr("Guessed");
        if (mark == "inferred")
            return tr("Inferred");
        if (mark == "from-config")
            return tr("From printer.cfg");
        return tr("Other marks");
    }
    static QString means(const QString &mark)
    {
        if (mark == "undecided")
            return tr("scribbler could not tell. Check these first.");
        if (mark == "unread")
            return tr("Sections of printer.cfg with pins that did not become a part.");
        if (mark == "not_carried")
            return tr("Read from printer.cfg and simulated, but no part in the file describes it yet.");
        if (mark == "guessed")
            return tr("A default nobody measured. Nothing in printer.cfg says it.");
        if (mark == "inferred")
            return tr("Worked out from other figures or from a name, not stated anywhere.");
        if (mark == "from-config")
            return tr("Klipper's own setting, taken as the hardware's: the firmware's tuning, not a measurement.");
        return tr("Remarks written into the file.");
    }
    // (the item's place in the file, for its tip: what `scribbler hw ID confirm` takes)
    static QString path0(const QJsonObject &it) { return it["path"].toString(); }
    static bool known(const QString &mark)
    {
        static const QStringList k{"undecided", "unread", "not_carried", "guessed", "inferred", "from-config"};
        return k.contains(mark);
    }

    void load()
    {
        const QByteArray i = id.toUtf8();
        state = take(nvm_hw_review_json(i.constData()));
        items.clear();
        for (const auto &x : state["items"].toArray())
            items << x.toObject();
        build();
    }

    void confirm(const QStringList &paths, const QString &allOf)
    {
        QJsonObject op{{"op", "confirm"}};
        if (!paths.isEmpty())
            op["items"] = QJsonArray::fromStringList(paths);
        else
            op["all"] = allOf;
        send(op);
    }

    void send(const QJsonObject &op)
    {
        const QByteArray i = id.toUtf8(), o = QJsonDocument(op).toJson(QJsonDocument::Compact);
        const QJsonObject r = take(nvm_hw_review_do_json(i.constData(), o.constData()));
        if (!r["ok"].toBool()) {
            refuse(tr("Not done: %1").arg(r["error"].toString()));
            return;
        }
        refuse(QString());
        if (onChanged)
            onChanged();
        const int at = area->verticalScrollBar()->value();
        load();
        QTimer::singleShot(0, this, [this, at] { area->verticalScrollBar()->setValue(at); });
    }

    // a line of a file as it is written: "hardware.json:41" and the line itself
    static QLabel *source(const QString &where, const QString &text)
    {
        const shell::Look l = shell::look();
        QString html = QStringLiteral("<span style=\"color: %1;\">%2</span>").arg(l.softer.name(), where.toHtmlEscaped());
        if (!text.isEmpty())
            html += QStringLiteral("&nbsp;&nbsp; <span style=\"font-family: monospace; color: %1;\">%2</span>").arg(l.soft.name(), text.toHtmlEscaped());
        auto *w = rich(html);
        w->setWordWrap(true);
        return w;
    }

    void build()
    {
        const shell::Look l = shell::look();
        clearBody();
        clearFoot();
        const QString from = state["from"].toString(QStringLiteral("printer.cfg"));
        const bool draft = state["draft"].toBool();
        setRight(items.isEmpty() ? QString() : items.size() == 1 ? tr("1 item") : tr("%1 items").arg(items.size()));
        if (!state["ok"].toBool(true) && !state["error"].toString().isEmpty()) {
            body->addWidget(words(state["error"].toString(), l.badText));
        } else if (items.isEmpty()) {
            body->addWidget(words(draft ? tr("Nothing is left to review. Mark the draft as reviewed to finish.")
                                        : tr("Nothing to review: every figure in this hardware file is settled."), l.text));
        } else {
            body->addWidget(words(tr("scribbler drafted this hardware from %1. Below is everything it was not sure of, least certain first. "
                                     "Confirm what is right. To correct something, change it on the Hardware page: that settles it too. The printer runs either way.").arg(from),
                                  l.soft));
        }
        QString last;
        for (int n = 0; n < items.size(); n++) {
            const QJsonObject it = items[n];
            const QString mark = it["mark"].toString(), group = known(mark) ? mark : QStringLiteral("other");
            if (group != last) {
                last = group;
                int count = 0;
                for (const QJsonObject &o : std::as_const(items))
                    count += (known(o["mark"].toString()) ? o["mark"].toString() : QStringLiteral("other")) == group;
                auto *h = new QHBoxLayout;
                h->setContentsMargins(0, 8, 0, 0);
                h->setSpacing(8);
                auto *t = rich(QStringLiteral("<b>%1</b> <span style=\"color: %2;\">· %3</span>")
                                   .arg(heading(group).toHtmlEscaped(), l.softer.name(), means(group).toHtmlEscaped()), l.text);
                h->addWidget(t, 1);
                if (count > 1 && group != "other") {
                    auto *all = button(tr("Confirm all %1").arg(count), "small");
                    all->setObjectName(QStringLiteral("hwConfirmAll:") + group);
                    connect(all, &QPushButton::clicked, this, [this, group] { confirm({}, group); });
                    h->addWidget(all, 0, Qt::AlignBottom);
                }
                body->addLayout(h);
            }
            auto *card = new QFrame;
            card->setObjectName(QStringLiteral("shellCard"));
            auto *h = new QHBoxLayout(card);
            h->setContentsMargins(12, 8, 10, 8);
            h->setSpacing(10);
            auto *v = new QVBoxLayout;
            v->setSpacing(3);
            auto *what = words(title(it), l.text);
            what->setTextInteractionFlags(Qt::TextSelectableByMouse);
            what->setToolTip(path0(it));
            v->addWidget(what);
            if (it["line"].isDouble())
                v->addWidget(source(tr("%1, line %2").arg(state["file"].toString(QStringLiteral("hardware.json"))).arg(it["line"].toInt()), it["line_text"].toString()));
            const QString came = it["from"].toString();
            if (!came.isEmpty()) {
                // "printer.cfg:45 [stepper_x] rotation_distance" -> "printer.cfg, line 45" and the line (else the section and key)
                const QString file = came.section(' ', 0, 0).section(':', 0, -2), line = came.section(' ', 0, 0).section(':', -1);
                v->addWidget(source(tr("%1, line %2").arg(file, line), it["from_text"].toString(came.section(' ', 1))));
            } else if (mark == "guessed" || mark == "inferred") {
                v->addWidget(words(tr("No line of printer.cfg says it."), l.softer));
            }
            h->addLayout(v, 1);
            const QString path = it["path"].toString();
            QString show;
            if (path.startsWith(QStringLiteral("parts.")))
                show = QStringLiteral("part:") + path.section('.', 1, 1);
            else if (path.startsWith(QStringLiteral("mechanics.")))
                show = QStringLiteral("mech");
            if (!show.isEmpty()) {
                auto *go = button(tr("Show"), "small");
                go->setToolTip(tr("Close this and show it on the Hardware page"));
                connect(go, &QPushButton::clicked, this, [this, show] {
                    goTo = show;
                    accept();
                });
                h->addWidget(go, 0, Qt::AlignTop);
            }
            auto *ok = button(tr("Confirm"), "small");
            ok->setObjectName(QStringLiteral("hwConfirm:%1").arg(n + 1));
            ok->setToolTip(known(mark) && !path.startsWith(QStringLiteral("draft.")) ? tr("It is right as it is: the mark is removed") : tr("Seen: it leaves this list"));
            connect(ok, &QPushButton::clicked, this, [this, path] { confirm({path}, QString()); });
            h->addWidget(ok, 0, Qt::AlignTop);
            body->addWidget(card);
        }
        left->setText(!draft ? (state["accepted"].toBool() ? tr("Reviewed: no longer a draft.") : QString())
                             : items.isEmpty() ? QString() : items.size() == 1 ? tr("1 item left") : tr("%1 items left").arg(items.size()));
        if (draft) {
            auto *done = addButton(tr("Mark as reviewed"), items.isEmpty() ? "main" : "plain");
            done->setToolTip(tr("Ends the draft. What it was made from stays in the file."));
            connect(done, &QPushButton::clicked, this, [this] {
                if (!items.isEmpty()
                    && !ask(this, tr("Mark as reviewed"),
                            paras({items.size() == 1 ? tr("1 item is not confirmed yet.") : tr("%1 items are not confirmed yet.").arg(items.size()),
                                   tr("The hardware file stops being a draft all the same. The marks stay beside their values on the Hardware page, and you can come back to this list from the ··· menu.")}),
                            tr("Mark as reviewed")))
                    return;
                send(QJsonObject{{"op", "accept"}});
            });
        }
        auto *close = addButton(tr("Close"), draft && items.isEmpty() ? "plain" : "main");
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
    }
};

} // namespace hwk
