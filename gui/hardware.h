// The manager's Hardware page.
//
// A printer on its own hardware file (hw-netlist-design.md, format 3: `scribbler hw ID ...`) gets
// HardwarePage's editable view: the config check's findings at the top in plain sentences, the
// controller chips' run mode (emulated or simulated), a tree on the left (boards > chips > parts,
// plain names first) and the chosen thing's detail on the right - what it is, where it is
// plugged, its values with unit and range, its note - with Move, "Disable, but keep it here" and
// Take it out; Add a part, Undo and a short history above. Every change is one command of the
// core (nvm_hw_do_json) written into the file in place; it takes effect at the printer's next
// start, which the page says. Nothing here writes the printer's printer.cfg.
//
// A printer that still follows its printer.cfg (Legacy) keeps the earlier page (LegacyHardware:
// the machine as a tree and a pin table), under one action: "Move to template…" where its model
// has a template - a dialog with what would differ, in words (`hw ID adopt --dry-run`), and Move
// (Move anyway where it differs) - and one line where it has none. A start moves such a printer
// by itself where the template gives exactly its hardware (hw::netlist::adopt::at_start). Its
// chips' run mode is set here too (a setting of the printer).
#pragma once
#include "widgets.h"
#include "shell.h"
#include "settings.h"
#include "holdertable.h"
#include "klipperrestart.h"

// A splitter of the Hardware page: its handles a little wider, and shown as a line under the mouse
inline void hwSplitterLook(QSplitter *s)
{
    const shell::Look l = shell::look();
    s->setHandleWidth(9);
    s->setStyleSheet(QStringLiteral("QSplitter::handle:vertical { background: transparent; margin: 3px 40%; border-radius: 1px; }"
                                    "QSplitter::handle:vertical:hover, QSplitter::handle:vertical:pressed { background: %1; }")
                         .arg(shell::blend(l.line, l.text, 0.35).name()));
}

// What the check of a machine file found (hw::check: {level, at, what}), as one line - "2 problems
// and 1 warning with this hardware description" - with Show / Hide over a list in plain sentences,
// grouped: a chip family the library lacks once, with the pins it leaves unchecked counted under
// it; the pins a family does not have, the pins several parts share, by family; anything else by
// its sentence. Closed, it is one line high; open, as high as the splitter it sits in gives it.
class HwFindings : public QFrame
{
public:
    std::function<void(bool)> onToggle;     // opened (true) or closed by its Show / Hide

    explicit HwFindings(QWidget *parent = nullptr) : QFrame(parent)
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 4, 0, 0);
        v->setSpacing(4);
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        dot = new QLabel;
        dot->setFixedSize(10, 10);
        h->addWidget(dot);
        summary = new QLabel;
        summary->setTextFormat(Qt::PlainText);
        h->addWidget(summary, 1);
        toggle = new QPushButton;
        toggle->setProperty("shell", "link");
        toggle->setCursor(Qt::PointingHandCursor);
        toggle->setFlat(true);
        connect(toggle, &QPushButton::clicked, this, [this] {
            setOpen(!open);
            if (onToggle)
                onToggle(open);
        });
        h->addWidget(toggle);
        v->addLayout(h);
        list = new QTreeWidget;
        list->setHeaderHidden(true);
        list->setColumnCount(1);
        list->setWordWrap(true);
        list->setUniformRowHeights(false);
        list->setSelectionMode(QAbstractItemView::NoSelection);
        list->setFocusPolicy(Qt::NoFocus);
        list->setMinimumHeight(0);
        v->addWidget(list, 1);
        setOpen(false);
    }

    bool isOpen() const { return open; }
    int count() const { return groups; }
    // the height of its one line (closed)
    int lineHeight() const { return qMax(toggle->sizeHint().height(), summary->sizeHint().height()) + 6; }
    // the height that shows the whole list as it is opened now (its line, then every row)
    int wholeHeight() const
    {
        int rows = 0;
        for (QTreeWidgetItemIterator it(list); *it; ++it)
            if (!(*it)->parent() || (*it)->parent()->isExpanded())
                rows++;
        const int row = rows ? qMax(list->sizeHintForRow(0), fontMetrics().height() + 4) : 0;
        return lineHeight() + 4 + rows * row + 2 * list->frameWidth() + 6;
    }

    void setOpen(bool o)
    {
        open = o;
        list->setVisible(o);
        toggle->setText(o ? tr("Hide") : tr("Show"));
        toggle->setAccessibleName(o ? tr("Hide problems with the hardware description") : tr("Show problems with the hardware description"));
        setMaximumHeight(o ? QWIDGETSIZE_MAX : lineHeight());
        setMinimumHeight(o ? lineHeight() + 2 * fontMetrics().height() : lineHeight());
    }

    // the check's findings, as nvm_hw_view_json's "issues" has them
    void setIssues(const QJsonArray &issues)
    {
        struct Group {
            QString level, title, tip;
            QStringList lines;
            bool placeInTitle = false;  // one place, said in the title already
        };
        QList<Group> out;
        QMap<QString, int> at;      // a group's key -> its place in out
        auto group = [&](const QString &key, const QString &level) -> Group & {
            if (!at.contains(key)) {
                at[key] = int(out.size());
                out.append(Group{level, QString(), QString(), {}, false});
            }
            Group &g = out[at[key]];
            if (level == "error")
                g.level = level;
            return g;
        };
        // "parts.docks.heads[0].dock_pin" -> "docks (heads[0].dock_pin)"
        auto where = [](const QString &a) {
            if (!a.startsWith(QStringLiteral("parts.")))
                return a;
            const QString rest = a.mid(6);
            const int dotAt = rest.indexOf('.');
            return dotAt < 0 ? rest : QStringLiteral("%1 (%2)").arg(rest.left(dotAt), rest.mid(dotAt + 1));
        };
        static const QRegularExpression family(QStringLiteral("^chip \"([^\"]+)\": family \"([^\"]+)\" is not in the library$"));
        static const QRegularExpression noPin(QStringLiteral("^\"([^\":]+):([^\"]+)\": a (\\S+) has no pin (\\S+)$"));
        static const QRegularExpression notAdc(QStringLiteral("^\"([^\":]+):([^\"]+)\": (\\S+) is not an analogue input of a (\\S+)$"));
        static const QRegularExpression shared(QStringLiteral("^used by (.+): shared on purpose"));
        // first the families the library lacks: the pins on their chips are then not checked, not wrong
        QMap<QString, QStringList> missing;     // family -> its chips
        for (const auto &v : issues) {
            const auto m = family.match(v.toObject()["what"].toString());
            if (m.hasMatch())
                missing[m.captured(2)] << m.captured(1);
        }
        for (auto it = missing.begin(); it != missing.end(); ++it)
            group(QStringLiteral("family:") + it.key(), QStringLiteral("error"));
        QMap<QString, int> unchecked;
        for (const auto &v : issues) {
            const QJsonObject o = v.toObject();
            const QString what = o["what"].toString(), level = o["level"].toString(), a = o["at"].toString();
            QRegularExpressionMatch m;
            if ((m = family.match(what)).hasMatch())
                continue;
            if ((m = noPin.match(what)).hasMatch()) {
                const QString fam = m.captured(3), ref = m.captured(1) + ":" + m.captured(2);
                if (missing.contains(fam)) {
                    group(QStringLiteral("family:") + fam, level).lines << tr("%1 on %2").arg(where(a), ref);
                    unchecked[fam]++;
                } else {
                    Group &g = group(QStringLiteral("nopin:") + fam, level);
                    g.lines << tr("%1 on %2").arg(where(a), ref);
                    g.title = g.lines.size() == 1 ? tr("1 part on a pin that a %1 does not have").arg(fam.toUpper())
                                                   : tr("%1 parts on pins that a %2 does not have").arg(g.lines.size()).arg(fam.toUpper());
                    g.tip = tr("These pins are not among the %1 pins in the parts library.").arg(fam.toUpper());
                }
            } else if ((m = notAdc.match(what)).hasMatch()) {
                const QString fam = m.captured(4);
                Group &g = group(QStringLiteral("adc:") + fam, level);
                g.lines << tr("%1 on %2:%3").arg(where(a), m.captured(1), m.captured(2));
                g.title = g.lines.size() == 1 ? tr("1 analogue input on a pin that is not analogue-capable on a %1").arg(fam.toUpper())
                                               : tr("%1 analogue inputs on pins that are not analogue-capable on a %2").arg(g.lines.size()).arg(fam.toUpper());
            } else if ((m = shared.match(what)).hasMatch()) {
                Group &g = group(QStringLiteral("shared"), level);
                g.lines << tr("%1: %2").arg(a, m.captured(1));
                g.title = g.lines.size() == 1 ? tr("1 pin used by several parts") : tr("%1 pins used by several parts").arg(g.lines.size());
                g.tip = tr("Either shared on purpose (one wire for several drivers, a test trace) - or two parts on one pin by mistake.");
            } else {
                Group &g = group(QStringLiteral("what:") + what, level);
                g.lines << where(a);
                const QString s = what.isEmpty() ? what : what.left(1).toUpper() + what.mid(1);
                g.placeInTitle = g.lines.size() == 1;
                g.title = g.placeInTitle ? tr("%1 (%2)").arg(s, where(a)) : tr("%1 (%2 places)").arg(s).arg(g.lines.size());
            }
        }
        for (auto it = missing.begin(); it != missing.end(); ++it) {
            Group &g = group(QStringLiteral("family:") + it.key(), QStringLiteral("error"));
            const int n = unchecked.value(it.key());
            g.title = n ? tr("Chip family %1 is not in the parts library (%2): %3 on %4 could not be checked")
                              .arg(it.key().toUpper(), it.value().join(", "), n == 1 ? tr("1 pin") : tr("%1 pins").arg(n), it.value().size() == 1 ? tr("it") : tr("them"))
                        : tr("Chip family %1 is not in the parts library (%2)").arg(it.key().toUpper(), it.value().join(", "));
            g.tip = tr("Without the family, scribbler does not know the chip's pins, so every pin on it is reported as unknown.");
        }
        list->clear();
        int errors = 0, warnings = 0, lines = 0;
        for (const Group &g : std::as_const(out))
            lines += g.placeInTitle ? 0 : int(g.lines.size());
        const shell::Look l = shell::look();
        for (const Group &g : std::as_const(out)) {
            (g.level == "error" ? errors : warnings)++;
            auto *it = new QTreeWidgetItem(list, {g.title});
            it->setToolTip(0, g.tip.isEmpty() ? g.title : g.title + "\n" + g.tip);
            it->setForeground(0, g.level == "error" ? l.text : l.soft);
            if (!g.placeInTitle)
                for (const QString &line : g.lines) {
                    auto *c = new QTreeWidgetItem(it, {line});
                    c->setForeground(0, l.soft);
                }
            // (a short list open at once; a long one by its groups)
            it->setExpanded(lines <= 8);
        }
        groups = errors + warnings;
        const QString pr = errors == 1 ? tr("1 problem") : tr("%1 problems").arg(errors), w = warnings == 1 ? tr("1 warning") : tr("%1 warnings").arg(warnings);
        const QString s = errors && warnings ? tr("%1 and %2 with this hardware description").arg(pr, w)
                          : errors           ? tr("%1 with this hardware description").arg(pr)
                                             : tr("%1 about this hardware description").arg(w);
        summary->setText(s);
        QPalette p = summary->palette();
        p.setColor(QPalette::WindowText, errors ? l.waitText : l.soft);
        summary->setPalette(p);
        dot->setStyleSheet(QStringLiteral("background: %1; border-radius: 5px;").arg((errors ? l.dotWait : l.softer).name()));
        setVisible(groups > 0);
    }

private:
    QLabel *dot, *summary;
    QPushButton *toggle;
    QTreeWidget *list;
    bool open = false;
    int groups = 0;
};

// The earlier page, for a printer that follows its printer.cfg: the machine as its description
// has it - boards, their chips, the parts on each chip's pins - and a pin table per chip, with
// Add part, Take out and the export of config lines for its format 1 machine file.
class LegacyHardware : public QWidget
{
public:
    explicit LegacyHardware(QWidget *parent = nullptr) : QWidget(parent)
    {
        auto *l = new QVBoxLayout(this);
        l->setContentsMargins(0, 0, 0, 0);
        lead = new QLabel;
        lead->setWordWrap(true);
        l->addWidget(lead);
        // the parts tree (with what acts on it), the pin table and the findings, one above the other: the
        // user drags their shares (kept in the settings); the tree has the most and never fewer than five rows
        split = new QSplitter(Qt::Vertical);
        split->setChildrenCollapsible(false);
        hwSplitterLook(split);
        auto *treeBox = new QWidget;
        auto *tl = new QVBoxLayout(treeBox);
        tl->setContentsMargins(0, 0, 0, 0);
        tree = new QTreeWidget;
        tree->setHeaderLabels({tr("Part"), tr("What"), tr("Wired to")});
        tree->setRootIsDecorated(true);
        tree->setAlternatingRowColors(true);
        tree->header()->setStretchLastSection(true);
        tree->setMinimumHeight(tree->header()->sizeHint().height() + 5 * (fontMetrics().height() + 8) + 4);
        tl->addWidget(tree, 1);
        split->addWidget(treeBox);
        pins = new QTreeWidget;
        pins->setHeaderLabels({tr("Pin"), tr("Functions"), tr("In printer.cfg"), tr("Connected")});
        pins->setRootIsDecorated(true);
        pins->setAlternatingRowColors(true);
        pins->setSelectionMode(QAbstractItemView::NoSelection);
        pins->header()->setStretchLastSection(true);
        auto *pinBox = new QWidget;
        auto *pl = new QVBoxLayout(pinBox);
        pl->setContentsMargins(0, 0, 0, 0);
        freeOnly = new QCheckBox(tr("Free pins only"));
        pl->addWidget(freeOnly);
        pl->addWidget(pins, 1);
        pins->setMinimumHeight(pins->header()->sizeHint().height() + (fontMetrics().height() + 8) + 4);
        split->addWidget(pinBox);
        findings = new HwFindings;
        findings->hide();
        split->addWidget(findings);
        split->setStretchFactor(0, 3);
        split->setStretchFactor(1, 2);
        split->setStretchFactor(2, 0);
        split->setSizes({420, 220, findings->lineHeight()});
        split->restoreState(QSettings().value(QStringLiteral("hardware/legacy/split")).toByteArray());
        findings->setOpen(QSettings().value(QStringLiteral("hardware/legacy/findings-open"), false).toBool());
        findings->onToggle = [this](bool open) {
            QSettings().setValue(QStringLiteral("hardware/legacy/findings-open"), open);
            fitFindings();
        };
        connect(split, &QSplitter::splitterMoved, this, [this] {
            QSettings s;
            s.setValue(QStringLiteral("hardware/legacy/split"), split->saveState());
            if (findings->isOpen())
                s.setValue(QStringLiteral("hardware/legacy/findings-height"), split->sizes().value(2));
        });
        l->addWidget(split, 1);
        auto *row = new QHBoxLayout;
        addB = new QPushButton(themed("list-add", QStyle::SP_FileDialogNewFolder), tr("Add part…"));
        addB->setToolTip(tr("Add a thermistor, another heater or a fan on unused pins: wired into the simulated printer from its next start"));
        removeB = new QPushButton(themed("list-remove", QStyle::SP_DialogCloseButton), tr("Remove"));
        removeB->setToolTip(tr("Remove the selected part from the printer"));
        cfgB = new QPushButton(tr("Export the config lines…"));
        cfgB->setToolTip(tr("The printer.cfg lines needed to match this hardware: save them to a file on this computer or copy them, and apply them yourself. scribbler never writes the printer's configuration."));
        row->addWidget(addB);
        row->addWidget(removeB);
        row->addStretch(1);
        row->addWidget(cfgB);
        tl->addLayout(row);
        said = new QLabel;
        said->setWordWrap(true);
        said->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->addWidget(said);
        connect(tree, &QTreeWidget::itemSelectionChanged, this, [this] { enable(); });
        connect(freeOnly, &QCheckBox::toggled, this, [this] { showPins(); });
        connect(addB, &QPushButton::clicked, this, [this] { add(); });
        connect(removeB, &QPushButton::clicked, this, [this] { takeOut(); });
        connect(cfgB, &QPushButton::clicked, this, [this] { config(); });
        enable();
    }

    bool brief = false;     // under HardwarePage's words: the lead only where it has something to say

    // The printer's hardware, fetched anew.
    void load(const QString &printer)
    {
        lead->setVisible(true);
        if (printer != id)
            said->clear();
        id = printer;
        QByteArray i = id.toUtf8();
        QString asked = id;
        lead->setText(tr("Reading the printer's hardware…"));
        async(this, [i] { return take(nvm_hw_view_json(i.constData())); }, [this, asked](const QJsonObject &r) {
            if (asked == id)
                show(r);
        });
    }

private:
    // the findings' share of the splitter after Show / Hide or new findings: open, the height it had (a few
    // lines at first), taken from the tree; closed, its one line, the rest back to the tree
    void fitFindings()
    {
        QList<int> s = split->sizes();
        if (s.size() < 3)
            return;
        const int now = s[2];
        int want = findings->lineHeight();
        if (findings->isOpen() && findings->count() > 0) {
            // (what the user dragged it to, else a few lines; no more than its list needs)
            const int dragged = QSettings().value(QStringLiteral("hardware/legacy/findings-height"), 0).toInt();
            want = qMin(findings->wholeHeight(), dragged > 0 ? dragged : findings->lineHeight() + 6 * fontMetrics().height());
        }
        if (findings->isHidden())
            want = 0;
        s[0] += now - want;
        s[2] = want;
        split->setSizes(s);
    }

    static QFont bold(QFont f)
    {
        f.setBold(true);
        return f;
    }

    // "nozzle:PB7" -> "PB7 · I2C0 SDA", from the pin table
    QString pinText(const QString &ref) const
    {
        const QString chip = ref.section(':', 0, 0), pin = ref.section(':', 1);
        for (const auto &c : data["pins"].toArray()) {
            if (c.toObject()["chip"].toString() != chip)
                continue;
            for (const auto &p : c.toObject()["pins"].toArray()) {
                const QJsonObject o = p.toObject();
                if (o["pin"].toString() == pin)
                    return o["function"].toString().isEmpty() ? pin : QStringLiteral("%1 · %2").arg(pin, o["function"].toString());
            }
        }
        return pin;
    }

    // a part's wiring on one chip: "step PC2, dir PB9"
    static void wiring(const QJsonValue &v, const QString &field, QList<QPair<QString, QString>> &out)
    {
        if (v.isString()) {
            const QString s = v.toString();
            static const QRegularExpression ref(QStringLiteral("^[a-z][a-z0-9_]*:P[A-Z][0-9]{1,2}$"));
            if (ref.match(s).hasMatch())
                out << qMakePair(field, s);
        } else if (v.isArray()) {
            const QJsonArray a = v.toArray();
            for (qsizetype i = 0; i < a.size(); i++)
                wiring(a[i], QStringLiteral("%1[%2]").arg(field).arg(i), out);
        } else if (v.isObject()) {
            const QJsonObject o = v.toObject();
            for (auto it = o.begin(); it != o.end(); ++it)
                wiring(it.value(), field.isEmpty() ? it.key() : field + "." + it.key(), out);
        }
    }

    void show(const QJsonObject &r)
    {
        data = r;
        tree->clear();
        if (!r["ok"].toBool()) {
            lead->setText(r["error"].toString());
            findings->setIssues(QJsonArray());
            pins->clear();
            enable();
            return;
        }
        const bool running = r["running"].toBool();
        QString t = r["own"].toBool() ? tr("The printer's hardware, as described in its machine file (hardware.json).")
                                      : tr("This printer has no machine file yet: what is shown comes from its description. The first change creates one.");
        t += " " + (r["follows"].toBool() ? tr("The simulated printer is built from it on every start.")
                                          : tr("The simulated printer is still built from printer.cfg; a change here switches it to the machine file."));
        // a printer that runs from a hardware.json of its own (format 3): read only here until its editing page
        // is there; what is shown is the machine as the simulator has it
        const QJsonObject own3 = r["hardware_file"].toObject();
        if (!own3.isEmpty()) {
            QStringList chips;
            for (const auto &c : own3["chips"].toArray())
                chips << QStringLiteral("%1 %2").arg(c.toObject()["name"].toString(), c.toObject()["run"].toString());
            const int changes = own3["changes"].toArray().size();
            t = tr("This printer runs from its own hardware file (hardware.json, format 3), made from the template %1 (rev %2), %3. "
                   "Controller chips: %4 (emulated: the chip's actual firmware in an emulated processor, the most accurate; simulated: our own "
                   "translation of the firmware into scribbler's engine, fast and only as accurate as our translation); its own computer is "
                   "always emulated. Below is the machine as the simulator sees it, read-only: "
                   "edit the file by hand (it is checked on every start), and set its chips on the Tweaks page of its window or with `scribbler hw %5 run`.")
                    .arg(own3["template"].toString(tr("none")), QString::number(own3["template_rev"].toInt()),
                         changes ? tr("%n change(s) from it", nullptr, changes) : tr("unchanged"), chips.join(", "), id);
            if (!own3["error"].toString().isEmpty())
                t += "\n" + own3["error"].toString();
        }
        if (running)
            t += " " + tr("It is running: changes take effect at its next start.");
        // fitted parts printer.cfg does not have; what earlier versions wrote into it
        for (const auto &n : r["notices"].toArray())
            t += "\n" + n.toString();
        if (brief) {
            // (under the new page's own words: only what earlier versions left, and parts printer.cfg lacks)
            QStringList n;
            for (const auto &x : r["notices"].toArray())
                n << x.toString();
            t = n.join("\n");
        }
        lead->setText(t);
        lead->setVisible(!t.isEmpty());
        const QJsonObject f = r["file"].toObject();
        const QJsonArray parts = f["parts"].toArray();
        QSet<QString> placed;
        auto group = [this](QTreeWidgetItem *parent, const QStringList &cols) {
            auto *g = parent ? new QTreeWidgetItem(parent, cols) : new QTreeWidgetItem(tree, cols);
            g->setFont(0, bold(g->font(0)));
            g->setFlags(Qt::ItemIsEnabled);
            return g;
        };
        auto partItem = [this](QTreeWidgetItem *parent, const QJsonObject &p, const QString &where) {
            QString what = p["kind"].toString();
            if (!p["use"].toString().isEmpty())
                what += " " + p["use"].toString();
            if (!p["part"].toString().isEmpty())
                what += " (" + p["part"].toString() + ")";
            auto *it = new QTreeWidgetItem(parent, {p["id"].toString(), what, where});
            it->setData(0, Qt::UserRole, p["id"].toString());
            it->setToolTip(2, where);
            if (p.contains("klipper"))
                it->setToolTip(0, tr("Added here: printer.cfg section [%1]").arg(p["klipper"].toObject()["section"].toString()));
            return it;
        };
        for (const auto &bv : f["boards"].toArray()) {
            const QJsonObject b = bv.toObject();
            auto *bi = group(nullptr, {tr("Board %1").arg(b["id"].toString()), b["part"].toString(), b["host"].toBool() ? tr("runs Linux and Klipper") : QString()});
            for (const auto &cv : b["chips"].toArray()) {
                const QJsonObject c = cv.toObject();
                const QString cid = c["id"].toString();
                QString line;
                for (const auto &lv : f["links"].toArray())
                    if (lv.toObject()["to"].toString() == cid && lv.toObject()["via"].toString() != "rs485")
                        line = QStringLiteral("%1 (%2)").arg(lv.toObject()["via"].toString(), lv.toObject()["serial"].toString());
                auto *ci = group(bi, {tr("Chip %1").arg(cid), QStringLiteral("%1, %2").arg(c["family"].toString().toUpper(), c["run"].toString()),
                                      line.isEmpty() ? c["firmware"].toString() : tr("%1, line %2").arg(c["firmware"].toString(), line)});
                for (const auto &pv : parts) {
                    const QJsonObject p = pv.toObject();
                    if (p["empty"].toBool())
                        continue;
                    QList<QPair<QString, QString>> w;
                    wiring(p["sim"], QString(), w);
                    QStringList here;
                    for (const auto &x : w)
                        if (x.second.section(':', 0, 0) == cid)
                            here << QStringLiteral("%1 %2").arg(x.first, pinText(x.second));
                    if (here.isEmpty())
                        continue;
                    placed.insert(p["id"].toString());
                    partItem(ci, p, here.join(", "));
                }
            }
        }
        QTreeWidgetItem *rest = nullptr;
        for (const auto &pv : parts) {
            const QJsonObject p = pv.toObject();
            if (p["empty"].toBool() || placed.contains(p["id"].toString()))
                continue;
            if (!rest)
                rest = group(nullptr, {tr("Not on any chip's pins")});
            partItem(rest, p, QString());
        }
        if (!f["attachments"].toArray().isEmpty()) {
            auto *g = group(nullptr, {tr("Attached"), QString(), tr("scribbler attach / the USB page")});
            for (const auto &av : f["attachments"].toArray()) {
                const QJsonObject a = av.toObject();
                QStringList p;
                for (const auto &x : a["pins"].toArray())
                    p << pinText(x.toString());
                new QTreeWidgetItem(g, {a["record"].toObject()["name"].toString(), QStringLiteral("%1 %2").arg(a["kind"].toString(), a["record"].toObject()["type"].toString()), p.join(", ")});
            }
        }
        if (!f["notes"].toArray().isEmpty()) {
            auto *g = group(nullptr, {tr("Guessed (not in any file)")});
            for (const auto &v : f["notes"].toArray()) {
                auto *it = new QTreeWidgetItem(g, {v.toString()});
                it->setFirstColumnSpanned(true);
            }
            g->setExpanded(false);
        }
        for (int i = 0; i < tree->topLevelItemCount(); i++) {
            auto *top = tree->topLevelItem(i);
            if (top->text(0) != tr("Guessed (not in any file)")) {
                top->setExpanded(true);
                for (int j = 0; j < top->childCount(); j++)
                    top->child(j)->setExpanded(true);
            }
        }
        tree->resizeColumnToContents(0);
        tree->resizeColumnToContents(1);
        findings->setIssues(r["issues"].toArray());
        fitFindings();
        showPins();
        enable();
    }

    void showPins()
    {
        pins->clear();
        for (const auto &cv : data["pins"].toArray()) {
            const QJsonObject c = cv.toObject();
            const QString fam = c["family"].toString().toUpper(), board = c["board"].toString();
            auto *ci = new QTreeWidgetItem(pins, {tr("Chip %1").arg(c["chip"].toString()), board.isEmpty() ? fam : QStringLiteral("%1 on %2").arg(fam, board),
                                                  tr("as %1").arg(c["cfg_name"].toString())});
            ci->setFont(0, bold(ci->font(0)));
            for (const auto &pv : c["pins"].toArray()) {
                const QJsonObject p = pv.toObject();
                QStringList on;
                for (const auto &x : p["parts"].toArray())
                    on << x.toString();
                const bool used = !on.isEmpty() || p["in_config"].toBool();
                if (freeOnly->isChecked() && used)
                    continue;
                auto *it = new QTreeWidgetItem(ci, {p["pin"].toString(), p["function"].toString(), p["in_config"].toBool() ? tr("used") : QString(), on.join(", ")});
                it->setToolTip(0, p["cfg"].toString());
                if (!used)
                    it->setForeground(3, palette().placeholderText());
            }
            ci->setExpanded(true);
        }
        pins->resizeColumnToContents(0);
        pins->resizeColumnToContents(1);
    }

    QString chosenPart() const
    {
        auto *it = tree->currentItem();
        return it ? it->data(0, Qt::UserRole).toString() : QString();
    }

    void enable()
    {
        const bool ok = data["ok"].toBool() && !busy;
        // (a printer on a format 3 hardware.json: the editing commands for it are not there yet)
        const bool own3 = data["hardware_file"].isObject();
        addB->setEnabled(ok && !own3);
        cfgB->setEnabled(ok && !own3);
        removeB->setEnabled(ok && !own3 && !chosenPart().isEmpty());
    }

    // The free pins, as printer.cfg writes them, for a field: (text, shown as)
    QList<QPair<QString, QString>> freePins(bool analog) const
    {
        QList<QPair<QString, QString>> out;
        for (const auto &cv : data["pins"].toArray())
            for (const auto &pv : cv.toObject()["pins"].toArray()) {
                const QJsonObject p = pv.toObject();
                if (!p["parts"].toArray().isEmpty() || p["in_config"].toBool() || p["cfg"].toString().isEmpty())
                    continue;
                if (analog && !p["function"].toString().contains("ADC"))
                    continue;
                out << qMakePair(p["cfg"].toString(), p["function"].toString().isEmpty() ? p["cfg"].toString() : QStringLiteral("%1 · %2").arg(p["cfg"].toString(), p["function"].toString()));
            }
        return out;
    }

    void add()
    {
        QDialog d(this);
        d.setWindowTitle(tr("Add a part"));
        auto *l = new QVBoxLayout(&d);
        auto *which = new QComboBox;
        for (const auto &v : data["templates"].toArray())
            which->addItem(v.toObject()["name"].toString(), v.toObject()["id"].toString());
        l->addWidget(which);
        auto *about = new QLabel;
        about->setWordWrap(true);
        l->addWidget(about);
        auto *formBox = new QWidget;
        l->addWidget(formBox);
        // (two fields on one pin: said here, and Add waits - not after the dialog has closed and what was typed is gone)
        auto *clash = new QLabel;
        clash->setWordWrap(true);
        clash->hide();
        l->addWidget(clash);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Add"));
        l->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        QHash<QString, std::function<QString()>> fields;
        QList<QPair<QString, std::function<QString()>>> pinFields;      // (label, the pin chosen), in the form's order
        auto check = [&] {
            QHash<QString, QString> seen;       // pin -> the field that has it
            QString said;
            for (const auto &f : std::as_const(pinFields)) {
                const QString pin = f.second();
                if (pin.isEmpty())
                    continue;
                if (seen.contains(pin) && said.isEmpty())
                    said = tr("\"%1\" and \"%2\" are both on %3: each needs its own pin.").arg(seen[pin], f.first, pin);
                seen.insert(pin, f.first);
            }
            clash->setText(said);
            clash->setVisible(!said.isEmpty());
            buttons->button(QDialogButtonBox::Ok)->setEnabled(said.isEmpty());
        };
        auto build = [&] {
            fields.clear();
            pinFields.clear();
            QSet<QString> taken;        // pins the fields above start on
            delete formBox->layout();
            for (auto *w : formBox->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly))
                delete w;
            auto *form = new QFormLayout(formBox);
            QJsonObject t;
            for (const auto &v : data["templates"].toArray())
                if (v.toObject()["id"].toString() == which->currentData().toString())
                    t = v.toObject();
            about->setText(t["about"].toString());
            for (const auto &pv : t["params"].toArray()) {
                const QJsonObject p = pv.toObject();
                const QString what = p["what"].toString(), key = p["key"].toString(), def = p["default"].toString();
                if (what == "pin" || what == "pin?" || what == "analog") {
                    auto *c = new QComboBox;
                    if (what == "pin?")
                        c->addItem(tr("none"), QString());
                    for (const auto &x : freePins(what == "analog"))
                        c->addItem(x.second, x.first);
                    c->setEditable(true);
                    // it starts on the first pin that fits and that no field above starts on
                    for (int i = 0; i < c->count() && what != "pin?"; i++)
                        if (!c->itemData(i).toString().isEmpty() && !taken.contains(c->itemData(i).toString())) {
                            c->setCurrentIndex(i);
                            taken.insert(c->itemData(i).toString());
                            break;
                        }
                    form->addRow(p["label"].toString() + ":", c);
                    fields[key] = [c] {
                        // a pin typed by hand, or the one chosen
                        const int i = c->findText(c->currentText());
                        return i >= 0 ? c->itemData(i).toString() : c->currentText().section(QStringLiteral(" · "), 0, 0).trimmed();
                    };
                    pinFields << qMakePair(p["label"].toString(), fields[key]);
                    QObject::connect(c, &QComboBox::currentTextChanged, &d, [&] { check(); });
                } else if (what == "thermistor" || what.contains('|')) {
                    auto *c = new QComboBox;
                    const QJsonArray kinds = data["thermistor_types"].toArray();
                    const QStringList choices = what == "thermistor" ? [&] { QStringList s; for (const auto &k : kinds) s << k.toString(); return s; }() : what.split('|');
                    c->addItems(choices);
                    c->setCurrentText(def);
                    form->addRow(p["label"].toString() + ":", c);
                    fields[key] = [c] { return c->currentText(); };
                } else {
                    auto *e = new QLineEdit(def);
                    form->addRow(p["label"].toString() + ":", e);
                    fields[key] = [e] { return e->text().trimmed(); };
                }
            }
            check();
        };
        connect(which, &QComboBox::currentIndexChanged, &d, [&] { build(); });
        build();
        if (d.exec() != QDialog::Accepted)
            return;
        QJsonObject values;
        for (auto it = fields.begin(); it != fields.end(); ++it)
            values[it.key()] = it.value()();
        change(QJsonObject{{"op", "add"}, {"template", which->currentData().toString()}, {"values", values}});
    }

    void takeOut()
    {
        const QString part = chosenPart();
        if (part.isEmpty())
            return;
        if (QMessageBox::question(this, tr("Remove"), tr("Remove %1 from the printer?").arg(part)) != QMessageBox::Yes)
            return;
        change(QJsonObject{{"op", "remove"}, {"part", part}});
    }

    void change(const QJsonObject &op)
    {
        QByteArray i = id.toUtf8(), o = QJsonDocument(op).toJson(QJsonDocument::Compact);
        busy = true;
        enable();
        said->setText(tr("Changing the hardware…"));
        async(this, [i, o] { return take(nvm_hw_change_json(i.constData(), o.constData())); }, [this](const QJsonObject &r) {
            busy = false;
            if (!r["ok"].toBool()) {
                said->setText(r["error"].toString());
                QMessageBox::warning(this, tr("Hardware"), r["error"].toString());
                enable();
                return;
            }
            QStringList t{r["did"].toString()};
            for (const auto &n : r["notes"].toArray())
                t << n.toString();
            said->setText(t.join("\n"));
            load(id);
            exportDialog(r["printer_cfg"].toObject(), t.join("\n"));
        });
    }

    // The lines printer.cfg would need (nothing is written to the printer): shown, to save to a
    // file on this computer or to copy. `did`: what was just changed, if this follows a change.
    void exportDialog(const QJsonObject &e, const QString &did)
    {
        QStringList changes;
        for (const auto &c : e["changes"].toArray())
            changes << c.toString();
        const bool unread = e["why_not"].isString();
        if (!did.isEmpty() && changes.isEmpty() && !unread)
            return; // (a change printer.cfg need not follow: said in the page's line)
        QDialog d(this);
        d.setWindowTitle(tr("Export the config lines"));
        auto *l = new QVBoxLayout(&d);
        d.resize(760, changes.isEmpty() ? 200 : 560);
        QString head = did.isEmpty() ? QString() : did.toHtmlEscaped().replace("\n", "<br>") + "<br><br>";
        if (unread)
            head += tr("Could not read the printer's configuration to work out what it needs: %1").arg(e["why_not"].toString().toHtmlEscaped());
        else if (changes.isEmpty())
            head += tr("printer.cfg already matches the hardware: nothing to add or change.");
        else
            head += tr("The printer's printer.cfg does not match this yet. These are the lines it needs: save them to a file on this computer or copy them, "
                       "and apply them yourself (the Files tab, Mainsail or Fluidd, adb). Nothing is written to the printer from here. Configuration %1.")
                        .arg(e["source"].toString().toHtmlEscaped());
        auto *h = new QLabel(head);
        h->setWordWrap(true);
        h->setTextFormat(Qt::RichText);
        l->addWidget(h);
        QPlainTextEdit *text = nullptr;
        QCheckBox *asDiff = nullptr;
        if (!changes.isEmpty()) {
            asDiff = new QCheckBox(tr("As a diff against the current configuration (for patch -p1)"));
            l->addWidget(asDiff);
            text = new QPlainTextEdit;
            text->setReadOnly(true);
            text->setLineWrapMode(QPlainTextEdit::NoWrap);
            text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            text->setPlainText(e["lines"].toString());
            l->addWidget(text, 1);
            connect(asDiff, &QCheckBox::toggled, text, [text, e](bool on) { text->setPlainText(e[on ? "diff" : "lines"].toString()); });
        }
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        if (text) {
            auto *save = buttons->addButton(tr("Save to a file…"), QDialogButtonBox::ActionRole);
            auto *copy = buttons->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
            connect(copy, &QPushButton::clicked, &d, [text] { QGuiApplication::clipboard()->setText(text->toPlainText()); });
            connect(save, &QPushButton::clicked, &d, [this, &d, text, asDiff] {
                const QString name = QStringLiteral("%1-config-lines.%2").arg(id, asDiff->isChecked() ? "diff" : "cfg");
                const QString file = QFileDialog::getSaveFileName(&d, tr("Save the config lines"), QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(name));
                if (file.isEmpty())
                    return;
                QFile f(file);
                if (!f.open(QIODevice::WriteOnly) || f.write(text->toPlainText().toUtf8()) < 0)
                    return (void)QMessageBox::warning(&d, tr("Export the config lines"), tr("%1 could not be written: %2").arg(file, f.errorString()));
                said->setText(tr("Config lines saved in %1 (on this computer; nothing was changed on the printer).").arg(file));
            });
        }
        connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        l->addWidget(buttons);
        d.exec();
    }

    void config()
    {
        QByteArray i = id.toUtf8();
        said->setText(tr("Reading printer.cfg…"));
        async(this, [i] { return take(nvm_hw_config_json(i.constData(), "export")); }, [this](const QJsonObject &r) {
            said->clear();
            if (!r["ok"].toBool())
                return (void)QMessageBox::warning(this, tr("Export the config lines"), r["error"].toString());
            exportDialog(r, QString());
        });
    }

    QString id;
    QJsonObject data;
    bool busy = false;
    QLabel *lead, *said;
    QSplitter *split;
    HwFindings *findings;
    QTreeWidget *tree, *pins;
    QCheckBox *freeOnly;
    QPushButton *addB, *removeB, *cfgB;
};

// ---------------------------------------------------------------------------------------------
// The editable page

namespace hwui {

// "model_fan" -> "Model fan"
inline QString human(const QString &id)
{
    QString s = id;
    s.replace('_', ' ');
    return s.isEmpty() ? s : s.left(1).toUpper() + s.mid(1);
}

// "Nebula Pad (Ingenic X2000E)" -> "Nebula Pad"
inline QString bare(const QString &name)
{
    const int at = name.indexOf(QStringLiteral(" ("));
    return at > 0 ? name.left(at) : name;
}

// The two words, as everywhere
inline QString emulatedMeans() { return QObject::tr("Emulated: runs the device's actual firmware in an emulated processor. Most accurate, heavier."); }
inline QString simulatedMeans() { return QObject::tr("Simulated: scribbler's own translation of the firmware's code into its engine. Fast; only as accurate as our translation."); }

inline void explainRunModes(QWidget *parent)
{
    QMessageBox::information(parent, QObject::tr("Emulated or simulated"),
        QObject::tr("<p><b>Emulated</b>: the chip runs the device's actual firmware in an emulated processor. The most accurate; "
                    "heavier - about one CPU core of this computer per chip.</p>"
                    "<p><b>Simulated</b>: scribbler's own translation of the firmware's code into its engine. Fast; only as "
                    "accurate as our translation.</p>"
                    "<p>The printer's own computer (Linux, Klipper, the screen) is always emulated. New printers start with "
                    "their controller chips simulated where that has been tested through a full print; any chip can be switched. "
                    "While the printer runs you can switch a chip right away (Klipper then loses it until you restart Klipper, "
                    "as with a real chip that is reset) or at the printer's next start.</p>"));
}

// A row of the tree: a name, a quiet word at its right, indented by its depth
class Row : public QAbstractButton
{
public:
    QString key, name, tag;
    int depth = 0;
    bool head = false, off = false, warn = false, amberTag = false;

    Row()
    {
        setCheckable(true);
        setAutoExclusive(false);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return {200, qMax(28, fontMetrics().height() + 10)}; }
    QSize minimumSizeHint() const override { return {120, sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0, 1, 0, -1);
        if (isChecked() || underMouse()) {
            p.setPen(Qt::NoPen);
            p.setBrush(isChecked() ? l.picked : l.over);
            p.drawRoundedRect(r, 6, 6);
        }
        if (hasFocus()) {
            p.setPen(QPen(l.mark, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        }
        QFont small = font();
        small.setPixelSize(l.small());
        const int tagW = tag.isEmpty() ? 0 : QFontMetrics(small).horizontalAdvance(tag) + 10;
        int x = 10 + depth * 20;
        if (warn) {
            p.setPen(Qt::NoPen);
            p.setBrush(l.dotWait);
            p.drawEllipse(QPointF(x + 4, r.center().y()), 4, 4);
            x += 14;
        }
        QFont f = font();
        f.setWeight(head ? QFont::DemiBold : QFont::Normal);
        p.setFont(f);
        p.setPen(off ? l.softer : l.text);
        const int w = width() - x - tagW - 10;
        p.drawText(QRect(x, 0, w, height()), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(f).elidedText(name, Qt::ElideRight, w));
        if (!tag.isEmpty()) {
            p.setFont(small);
            p.setPen(amberTag ? l.waitText : l.softer);
            p.drawText(QRect(width() - tagW - 10, 0, tagW, height()), Qt::AlignRight | Qt::AlignVCenter, tag);
        }
    }
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
};

// what the page's own buttons look like (beside shell::sheet's)
inline QString sheet(const shell::Look &l)
{
    return QStringLiteral(
        "QPushButton[hw=\"pick\"] { background: transparent; color: %1; border: 1px solid %2; border-radius: 6px; padding: 0 12px; min-height: 30px; font-weight: 500; }"
        "QPushButton[hw=\"pick\"]:hover, QPushButton[hw=\"pick\"]:focus { border-color: %3; }"
        "QPushButton[hw=\"pick\"]:checked { background: %4; color: %5; border-color: %3; }"
        "QPushButton[hw=\"pick\"]:disabled { color: %6; border-color: %7; }"
        "QPushButton[hw=\"danger\"] { background: transparent; color: %8; border: 1px solid %9; border-radius: 6px; padding: 0 14px; min-height: 34px; }"
        "QPushButton[hw=\"danger\"]:hover, QPushButton[hw=\"danger\"]:focus { border-color: %8; }"
        "QPushButton[hw=\"danger\"]:disabled { color: %6; border-color: %7; }"
        "QFrame#hwOk { background: %10; border: 1px solid %11; border-radius: 8px; }")
        .arg(l.soft.name(), shell::blend(l.line, l.text, 0.25).name(), l.mark.name(), l.picked.name(), l.text.name(), l.softer.name(), l.line.name(),
             (l.dark ? QColor(0xff, 0xb4, 0xa8) : QColor(0xa3, 0x2a, 0x1c)).name(), (l.dark ? QColor(0x6b, 0x3a, 0x34) : QColor(0xd9, 0xa0, 0x98)).name(),
             l.okBack.name(), shell::blend(l.okBack, l.okText, 0.3).name());
}

} // namespace hwui

#include "hwedit.h"

class HardwarePage : public QWidget
{
public:
    std::function<void()> onChanged;        // something of the printer was changed (the list and the status follow)
    std::function<void()> onRestart;        // "Restart now": the printer switched off and on again (set by the window)
    // (the window says when that restart begins and how it ended: what waited is in the printer now)
    void restarting() { say(tr("Restarting the printer…")); }
    void restarted(bool ok)
    {
        if (!ok) {
            say(QString());
            return;
        }
        waiting = 0;
        waitingParts.clear();
        changedWhileRunning = false;
        say(tr("Restarted: the printer runs with its hardware file as it is now."));
        build();
    }
    std::function<void(const QString &)> onChipDetails;     // a chip's "Details": the printer's Chips view on it (set by the window)
    // the printer runs from its own hardware file (the window hides the Mods pane for it: its add-ons are parts here)
    bool onHardwareFile() const { return adopted(); }

    explicit HardwarePage(QWidget *parent = nullptr) : QWidget(parent)
    {
        const shell::Look l = shell::look();
        setStyleSheet(shell::sheet(l) + hwui::sheet(l));
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(6, 6, 6, 4);
        v->setSpacing(10);
        // the config check's card above, everything else below, in a splitter the user can drag: a long list of
        // findings scrolls in its share (at most about half the page at first; what the user drags it to is kept)
        // and the tree below keeps several rows
        pageSplit = new QSplitter(Qt::Vertical);
        pageSplit->setChildrenCollapsible(false);
        hwSplitterLook(pageSplit);
        checkArea = bareScroll();
        auto *checkBox = new QWidget;
        checkLay = new QVBoxLayout(checkBox);
        checkLay->setContentsMargins(0, 0, 0, 0);
        checkLay->setSpacing(10);
        checkArea->setWidget(checkBox);
        checkArea->hide();
        pageSplit->addWidget(checkArea);
        auto *lower = new QWidget;
        auto *lv = new QVBoxLayout(lower);
        lv->setContentsMargins(0, 0, 0, 0);
        lv->setSpacing(10);
        top = new QVBoxLayout;
        top->setSpacing(10);
        lv->addLayout(top);
        body = new QStackedWidget;
        lv->addWidget(body, 1);
        pageSplit->addWidget(lower);
        pageSplit->setStretchFactor(0, 0);
        pageSplit->setStretchFactor(1, 1);
        connect(pageSplit, &QSplitter::splitterMoved, this, [this] {
            QSettings().setValue(QStringLiteral("hardware/editable/findings-height"), pageSplit->sizes().value(0));
        });
        v->addWidget(pageSplit, 1);
        // the editable view (hwedit.h): the strip, the toolbar, the tree beside the detail, the lower tabs
        editor = new hwk::Editor;
        editor->hooks.run = [this](const QJsonObject &op, std::function<void(const QJsonObject &)> then, const QString &field, const QString &typed) { run(op, then, field, typed); };
        editor->hooks.setRun = [this](const QString &chip, const QString &kind) { setRun(chip, kind); };
        editor->hooks.chipDetail = [this](QVBoxLayout *v, const QString &b, const QString &c) { chipDetail(v, b, c); };
        editor->hooks.explain = [this] { hwui::explainRunModes(this); };
        editor->hooks.unadopt = [this] { unadopt(); };
        editor->hooks.restart = [this] { restartNow(); };
        editor->hooks.changed = [this] {
            if (onChanged)
                onChanged();
        };
        editor->hooks.refetch = [this] { fetch(true); };
        // (a change made in one of the editor's sheets while the printer runs: it waits for a restart)
        editor->hooks.pending = [this](const QString &part) {
            if (!running())
                return;
            changedWhileRunning = true;
            waiting++;
            if (!part.isEmpty())
                waitingParts.insert(part);
        };
        body->addWidget(editor);
        legacy = new LegacyHardware;
        legacy->brief = true;
        body->addWidget(legacy);
        said = new shell::OneLine;      // (what the last command said: one line, the whole of it as its tip)
        said->setFixed(true);
        said->hide();
        v->addWidget(said);
        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { fetch(false); });
        timer->start(4000);
    }

    // The printer's hardware, fetched anew
    void load(const QString &printer)
    {
        if (printer != id) {
            id = printer;
            data = chips = QJsonObject();
            picked.clear();
            openMore.clear();
            changedWhileRunning = false;
            waiting = 0;
            waitingParts.clear();
            editor->reset(printer);
            say(QString());
            legacyFor.clear();
            build();
        }
        fetch(true);
    }

    // For pictures and tests (the manager's play word "hw"): "select KEY" (a row: board:ID, chip:BOARD.ID,
    // part:ID, mech), "click TEXT" (the page's button of that text), "field KEY VALUE" (a value of the chosen part,
    // as typed and left), "more KEY" (a "More" opened or closed), "reload", "unadopt" (the menu's), "adopt" (Move to
    // template…); on a printer on its hardware file also the editor's words (hwedit.h Editor::play: lower, filter,
    // view, fold, open, add, move, replace, swap, lines, rename, remove, disable, removekit, changes, correction,
    // handdiff, fixall, showfile, menu, closemenu, sheet, shot)
    void play(const QString &what, const QString &arg)
    {
        if (adopted() && editor->play(what, arg))
            return;
        if (what == "select") {
            pick(arg);
        } else if (what == "click") {
            for (QAbstractButton *b : findChildren<QAbstractButton *>())
                if (b->isVisible() && b->isEnabled() && QString(b->text()).remove('&') == arg) {
                    b->click();
                    break;
                }
        } else if (what == "field") {
            const QString key = arg.section(' ', 0, 0), value = arg.section(' ', 1);
            if (QWidget *w = findChild<QWidget *>(QStringLiteral("hwField:") + key)) {
                if (auto *s = qobject_cast<QDoubleSpinBox *>(w)) {
                    s->setFocus();
                    s->setValue(value.toDouble());
                    emit s->editingFinished();
                } else if (auto *c = qobject_cast<QComboBox *>(w)) {
                    c->setCurrentIndex(c->findText(value));
                    emit c->activated(c->currentIndex());
                } else if (auto *e = qobject_cast<QLineEdit *>(w)) {
                    e->setText(value);
                    emit e->editingFinished();
                }
            }
        } else if (what == "more") {
            openMore.contains(arg) ? (void)openMore.remove(arg) : (void)openMore.insert(arg);
            build();
        } else if (what == "reload") {
            fetch(true);
        } else if (what == "unadopt") {
            unadopt();
        } else if (what == "adopt") {
            moveToTemplate();
        } else if (what == "shot") {
            if (QScreen *s = QGuiApplication::primaryScreen())
                s->grabWindow(0).save(arg);
        }
    }

protected:
    void showEvent(QShowEvent *e) override
    {
        QWidget::showEvent(e);
        fetch(false);
    }

private:
    // ---- small things

    // the config check's share of the page: all of it when it fits, at most what the user dragged it to (else
    // about half the page), and never so much that the tree has fewer than its rows
    void fitCheck()
    {
        if (checkArea->isHidden())
            return;
        QWidget *inner = checkArea->widget();
        const int w = checkArea->viewport()->width();
        const int want = (inner->hasHeightForWidth() ? inner->heightForWidth(w) : inner->sizeHint().height()) + 2;
        const int total = pageSplit->height();
        if (total <= 0)
            return;
        const int lowMin = pageSplit->widget(1)->minimumSizeHint().height();
        const int dragged = QSettings().value(QStringLiteral("hardware/editable/findings-height"), 0).toInt();
        int h = qMin(want, dragged > 0 ? dragged : total * 45 / 100);
        h = qMax(qMin(h, total - lowMin - pageSplit->handleWidth()), qMin(want, 48));
        if (pageSplit->sizes().value(0) != h)
            pageSplit->setSizes({h, total - h - pageSplit->handleWidth()});
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        QTimer::singleShot(0, this, [this] { fitCheck(); });
    }

private:
    static QScrollArea *bareScroll()
    {
        auto *a = new QScrollArea;
        a->setWidgetResizable(true);
        a->setFrameShape(QFrame::NoFrame);
        a->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        a->viewport()->setAutoFillBackground(false);
        const shell::Look l = shell::look();
        a->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; }"
            "QScrollBar:vertical { background: transparent; width: 8px; margin: 0; border: 0; }"
            "QScrollBar::handle:vertical { background: %1; border-radius: 4px; min-height: 28px; }"
            "QScrollBar::handle:vertical:hover { background: %2; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }")
            .arg(shell::blend(l.card, l.text, 0.22).name(), shell::blend(l.card, l.text, 0.38).name()));
        return a;
    }

    static QLabel *words(const QString &text, const QColor &color, int weight = QFont::Normal, double scale = 1)
    {
        auto *w = new QLabel(text);
        w->setWordWrap(true);
        w->setTextFormat(Qt::PlainText);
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

    static QPushButton *button(const QString &text, const char *kind, const char *prop = "shell")
    {
        auto *b = new QPushButton(text);
        b->setProperty(prop, kind);
        b->setCursor(Qt::PointingHandCursor);
        return b;
    }

    static void clear(QLayout *l)
    {
        while (QLayoutItem *it = l->takeAt(0)) {
            if (it->widget())
                it->widget()->deleteLater();
            if (it->layout())
                clear(it->layout());
            delete it;
        }
    }

    // What a command said, as one line: its first line without the command-line hints (the whole as the tip);
    // a refusal is shown whole, in amber
    void say(const QString &text, bool bad = false)
    {
        QString line = text.section('\n', 0, 0);
        if (!bad) {
            static const QRegularExpression hint(QStringLiteral("\\s*([;(]\\s*[^;(`]*)?`scribbler [^`]*`.*$"));
            line.remove(hint);
            line = line.trimmed();
            if (!line.isEmpty())
                line = line.left(1).toUpper() + line.mid(1);
        } else {
            line = text.simplified();
        }
        said->setColor(bad ? shell::look().waitText : shell::look().soft);
        said->setText(line);
        said->setToolTip(text);
        said->setVisible(!line.isEmpty() && !adopted());
        editor->say(line, bad);
    }

    // ---- what there is

    bool adopted() const { return data["adopted"].toBool(); }
    QJsonObject file() const { return data["hardware_file"].toObject(); }
    bool running() const { return data["running"].toBool(); }

    QJsonObject part(const QString &pid) const
    {
        for (const char *list : {"parts", "disabled"})
            for (const auto &v : file()[QLatin1String(list)].toArray())
                if (v.toObject()["id"].toString() == pid)
                    return v.toObject();
        return {};
    }

    // every part, those in the machine first
    QList<QJsonObject> parts() const
    {
        QList<QJsonObject> out;
        for (const char *list : {"parts", "disabled"})
            for (const auto &v : file()[QLatin1String(list)].toArray())
                out << v.toObject();
        return out;
    }

    // the board or chip that is disabled and took this with it (a part's id, "board", or "board.chip"): its name, or nothing
    QString wentWith(const QString &what, bool isPart) const
    {
        for (const auto &v : file()["off"].toArray()) {
            const QJsonObject o = v.toObject();
            if (isPart) {
                for (const auto &p : o["parts"].toArray())
                    if (p.toString() == what)
                        return o["chip"].isString() ? chipName(o["board"].toString(), o["chip"].toString()) : boardName(o["board"].toString());
            } else if (o["chip"].isNull() && what.startsWith(o["board"].toString() + '.')) {
                return boardName(o["board"].toString());
            }
        }
        return {};
    }
    bool boardOff(const QString &b) const { return file()["boards"].toObject()[b].toObject()["enabled"].isBool() && !file()["boards"].toObject()[b].toObject()["enabled"].toBool(); }
    bool chipOff(const QString &b, const QString &c) const
    {
        for (const auto &v : file()["off"].toArray())
            if (v.toObject()["board"].toString() == b && v.toObject()["chip"].toString() == c)
                return true;
        return false;
    }

    QString boardName(const QString &b) const
    {
        const QJsonObject o = file()["boards"].toObject()[b].toObject();
        return o["name"].isString() ? hwui::bare(o["name"].toString()) : hwui::human(b);
    }
    QString chipName(const QString &, const QString &c) const { return tr("Controller chip %1").arg(c); }

    // A part's plain name: the core's "label" - the file's own where it gives one, else made there from
    // what the part is and does ("X motor", "Hot end heater", "Bed thermistor")
    QString partName(const QJsonObject &p) const
    {
        const QString label = p["label"].toString().trimmed();
        return label.isEmpty() ? hwui::human(p["id"].toString()) : label;
    }

    // the connectors and free pins, as the core lists them
    QJsonObject connector(const QString &where) const
    {
        for (const auto &v : data["choices"].toObject()["connectors"].toArray())
            if (v.toObject()["where"].toString() == where)
                return v.toObject();
        return {};
    }

    // "main.X_MOTOR" -> ("main", "mcu"); "main.mcu.PA8" -> the same; a part on no one chip: ("main", "")
    QPair<QString, QString> placeOf(const QJsonObject &p) const
    {
        QString on = p["on"].toString();
        if (p["on"].isObject() && !p["on"].toObject().isEmpty())
            on = p["on"].toObject().begin().value().toString();
        const QStringList w = on.split('.');
        if (w.size() == 3)
            return {w[0], w[1]};
        return {w.value(0), connector(on)["chip"].toString()};
    }

    // where a part is plugged, in words
    QString whereWords(const QJsonValue &on) const
    {
        if (on.isObject()) {
            QStringList all;
            const QJsonObject o = on.toObject();
            for (auto it = o.begin(); it != o.end(); ++it)
                all << QStringLiteral("%1: %2").arg(it.key(), whereWords(it.value()));
            return all.join(QStringLiteral(" · "));
        }
        const QStringList w = on.toString().split('.');
        if (w.size() == 3)
            return tr("%1 · pin %2 of chip %3").arg(boardName(w[0]), w[2], w[1]);
        if (w.size() == 2)
            return tr("%1 · socket %2").arg(boardName(w[0]), w[1]);
        return on.toString();
    }

    QJsonObject tweakChip(const QString &name) const
    {
        for (const auto &v : chips["chips"].toArray())
            if (v.toObject()["name"].toString() == name)
                return v.toObject();
        return {};
    }

    // each controller chip: (board, chip, family, run mode or "" while disabled)
    struct Chip {
        QString board, name, family, run;
    };
    QList<Chip> chipList() const
    {
        QList<Chip> out;
        if (adopted()) {
            for (const auto &v : data["choices"].toObject()["pins"].toArray()) {
                const QJsonObject c = v.toObject();
                Chip chip{c["board"].toString(), c["chip"].toString(), c["family"].toString(), QString()};
                for (const auto &r : file()["chips"].toArray())
                    if (r.toObject()["board"].toString() == chip.board && r.toObject()["name"].toString() == chip.name)
                        chip.run = r.toObject()["run"].toString();
                out << chip;
            }
        } else {
            for (const auto &v : chips["chips"].toArray())
                out << Chip{QString(), v.toObject()["name"].toString(), v.toObject()["family"].toString(), v.toObject()["kind"].toString()};
        }
        return out;
    }

    QJsonArray findings() const { return file()["config_check"].toObject()["findings"].toArray(); }

    // ---- reading

    void fetch(bool now)
    {
        if (id.isEmpty() || (!now && (busy || !isVisible() || !window()->isVisible())))
            return;
        if (asking) {
            again = again || now;       // (asked for while one is on its way: once more after it)
            return;
        }
        asking = true;
        const QByteArray i = id.toUtf8();
        const QString asked = id;
        const int from = changes;
        async(this, [i] { return QJsonObject{{"hw", take(nvm_hw_file_json(i.constData()))}, {"tweaks", take(nvm_tweaks_json(i.constData()))}}; },
              [this, asked, now, from](const QJsonObject &r) {
            asking = false;
            // (read while the file was being changed, or before a change that is asked to be shown: read again)
            if (asked != id || from != changes || again) {
                again = false;
                return fetch(true);
            }
            const QJsonObject hw = r["hw"].toObject(), tw = r["tweaks"].toObject();
            if (hw == data && tw["chips"] == chips["chips"])
                return;
            // (a look by the clock does not take a value being typed from under the fingers)
            if (!now && editor->editing() && !data.isEmpty() && hw["adopted"] == data["adopted"])
                return;
            data = hw;
            chips = tw;
            if (!running()) {
                changedWhileRunning = false;
                waiting = 0;
                waitingParts.clear();
            }
            build();
        });
    }

    // ---- changing

    // One command on the hardware file; what it says is shown under the page
    // (field, typed: the command sets that one value of the part shown - a refusal is then said under its
    // field, which keeps what was typed, and no box comes up)
    void run(const QJsonObject &op, std::function<void(const QJsonObject &)> then = nullptr, const QString &field = QString(), const QString &typed = QString())
    {
        if (busy)
            return;
        busy = true;
        changes++;
        const QByteArray i = id.toUtf8(), o = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [i, o] { return take(nvm_hw_do_json(i.constData(), o.constData())); }, [this, then, field, typed, op](const QJsonObject &r) {
            busy = false;
            changes++;
            if (!r["ok"].toBool() && !field.isEmpty()) {
                say(r["error"].toString(), true);
                editor->refused(field, typed, r["error"].toString());
            } else if (!r["ok"].toBool()) {
                // a refusal: nothing was changed, and why is said whole
                say(r["error"].toString(), true);
                QMessageBox::warning(this, tr("Hardware"), tr("Nothing was changed.\n\n%1").arg(r["error"].toString()));
            } else {
                QStringList lines;
                for (const auto &l : r["lines"].toArray())
                    if (!l.toString().startsWith("from the printer's next start") && !l.toString().startsWith("config check:"))
                        lines << l.toString().trimmed();
                say(lines.join(QStringLiteral("\n")));
                if (running())
                    changedWhileRunning = true;
                // (what waits for a restart: the changes of the machine made while it runs)
                static const QStringList now{"lint", "ack", "unack", "history", "kits", "kit-preview", "export"};
                if (running() && op["op"].toString() == "undo" && waiting > 0) {
                    waiting--;      // (it took back one that waited)
                } else if (running() && !now.contains(op["op"].toString())) {
                    waiting++;
                    const QString what = op["part"].toString(op["what"].toString());
                    if (!what.isEmpty())
                        waitingParts.insert(what);
                }
            }
            if (then)
                then(r);
            fetch(true);
            if (onChanged)
                onChanged();
        });
    }

    // "All simulated" on a printer where some chips have no simulated model: the ones that have are set in one go
    void setRunSome(const QStringList &chips, const QStringList &stay)
    {
        whenToSwitch(QStringLiteral("all"), QStringLiteral("simulated"), [this, chips, stay](bool now, bool duringPrint) { applyRunSome(chips, stay, now, duringPrint); });
    }

    void applyRunSome(const QStringList &chips, const QStringList &stay, bool now, bool duringPrint)
    {
        const bool was = changedWhileRunning;
        QJsonObject o;
        for (const QString &c : chips)
            o["chip." + c] = QStringLiteral("simulated");
        const QByteArray i = id.toUtf8(), v = QJsonDocument(o).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, chips, stay, now, duringPrint, was](const QJsonObject &r) {
            say(r["ok"].toBool() ? tr("%1: simulated from the printer's next start. %2 stays emulated: it has no simulated model yet.").arg(chips.join(QStringLiteral(", ")), stay.join(QStringLiteral(", ")))
                                 : r["error"].toString(), !r["ok"].toBool());
            if (r["ok"].toBool() && running())
                changedWhileRunning = true;
            fetch(true);
            if (onChanged)
                onChanged();
            if (r["ok"].toBool() && now)
                switchNow(QStringLiteral("all"), duringPrint, was);
        });
    }

    void setRun(const QString &chip, const QString &kind)
    {
        whenToSwitch(chip, kind, [this, chip, kind](bool now, bool duringPrint) { applyRun(chip, kind, now, duringPrint); });
    }

    void applyRun(const QString &chip, const QString &kind, bool now, bool duringPrint)
    {
        const bool was = changedWhileRunning;
        if (adopted())
            return run(QJsonObject{{"op", "run"}, {"chip", chip}, {"kind", kind}}, [this, chip, now, duringPrint, was](const QJsonObject &r) {
                if (r["ok"].toBool() && now)
                    switchNow(chip, duringPrint, was);
            });
        // a printer that follows its printer.cfg: a setting of the printer
        const QByteArray i = id.toUtf8(), v = QJsonDocument(QJsonObject{{chip == "all" ? QStringLiteral("chips") : "chip." + chip, kind}}).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, chip, kind, now, duringPrint, was](const QJsonObject &r) {
            say(r["ok"].toBool() ? (chip == "all" ? tr("All chips: %1 from the printer's next start.").arg(kind) : tr("Chip %1: %2 from the printer's next start.").arg(chip, kind)) : r["error"].toString(), !r["ok"].toBool());
            if (r["ok"].toBool() && running())
                changedWhileRunning = true;
            fetch(true);
            if (onChanged)
                onChanged();
            if (r["ok"].toBool() && now)
                switchNow(chip, duringPrint, was);
        });
    }

    // While the printer runs, a change of how a chip runs is made now - the chip is stopped and started again as the
    // other kind on the running printer, and Klipper loses it as when a real chip is reset - or at the next start.
    // `apply(now, duringPrint)` makes the change; Cancel: nothing is done. (chip: a chip's name, or "all")
    void whenToSwitch(const QString &chip, const QString &kind, std::function<void(bool, bool)> apply)
    {
        if (!running())
            return apply(false, false);
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_chips_json(i.constData(), "{\"op\":\"can-switch\"}")); }, [this, chip, kind, apply](const QJsonObject &r) {
            if (!r["running"].toBool(true))
                return apply(false, false);
            const bool all = chip == "all";
            QStringList why;
            int asked = 0;
            for (const QJsonValue &c : r["chips"].toArray()) {
                if (!all && c["name"].toString() != chip)
                    continue;
                asked++;
                if (!c["why_not"].toString().isEmpty())
                    why << c["why_not"].toString();
            }
            const bool live = asked > why.size();
            const bool printing = r["printing"].toBool();
            QMessageBox box(printing ? QMessageBox::Warning : QMessageBox::Question,
                            all ? tr("Switch all chips to %1?").arg(kind) : tr("Switch chip \"%1\" to %2?").arg(chip, kind), QString(), QMessageBox::Cancel, this);
            box.setText(all ? tr("The printer is running. Switch the chips to %1 now, or at its next start?").arg(kind)
                            : tr("The printer is running. Switch chip \"%1\" to %2 now, or at its next start?").arg(chip, kind));
            QString more = all ? tr("Switch now: the chips restart as %1 while the printer keeps running, with their flash and wiring unchanged. "
                                    "Klipper loses them, just as when real chips are reset, and shows an error until you restart Klipper.").arg(kind)
                               : tr("Switch now: the chip restarts as %1 while the printer keeps running, with its flash and wiring unchanged. "
                                    "Klipper loses the chip, just as when a real one is reset, and shows an error until you restart Klipper.").arg(kind);
            if (printing)
                more = tr("A print is running. Switching now stops it.") + "\n\n" + more;
            more += "\n\n" + tr("At next start: nothing changes until the printer is switched off and on again.");
            if (!why.isEmpty())
                more += "\n\n" + why.join(QStringLiteral("\n")) + " " + (live ? tr("Those change at the next start.") : tr("You can only switch at the next start."));
            box.setInformativeText(more);
            auto *now = box.addButton(tr("Switch now"), printing ? QMessageBox::DestructiveRole : QMessageBox::AcceptRole);
            auto *later = box.addButton(tr("At next start"), QMessageBox::ActionRole);
            now->setEnabled(live);
            box.setDefaultButton(live && !printing ? now : later);
            box.exec();
            if (box.clickedButton() == later)
                return apply(false, false);
            if (box.clickedButton() != now)
                return;
            if (printing) {
                // as the Chips view's actions ask (chips.h sure())
                QMessageBox sure(QMessageBox::Warning, tr("A print is running"), tr("Switch now and stop the print?"), QMessageBox::Cancel, this);
                sure.setInformativeText(all ? tr("A print is running. Klipper will lose the chips and stop the print.") : tr("A print is running. Klipper will lose this chip and stop the print."));
                auto *go = sure.addButton(tr("Continue"), QMessageBox::DestructiveRole);
                sure.setDefaultButton(QMessageBox::Cancel);
                sure.exec();
                if (sure.clickedButton() != go)
                    return;
            }
            apply(true, printing);
        });
    }

    // the chips switched while the printer runs (after the change was made); then Restart Klipper offered
    void switchNow(const QString &chip, bool duringPrint, bool wasChanged)
    {
        say(tr("Switching…"));
        const QByteArray i = id.toUtf8(),
                         o = QJsonDocument(QJsonObject{{"op", "switch"}, {"chip", chip}, {"during_print", duringPrint}}).toJson(QJsonDocument::Compact);
        async(this, [i, o] { return take(nvm_chips_json(i.constData(), o.constData())); }, [this, wasChanged, duringPrint](const QJsonObject &r) {
            if (!r["ok"].toBool(true)) {
                say(r["error"].toString(), true);
                QMessageBox::warning(this, tr("Hardware"), tr("The chip was not switched; the change applies at the next start.\n\n%1").arg(r["error"].toString()));
                return;
            }
            QStringList lines;
            for (const QJsonValue &l : r["lines"].toArray())
                lines << l.toString();
            say(lines.join(QStringLiteral("\n")));
            fetch(true);
            if (!r["switched"].toBool())
                return;
            // (the change is in effect: only what was changed before it waits for the next start)
            changedWhileRunning = wasChanged;
            QMessageBox box(QMessageBox::Information, tr("Chip switched"), lines.value(0).left(1).toUpper() + lines.value(0).mid(1) + ".", QMessageBox::NoButton, this);
            box.setInformativeText(tr("Klipper has lost the chip and will report an error until it is restarted. Restart Klipper now?"));
            auto *go = box.addButton(klipperrestart::label(), QMessageBox::AcceptRole);
            go->setToolTip(klipperrestart::tip());
            box.addButton(tr("Later"), QMessageBox::RejectRole);
            box.setDefaultButton(go);
            box.exec();
            if (box.clickedButton() == go)
                restartKlipper(duringPrint);
        });
    }

    // Restart Klipper (klipperrestart.h); `asked`: the person chose to switch during a print already
    void restartKlipper(bool asked)
    {
        klipperrestart::run(this, id, [this](const QString &line, bool ok) {
            say(line, !ok);
            fetch(true);
        }, asked);
    }

    void pick(const QString &key)
    {
        picked = key;
        editor->select(key);
    }

    // "Restart now": the changes that wait go into the running printer
    void restartNow()
    {
        if (onRestart)
            onRestart();
    }

    // ---- the page

    void build()
    {
        clear(top);
        clear(checkLay);
        checkArea->setVisible(adopted() && data["ok"].toBool());
        if (data.isEmpty()) {
            body->setVisible(false);
            if (!id.isEmpty())
                top->addWidget(words(tr("Reading the printer's hardware…"), shell::look().soft));
            return;
        }
        body->setVisible(true);
        if (!data["ok"].toBool()) {
            body->setVisible(false);
            top->addWidget(words(data["error"].toString(), shell::look().waitText));
            return;
        }
        if (adopted()) {
            body->setCurrentIndex(0);
            checkArea->setVisible(false);
            said->hide();
            editor->show(data, chips, waiting, waitingParts);
        } else {
            body->setCurrentIndex(1);
            buildTopLegacy();
            if (legacyFor != id) {
                legacyFor = id;
                legacy->load(id);
            }
        }
    }

    // a card with what the chips run as: all simulated, all emulated, or chosen for each
    QWidget *chipsCard()
    {
        const shell::Look l = shell::look();
        const QList<Chip> list = chipList();
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("shellCard"));
        auto *v = new QVBoxLayout(card);
        v->setContentsMargins(14, 8, 12, 8);
        v->setSpacing(4);
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        int sim = 0, emu = 0;
        for (const Chip &c : list) {
            sim += c.run == "simulated";
            emu += c.run == "emulated";
        }
        bool canAll = false;
        for (const Chip &c : list)
            canAll = canAll || tweakChip(c.name)["can_simulate"].toBool();
        h->addWidget(words(list.size() == 1 ? tr("Run the controller chip as") : tr("Run the %1 chips as").arg(list.size()), l.text), 1);
        auto *s = button(list.size() == 1 ? tr("Simulated") : tr("All simulated"), "pick", "hw");
        auto *e = button(list.size() == 1 ? tr("Emulated") : tr("All emulated"), "pick", "hw");
        s->setCheckable(true);
        e->setCheckable(true);
        s->setChecked(sim > 0 && sim == sim + emu && emu == 0);
        e->setChecked(emu > 0 && sim == 0);
        s->setToolTip(hwui::simulatedMeans());
        e->setToolTip(hwui::emulatedMeans());
        s->setEnabled(canAll || sim > 0);
        // (chips without a simulated model stay emulated: the others are set, and the line says which stayed)
        QStringList can, cannot;
        QString unproven;
        for (const Chip &c : list) {
            const QJsonObject t = tweakChip(c.name);
            (t.isEmpty() || t["can_simulate"].toBool() ? can : cannot) << c.name;
            if (unproven.isEmpty())
                unproven = t["unproven"].toString();
        }
        if (!cannot.isEmpty() && !can.isEmpty())
            s->setToolTip(tr("Sets %1 to simulated. %2 has no simulated model yet and stays emulated.").arg(can.join(QStringLiteral(", ")), cannot.join(QStringLiteral(", "))));
        else if (!unproven.isEmpty())
            s->setToolTip(unproven);
        connect(s, &QPushButton::clicked, this, [this, can, cannot] {
            if (cannot.isEmpty() || can.isEmpty() || adopted())
                return setRun(QStringLiteral("all"), QStringLiteral("simulated"));
            setRunSome(can, cannot);
        });
        connect(e, &QPushButton::clicked, this, [this] { setRun(QStringLiteral("all"), QStringLiteral("emulated")); });
        h->addWidget(s);
        h->addWidget(e);
        if (list.size() > 1) {
            auto *m = button(tr("Chosen per chip"), "pick", "hw");
            m->setCheckable(true);
            m->setChecked(sim > 0 && emu > 0);
            m->setToolTip(tr("Each chip has its own setting: select the chip in the list"));
            connect(m, &QPushButton::clicked, this, [this, list] {
                if (adopted())
                    pick(QStringLiteral("chip:%1.%2").arg(list[0].board, list[0].name));
                else {
                    openMore.insert(QStringLiteral("chips"));
                    build();
                }
            });
            h->addWidget(m);
        }
        // (with several chips the row is full: the short form here, the whole question on each chip's own page)
        auto *help = button(list.size() > 1 ? tr("What is the difference?") : tr("Emulated or simulated: what is the difference?"), "link");
        help->setAccessibleName(tr("Emulated or simulated: what is the difference?"));
        help->setToolTip(tr("Emulated or simulated: what is the difference?"));
        help->setStyleSheet(QStringLiteral("QPushButton { padding: 0 0 0 6px; }"));
        connect(help, &QPushButton::clicked, this, [this] { hwui::explainRunModes(this); });
        h->addWidget(help);
        v->addLayout(h);
        auto *foot = new QHBoxLayout;
        foot->addStretch(1);
        // a printer without a file of its own: each chip's choice behind "Each chip"
        if (!adopted() && list.size() > 1) {
            const bool opened = openMore.contains(QStringLiteral("chips"));
            auto *each = button(opened ? tr("Less") : tr("Each chip"), "link");
            each->setStyleSheet(QStringLiteral("QPushButton { padding: 0 0 0 6px; }"));
            connect(each, &QPushButton::clicked, this, [this] { play(QStringLiteral("more"), QStringLiteral("chips")); });
            h->addWidget(each);
            if (opened)
                for (const Chip &c : list) {
                    v->addLayout(chipLine(c));
                    flashLine(v, c.name);
                }
        } else if (!adopted() && list.size() == 1) {
            flashLine(v, list[0].name);
        }
        delete foot;
        if (!canAll && sim == 0 && !list.isEmpty()) {
            QString why = tweakChip(list[0].name)["why_not"].toString();
            if (!why.isEmpty())
                s->setToolTip(tr("Not offered on this printer: %1").arg(why));
        }
        return card;
    }

    // one chip's choice as a line (a printer that follows its printer.cfg)
    QHBoxLayout *chipLine(const Chip &c)
    {
        const shell::Look l = shell::look();
        const QJsonObject t = tweakChip(c.name);
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        h->addWidget(words(tr("%1 · %2").arg(c.name, c.family.toUpper()), l.text));
        // (simulated with the dictionary of a chosen file: said beside the choice, running or not)
        QString st = runningAs(t);
        if (!t["dictionary_from"].toString().isEmpty())
            st = st.isEmpty() ? t["said"].toString() : tr("%1 · dictionary from %2").arg(st, t["dictionary_from"].toString());
        auto *state = new shell::OneLine(st);
        state->setColor(l.softer);
        h->addWidget(state, 1);
        h->addLayout(runButtons(c, t));
        return h;
    }

    QString runningAs(const QJsonObject &t) const
    {
        const QString as = t["running_as"].toString();
        if (!running() || as.isEmpty())
            return QString();
        QString st = tr("running %1 now").arg(as);
        if (as == "simulated" && t["late"].toInteger() > 0)
            st += tr(" · %1 late").arg(t["late"].toInteger());
        if (!t["error"].toString().isEmpty())
            st += tr(" · stopped: %1").arg(t["error"].toString());
        return st;
    }

    // Simulated | Emulated for one chip
    QHBoxLayout *runButtons(const Chip &c, const QJsonObject &t)
    {
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        auto *s = button(tr("Simulated"), "pick", "hw");
        auto *e = button(tr("Emulated"), "pick", "hw");
        s->setCheckable(true);
        e->setCheckable(true);
        const QString dictFrom = t["dictionary_from"].toString();
        s->setChecked(c.run == "simulated" && dictFrom.isEmpty());
        e->setChecked(c.run == "emulated");
        s->setAccessibleName(tr("%1: simulated").arg(c.name));
        e->setAccessibleName(tr("%1: emulated").arg(c.name));
        s->setToolTip(hwui::simulatedMeans());
        e->setToolTip(hwui::emulatedMeans());
        // (a chip set to simulated by hand can always be set back)
        s->setEnabled(c.run == "simulated" || t.isEmpty() || t["can_simulate"].toBool());
        if (!s->isEnabled())
            s->setToolTip(tr("Cannot be simulated here: %1").arg(t["why_not"].toString()));
        else if (t["unproven"].isString())
            s->setToolTip(t["unproven"].toString());
        const QString name = c.name;
        connect(s, &QPushButton::clicked, this, [this, name] { setRun(name, QStringLiteral("simulated")); });
        connect(e, &QPushButton::clicked, this, [this, name] { setRun(name, QStringLiteral("emulated")); });
        // simulated, speaking by the dictionary of a firmware file the user chooses (dict=FILE)
        auto *d = button(dictFrom.isEmpty() ? tr("Simulated, from a file…") : tr("Simulated, from %1").arg(dictFrom), "pick", "hw");
        d->setCheckable(true);
        d->setChecked(!dictFrom.isEmpty());
        d->setAccessibleName(tr("%1: simulated with the dictionary of a firmware file").arg(c.name));
        d->setToolTip(tr("Simulated, using the Klipper dictionary of a firmware file you choose (.bin, .hex, .uf2: a program for the same chip) "
                         "instead of its own program's. The file is checked right away and a copy saved in the printer's folder; the printer's disk and the chip's flash are not changed."));
        d->setEnabled(t.isEmpty() || t["can_choose_dictionary"].toBool());
        connect(d, &QPushButton::clicked, this, [this, name, d, dictFrom] {
            d->setChecked(!dictFrom.isEmpty());
            const QString file = QFileDialog::getOpenFileName(this, tr("Choose a firmware file whose dictionary chip %1 will use").arg(name), QString(),
                                                              tr("Chip programs (*.bin *.hex *.uf2);;All files (*)"));
            if (!file.isEmpty())
                setRunDict(name, file);
        });
        h->addWidget(s);
        h->addWidget(d);
        h->addWidget(e);
        return h;
    }

    void setRunDict(const QString &chip, const QString &file)
    {
        whenToSwitch(chip, QStringLiteral("simulated"), [this, chip, file](bool now, bool duringPrint) { applyRunDict(chip, file, now, duringPrint); });
    }

    void applyRunDict(const QString &chip, const QString &file, bool now, bool duringPrint)
    {
        const bool was = changedWhileRunning;
        if (adopted())
            return run(QJsonObject{{"op", "run"}, {"chip", chip}, {"kind", QStringLiteral("simulated")}, {"dict", file}}, [this, chip, now, duringPrint, was](const QJsonObject &r) {
                if (r["ok"].toBool() && now)
                    switchNow(chip, duringPrint, was);
            });
        // a printer that follows its printer.cfg: a setting of the printer
        const QByteArray i = id.toUtf8(), v = QJsonDocument(QJsonObject{{"chip." + chip, QJsonObject{{"run", QStringLiteral("simulated")}, {"dict", file}}}}).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, chip, file, now, duringPrint, was](const QJsonObject &r) {
            say(r["ok"].toBool() ? tr("Chip %1: simulated with the dictionary from %2 from the printer's next start.").arg(chip, QFileInfo(file).fileName()) : r["error"].toString(), !r["ok"].toBool());
            if (r["ok"].toBool() && running())
                changedWhileRunning = true;
            fetch(true);
            if (onChanged)
                onChanged();
            if (r["ok"].toBool() && now)
                switchNow(chip, duringPrint, was);
        });
    }

    // "Changes take effect at the next start", amber once something was changed while it runs
    QLabel *whenLine()
    {
        const shell::Look l = shell::look();
        return words(changedWhileRunning ? tr("Changed while running: switch the printer off and on again for the change to take effect.")
                     : running() ? tr("The printer is running: changes take effect after it is switched off and on again. A chip's Emulated or Simulated can also be switched right away.")
                                 : tr("Changes take effect at the printer's next start."),
                     changedWhileRunning ? l.waitText : l.softer);
    }

    // ---- a printer that follows its printer.cfg

    void buildTopLegacy()
    {
        const shell::Look l = shell::look();
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("shellCard"));
        auto *v = new QVBoxLayout(card);
        v->setContentsMargins(14, 10, 12, 10);
        v->setSpacing(6);
        auto *h = new QHBoxLayout;
        h->setSpacing(10);
        const QString t = data["template"].toString();
        const bool opened = openMore.contains(QStringLiteral("adopt"));
        if (t.isEmpty()) {
            h->addWidget(words(tr("This printer's hardware follows its printer.cfg (Legacy) and is read-only: there is no template for this model yet, so it cannot be made editable here."), l.text), 1);
        } else {
            h->addWidget(words(data["taken_back"].toBool() ? tr("This printer's hardware follows its printer.cfg (Legacy) and is read-only. It was switched back to printer.cfg, so starting it does not move it to the template.")
                                                           : tr("This printer's hardware follows its printer.cfg (Legacy) and is read-only. Starting it moves it to its template if that gives exactly the same hardware."),
                               l.text), 1);
            auto *more = button(opened ? tr("Less") : tr("More"), "link");
            more->setAccessibleName(tr("More about moving to the template"));
            connect(more, &QPushButton::clicked, this, [this] { play(QStringLiteral("more"), QStringLiteral("adopt")); });
            h->addWidget(more);
            auto *adopt = button(tr("Move to template…"), "main");
            adopt->setToolTip(tr("Compares this printer's hardware with the template %1 and shows what would differ before anything is changed").arg(t));
            connect(adopt, &QPushButton::clicked, this, [this] { moveToTemplate(); });
            h->addWidget(adopt);
        }
        v->addLayout(h);
        if (opened && !t.isEmpty())
            v->addWidget(words(tr("Moving gives the printer its own hardware file, made from the template %1. Starting the printer does this automatically only if the template gives exactly the same machine as its printer.cfg; "
                                  "\"Move to template\" first shows what would differ, and moves it anyway if you choose. "
                                  "From then on its parts can be changed, added, moved or disabled here, and printer.cfg is only checked against the file, never written. "
                                  "It can be undone while the printer is off: \"Follow printer.cfg again\" in the page's menu.%2")
                                   .arg(t, data["kept"].toBool() ? tr(" An earlier hardware file is kept next to the printer and is used again if it still fits.") : QString()),
                               l.soft));
        top->addWidget(card);
        if (!chipList().isEmpty()) {
            top->addWidget(chipsCard());
            top->addWidget(whenLine());
        }
    }

    // "Move to template…": what would differ first (a dry run: nothing written), then Move - or Move anyway, where
    // the template differs from what printer.cfg gives
    void moveToTemplate()
    {
        say(tr("Comparing this printer's hardware with its template…"));
        run(QJsonObject{{"op", "adopt"}, {"dry_run", true}}, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                return;
            say(QString());
            const bool same = r["identical"].toBool();
            const QJsonArray differ = r["differences"].toArray();
            const shell::Look l = shell::look();
            QDialog d(this);
            d.setWindowTitle(tr("Move to template"));
            d.resize(680, same ? 220 : 420);
            auto *v = new QVBoxLayout(&d);
            v->setSpacing(10);
            v->addWidget(words(same ? tr("The template %1 gives exactly the same hardware as this printer's printer.cfg.").arg(r["template"].toString())
                                    : differ.size() == 1 ? tr("The template %1 differs from this printer's printer.cfg in 1 place:").arg(r["template"].toString())
                                                         : tr("The template %1 differs from this printer's printer.cfg in %2 places:").arg(r["template"].toString()).arg(differ.size()),
                               l.text, QFont::Medium));
            if (!same) {
                auto *list = new QTreeWidget;
                list->setObjectName(QStringLiteral("hwMoveDifferences"));
                list->setHeaderLabels({tr("What"), tr("Now (printer.cfg)"), tr("On the template")});
                list->setRootIsDecorated(false);
                list->setAlternatingRowColors(true);
                // "height: 243.0 now, 246.0 on the template" / "assumption: \"...\" now only"
                static const QRegularExpression both(QStringLiteral("^(.*?): (.*) now, (.*) on the template$")), only(QStringLiteral("^(.*?): (.*) (now|on the template) only$"));
                for (const auto &x : differ) {
                    const QString t = x.toString();
                    QStringList cells{t, QString(), QString()};
                    if (const auto m = both.match(t); m.hasMatch())
                        cells = {m.captured(1), m.captured(2), m.captured(3)};
                    else if (const auto m = only.match(t); m.hasMatch())
                        cells = m.captured(3) == "now" ? QStringList{m.captured(1), m.captured(2), tr("none")} : QStringList{m.captured(1), tr("none"), m.captured(2)};
                    auto *it = new QTreeWidgetItem(cells);
                    for (int c = 0; c < 3; c++)
                        it->setToolTip(c, cells[c]);
                    list->addTopLevelItem(it);
                }
                list->resizeColumnToContents(0);
                list->resizeColumnToContents(1);
                v->addWidget(list, 1);
            }
            v->addWidget(words(same ? tr("If moved, it runs from its own hardware file from its next start, with the same machine as now; you can then change its parts here. "
                                         "Starting the printer would also do this automatically.")
                                    : tr("If moved, it runs as the template defines from its next start, with these differences; the config check then shows where printer.cfg disagrees. "
                                         "If not moved, nothing changes."),
                               l.soft));
            v->addWidget(words(tr("Either way, printer.cfg is never written. To undo, use \"Follow printer.cfg again\" in this page's menu while the printer is off - everything is then exactly as before."), l.softer));
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
            auto *go = buttons->addButton(same ? tr("Move") : tr("Move anyway"), QDialogButtonBox::AcceptRole);
            buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
            go->setAutoDefault(false);
            connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
            v->addWidget(buttons);
            if (d.exec() != QDialog::Accepted)
                return;
            say(tr("Moving to the template…"));
            run(QJsonObject{{"op", "adopt"}, {"anyway", !same}}, [this](const QJsonObject &r) {
                if (!r["ok"].toBool())
                    return;
                if (r["switched"].toBool()) {
                    say(tr("Moved to the template: this printer runs from its own hardware file from its next start. Nothing was written to its printer.cfg."));
                    picked.clear();
                } else {
                    // (the printer changed between the look and the move: what differs now)
                    QStringList lines;
                    for (const auto &x : r["lines"].toArray())
                        lines << x.toString();
                    say(tr("Not moved: the printer's hardware changed after the comparison. Nothing was changed."), true);
                    QMessageBox box(QMessageBox::Information, tr("Hardware"), tr("Not moved: compare again."), QMessageBox::Close, this);
                    box.setDetailedText(lines.join('\n'));
                    box.exec();
                }
            });
        });
    }

    // ---- the detail

    QLabel *smallWords(const QString &text, const QColor &c) { return words(text, c, QFont::Medium, 0.87); }

    void title(QVBoxLayout *v, const QString &name, const QString &what)
    {
        const shell::Look l = shell::look();
        auto *t = new QVBoxLayout;
        t->setSpacing(4);
        t->addWidget(words(name, l.text, QFont::DemiBold, 1.4));
        if (!what.isEmpty())
            t->addWidget(words(what, l.soft));
        v->addLayout(t);
    }

    // the honest line about a thing that is disabled
    static QString disabledMeans() { return tr("Disabled: it stays in the hardware file with all its settings, but is left out of the simulated machine. The printer's firmware is not told and may not notice."); }

    void noteBox(QVBoxLayout *v, const QString &text)
    {
        auto *note = new QFrame;
        note->setObjectName(QStringLiteral("shellNote"));
        auto *nl = new QVBoxLayout(note);
        nl->setContentsMargins(12, 8, 12, 8);
        nl->addWidget(words(text, shell::look().noteText));
        v->addWidget(note);
    }

    // "its chip mcu and 15 parts: X motor, Y motor ..."
    static QString goes(const QStringList &chipsOn, const QStringList &partsOn)
    {
        QStringList out;
        if (!chipsOn.isEmpty())
            out << (chipsOn.size() == 1 ? tr("the chip %1").arg(chipsOn[0]) : tr("the chips %1").arg(chipsOn.join(QStringLiteral(", "))));
        if (!partsOn.isEmpty())
            out << (partsOn.size() == 1 ? tr("1 part: %1").arg(partsOn[0]) : tr("%1 parts: %2").arg(partsOn.size()).arg(partsOn.join(QStringLiteral(", "))));
        return out.isEmpty() ? tr("nothing") : out.join(tr(" and "));
    }

    // asks before a board or chip is disabled, with what goes with it
    void disableWith(const QString &what, const QString &name, const QStringList &chipsOn, const QStringList &partsOn, const QString &firmware)
    {
        QMessageBox box(QMessageBox::Question, tr("Disable, but keep it here"),
                        tr("Disable %1?").arg(name), QMessageBox::Cancel, this);
        box.setInformativeText(tr("It stays in the hardware file with everything on it, and is left out of the simulated machine from the printer's next start, along with %1.\n\n"
                                  "The printer's firmware is not told: %2\n\nEnable again or Undo restores everything exactly.").arg(goes(chipsOn, partsOn), firmware));
        QPushButton *yes = box.addButton(tr("Disable"), QMessageBox::AcceptRole);
        box.exec();
        if (box.clickedButton() == yes)
            run(QJsonObject{{"op", "disable"}, {"what", what}});
    }

    void chipDetail(QVBoxLayout *v, const QString &b, const QString &c)
    {
        const shell::Look l = shell::look();
        Chip chip{b, c, QString(), QString()};
        for (const Chip &x : chipList())
            if (x.board == b && x.name == c)
                chip = x;
        const QJsonObject t = tweakChip(c);
        const bool off = chip.run.isEmpty();
        const QString under = wentWith(b + '.' + c, false);
        title(v, chipName(b, c), tr("%1 on %2. It runs the firmware that drives the parts on its pins; Klipper talks to it as [%3].")
                                     .arg(chip.family.toUpper(), boardName(b), t["klipper"].toString(c == "mcu" ? c : QStringLiteral("mcu ") + c)));
        QStringList partsOn;
        for (const QJsonObject &p : parts())
            if (placeOf(p) == qMakePair(b, c))
                partsOn << partName(p);
        if (off) {
            noteBox(v, under.isEmpty() ? disabledMeans() + QStringLiteral(" ") + tr("Also left out with it: %1.").arg(goes({}, partsOn))
                                       : tr("Left out of the machine because %1 is disabled.").arg(under));
        } else {
            auto *how = new QVBoxLayout;
            how->setSpacing(6);
            how->addWidget(smallWords(tr("How it runs"), l.softer));
            auto *h = runButtons(chip, t);
            h->addStretch(1);
            how->addLayout(h);
            how->addWidget(words(chip.run == "simulated" ? hwui::simulatedMeans() : hwui::emulatedMeans(), l.soft));
            if (chip.run == "simulated" && !t["dictionary_from"].toString().isEmpty())
                how->addWidget(words(tr("Simulated with the dictionary from %1 (a copy is kept in the printer's folder); the printer's disk and the chip's flash "
                                        "are not changed. Choosing Simulated or Emulated removes it.").arg(t["dictionary_from"].toString()), l.text));
            const QString now = runningAs(t);
            if (!now.isEmpty() && t["running_as"].toString() != chip.run)
                how->addWidget(words(tr("It is %1; %2 from the next start.").arg(now, chip.run), l.waitText));
            auto *help = button(tr("Emulated or simulated: what is the difference?"), "link");
            connect(help, &QPushButton::clicked, this, [this] { hwui::explainRunModes(this); });
            how->addWidget(help, 0, Qt::AlignLeft);
            v->addLayout(how);
        }
        QString serial;
        for (const auto &r : file()["chips"].toArray())
            if (r.toObject()["board"].toString() == b && r.toObject()["name"].toString() == c)
                serial = r.toObject()["serial"].toString();
        foot(v, tr("Firmware"), t["firmware"].toString(tr("as shipped with this printer")), serial.isEmpty() ? QString() : tr("Line to the printer's computer"), serial);
        flashLine(v, c);
        if (!under.isEmpty())
            return;
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(8);
        if (off) {
            auto *e = button(tr("Enable again"), "main");
            connect(e, &QPushButton::clicked, this, [this, b, c] { run(QJsonObject{{"op", "enable"}, {"what", b + '.' + c}}); });
            buttons->addWidget(e);
        } else {
            auto *d = button(tr("Disable, but keep it here"), "plain");
            connect(d, &QPushButton::clicked, this, [this, b, c, partsOn] {
                disableWith(b + '.' + c, chipName(b, c), {}, partsOn, tr("Klipper will look for the chip on its serial line, find nothing and report an error."));
            });
            buttons->addWidget(d);
        }
        buttons->addStretch(1);
        v->addLayout(buttons);
    }

    // the quiet footnote: two pairs of a word and a value in the fixed font
    void foot(QVBoxLayout *v, const QString &k1, const QString &v1, const QString &k2, const QString &v2)
    {
        const shell::Look l = shell::look();
        auto *rule = new QFrame;
        rule->setFixedHeight(1);
        rule->setStyleSheet(QStringLiteral("background: %1;").arg(l.line.name()));
        v->addWidget(rule);
        QString html;
        auto pair = [&](const QString &k, const QString &val) {
            if (val.isEmpty())
                return;
            if (!html.isEmpty())
                html += QStringLiteral(" &nbsp;·&nbsp; ");
            html += QStringLiteral("%1 <span style=\"font-family: monospace; color: %3;\">%2</span>").arg(k.toHtmlEscaped(), val.toHtmlEscaped(), l.text.name());
        };
        pair(k1, v1);
        pair(k2, v2);
        auto *w = new QLabel(html);
        w->setTextFormat(Qt::RichText);
        w->setWordWrap(true);
        w->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPalette p = w->palette();
        p.setColor(QPalette::WindowText, l.softer);
        w->setPalette(p);
        v->addWidget(w);
    }

    // the programs flashed into the chip by software on the printer (flashhist.rs, `scribbler chips ID history`): one line, a small dialog
    void flashLine(QVBoxLayout *v, const QString &c)
    {
        const QByteArray i = id.toUtf8();
        const QJsonObject r = take(nvm_chip_flash_json(i.constData(), "{\"op\":\"history\"}"));
        for (const auto &x : r["chips"].toArray()) {
            const QJsonObject h = x.toObject();
            if (h["chip"].toString() != c)
                continue;
            auto *row = new QHBoxLayout;
            const QString when = QLocale().toString(QDateTime::fromSecsSinceEpoch(qint64(h["time"].toDouble())), QLocale::ShortFormat);
            row->addWidget(words(tr("Program: %1, %2 %3 (%4 versions)").arg(h["program"].toString(), h["how"].toString(), when).arg(h["versions"].toInt()), shell::look().soft), 1);
            auto *more = button(tr("History"), "link");
            connect(more, &QPushButton::clicked, this, [this, c, list = h["entries"].toArray(), running = r["running"].toBool()] { flashHistory(c, list, running); });
            row->addWidget(more);
            v->addLayout(row);
        }
        // the chip itself, in the printer's window: its program and where it came from, its state, reset and power (chips.h)
        if (onChipDetails) {
            auto *details = button(tr("Details"), "link");
            details->setToolTip(tr("Open this chip in the printer's Chips view: the program it runs and where it came from, its state, Reset, Power cycle, another program"));
            connect(details, &QPushButton::clicked, this, [this, c] { onChipDetails(c); });
            v->addWidget(details, 0, Qt::AlignLeft);
        }
    }

    void flashHistory(const QString &c, const QJsonArray &entries, bool running)
    {
        QDialog d(this);
        d.setWindowTitle(tr("Programs of chip %1").arg(c));
        d.resize(720, 340);
        auto *l = new QVBoxLayout(&d);
        l->addWidget(words(tr("Each distinct program flashed into the chip by software on the printer, newest first; the last one is the factory program. "
                              "The chip runs the newest one. Stored in the printer's folder: chip-flash/history/%1.").arg(c), shell::look().soft));
        auto *list = new QTreeWidget;
        list->setHeaderLabels({tr("When"), tr("Program"), tr("How"), tr("Size"), tr("SHA-256")});
        list->setRootIsDecorated(false);
        for (const auto &x : entries) {
            const QJsonObject e = x.toObject();
            auto *it = new QTreeWidgetItem({QLocale().toString(QDateTime::fromSecsSinceEpoch(qint64(e["time"].toDouble())), QLocale::ShortFormat),
                                            e["current"].toBool() ? tr("%1   (running now)").arg(e["label"].toString()) : e["label"].toString(),
                                            e["how"].toString(), QLocale().formattedDataSize(e["size"].toInteger()), e["sha256"].toString().left(12)});
            it->setData(0, Qt::UserRole, e["stamp"].toString());
            it->setData(0, Qt::UserRole + 1, e["current"].toBool() || e["gone"].toBool());
            it->setToolTip(1, e["reports"].toString());
            list->addTopLevelItem(it);
        }
        for (int i = 0; i < 4; i++)
            list->resizeColumnToContents(i);
        l->addWidget(list, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        auto *use = buttons->addButton(tr("Use this one"), QDialogButtonBox::ActionRole);
        use->setEnabled(false);
        use->setToolTip(running ? tr("Switch the printer off first: the chip runs it from the next start") : tr("The chip runs it from the next start"));
        connect(list, &QTreeWidget::currentItemChanged, &d, [use, running](QTreeWidgetItem *it) { use->setEnabled(!running && it && !it->data(0, Qt::UserRole + 1).toBool()); });
        connect(use, &QPushButton::clicked, &d, [this, &d, list, c] {
            const QByteArray i = id.toUtf8(), o = QJsonDocument(QJsonObject{{"op", "use"}, {"chip", c}, {"which", list->currentItem()->data(0, Qt::UserRole).toString()}}).toJson(QJsonDocument::Compact);
            d.accept();
            async(this, [i, o] { return take(nvm_chip_flash_json(i.constData(), o.constData())); }, [this](const QJsonObject &r) {
                say(r["ok"].toBool() ? r["lines"].toArray().first().toString() : r["error"].toString(), !r["ok"].toBool());
                fetch(true);
            });
        });
        connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        l->addWidget(buttons);
        d.exec();
    }

    void unadopt()
    {
        if (QMessageBox::question(this, tr("Follow printer.cfg again"),
                                  tr("Switch this printer back to following its printer.cfg, as before it moved to its template?\n\n"
                                     "The hardware file, with every change made here, is kept next to the printer and is used again by \"Move to template\" if it still fits; starting the printer no longer moves it automatically. "
                                     "The chips' emulated/simulated settings are unchanged.")) != QMessageBox::Yes)
            return;
        run(QJsonObject{{"op", "unadopt"}}, [this](const QJsonObject &r) {
            if (r["ok"].toBool()) {
                say(tr("The printer follows its printer.cfg again; its hardware file is kept next to it."));
                legacyFor.clear();
            }
        });
    }

    QString id, picked, legacyFor;
    int waiting = 0;                // the changes made while it runs, which wait for a restart (and the parts they are of)
    QSet<QString> waitingParts;
    QJsonObject data, chips;        // nvm_hw_file_json's and nvm_tweaks_json's answers
    QSet<QString> openMore;
    bool asking = false, again = false, busy = false, changedWhileRunning = false;
    int changes = 0;                // counts up when a command starts and when it ends: what was read across one is read again
    QVBoxLayout *top, *checkLay;
    QSplitter *pageSplit;
    QScrollArea *checkArea;
    QStackedWidget *body;
    hwk::Editor *editor;
    LegacyHardware *legacy;
    shell::OneLine *said;
    QTimer *timer;
};
