// The manager's Settings page: everything that is set for one printer, in one place. Groups:
// "Faster, less faithful" (the tweaks of our own code and Klipper's: fast heating ...),
// "Changes to the printer's own disk" (the few things written there, each named), "Network", "Startup and storage" (a
// boot image of one's own in place of the printer's system, where the board can start one; the disk image file),
// "This printer" (its name, how its screen is mounted, the version its serial touch screen is told, how far it may slow
// down, its sounds). Each setting is one line and
// a switch; the long explanation is behind "More". At the top: how many things differ from the
// real printer. A change is kept at once (there is no Save) and takes effect at the printer's
// next start, unless its line says otherwise.
// The tweaks come from the core's catalogue (nvm_tweaks_json: host/core tweaks.json), so a new
// one appears here without a change to this file; the rest from the printer's status.
// The controller chips' run mode (emulated or simulated) is not set here: its row opens the Hardware page.
#pragma once
#include "widgets.h"
#include "shell.h"
#include "sound.h"
#include "hwsettings.h"

// A switch, as on a phone: on at the right. Amber when what it switches on makes the printer
// less like the real one.
class Switch : public QAbstractButton
{
public:
    explicit Switch(QWidget *parent = nullptr) : QAbstractButton(parent)
    {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    void setWarn(bool on)
    {
        if (warn != on) {
            warn = on;
            update();
        }
    }
    QSize sizeHint() const override { return {46, 26}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled())
            p.setOpacity(0.55);
        const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
        const QColor off = l.dark ? QColor(0x43, 0x4b, 0x59) : QColor(0xb4, 0xba, 0xc4);
        p.setPen(Qt::NoPen);
        p.setBrush(!isChecked() ? off : warn ? QColor(0xc9, 0x8a, 0x2b) : l.accent);
        p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
        const double d = r.height() - 6;
        p.setBrush(Qt::white);
        p.drawEllipse(QRectF(isChecked() ? r.right() - 3 - d : r.left() + 3, r.top() + 3, d, d));
        if (hasFocus()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(l.mark, 1.5));
            p.drawRoundedRect(r.adjusted(-0.25, -0.25, 0.25, 0.25), r.height() / 2, r.height() / 2);
        }
    }

private:
    bool warn = false;
};

// How the printer's screen is mounted (the setting "rotate"; the status's "screen_mount": the turn
// as built, the panel's own size, names of known other mounts, while it runs the turn now). The
// window shows the picture turned so far clockwise, and the touch follows; the firmware is not
// told. A mount other than as built is a real thing (the Nebula Pad in a landscape holder, for
// SimpleAF's GrumpyScreen), so it is shown, not counted among what differs from the real printer.
// Used by the Settings page and the printer window's View > Screen mounted.
namespace mount {
struct Choice {
    int turn;
    QString label;
    bool asBuilt;
};
inline bool has(const QJsonObject &s) { return s["screen_mount"].isObject(); }
inline int asBuilt(const QJsonObject &s) { return s["screen_mount"].toObject()["as_built"].toInt(); }
// as set, or as built where it is not
inline int chosen(const QJsonObject &s)
{
    const QJsonValue r = s["settings"].toObject()["rotate"];
    return r.isDouble() ? r.toInt() : asBuilt(s);
}
// the turn the running emulator shows now (-1: not running, or not known)
inline int now(const QJsonObject &s)
{
    const QJsonValue n = s["screen_mount"].toObject()["now"];
    return s["running"].toBool() && n.isDouble() ? n.toInt() : -1;
}
inline QString shape(const QJsonObject &s, int turn)
{
    const QJsonArray p = s["screen_mount"].toObject()["panel"].toArray();
    const bool wide = (p.at(0).toInt() > p.at(1).toInt()) != ((turn / 90) % 2 == 1);
    return wide ? QObject::tr("landscape") : QObject::tr("portrait");
}
inline QString name(const QJsonObject &s, int turn) { return s["screen_mount"].toObject()["names"].toObject()[QString::number(turn)].toString(); }
inline QString label(const QJsonObject &s, int turn)
{
    if (turn == asBuilt(s))
        return QObject::tr("As built (%1, %2°)").arg(shape(s, turn)).arg(turn);
    if (!name(s, turn).isEmpty())
        return QObject::tr("%1 (%2, %3°)").arg(name(s, turn), shape(s, turn)).arg(turn);
    return QObject::tr("%1° (%2)").arg(turn).arg(shape(s, turn));
}
// as built first, then the other turns
inline QList<Choice> choices(const QJsonObject &s)
{
    QList<Choice> c{{asBuilt(s), label(s, asBuilt(s)), true}};
    for (int t : {0, 90, 180, 270})
        if (t != asBuilt(s))
            c.append({t, label(s, t), false});
    return c;
}
// the setting for a turn: none for as built
inline QJsonObject setting(const QJsonObject &s, int turn) { return QJsonObject{{"rotate", turn == asBuilt(s) ? QJsonValue() : QJsonValue(turn)}}; }
}

class SettingsPage : public QScrollArea
{
public:
    std::function<void()> onChanged;        // something of the printer was changed (its name: the list follows)
    std::function<void()> onChips;          // where the chips' run mode is set
    std::function<void(const QString &, const QString &)> onHardware;    // the Hardware page, and its play word there (the CFS rows' "Show them")

    SettingsPage()
    {
        const shell::Look l = shell::look();
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *page = new QWidget;
        page->setStyleSheet(shell::sheet(l));
        auto *outer = new QHBoxLayout(page);
        outer->setContentsMargins(28, 18, 28, 22);
        auto *column = new QWidget;
        column->setMaximumWidth(880);
        outer->addWidget(column, 1);
        outer->addStretch(0);
        auto *v = new QVBoxLayout(column);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(18);
        // how far from the real printer
        auto *top = new QHBoxLayout;
        summary = new QLabel;
        summary->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        top->addWidget(summary);
        top->addStretch(1);
        v->addLayout(top);
        // Klipper waits for a restart (a change that was staged)
        restartNote = new QFrame;
        restartNote->setObjectName(QStringLiteral("shellNote"));
        auto *rl = new QHBoxLayout(restartNote);
        rl->setContentsMargins(16, 10, 16, 10);
        restartText = words(QString(), l.noteText);
        rl->addWidget(restartText, 1);
        restartButton = new QPushButton(tr("Apply changes (restarts Klipper)"));
        restartButton->setProperty("shell", "notelink");
        restartButton->setCursor(Qt::PointingHandCursor);
        connect(restartButton, &QPushButton::clicked, this, [this] { restartNow(); });
        rl->addWidget(restartButton);
        restartNote->hide();
        v->addWidget(restartNote);
        groups = new QVBoxLayout;
        groups->setSpacing(22);
        v->addLayout(groups);
        said = words(QString(), l.soft);
        said->hide();
        v->addWidget(said);
        foot = words(QString(), l.softer);
        v->addWidget(foot);
        v->addStretch(1);
        setWidget(page);
        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { fetch(); });
        timer->start(3000);
    }

    // the printer the page is of
    void setPrinter(const QString &printer)
    {
        if (printer == id)
            return;
        id = printer;
        tweaks = status = QJsonObject();
        shown.clear();
        open.clear();
        advanced = false;
        said->hide();
        rebuild();
        fetch();
    }
    void refresh() { fetch(); }

    // For pictures and tests: "more ID" (a setting's long text opened or closed), "advanced",
    // "set ID VALUE" (a tweak's value as JSON or a word)
    void play(const QString &what, const QString &arg)
    {
        if (what == "more") {
            open.contains(arg) ? (void)open.remove(arg) : (void)open.insert(arg);
            refreshItems();
        } else if (what == "advanced") {
            advanced = !advanced;
            shown.clear();
            rebuild();
        } else if (what == "set") {
            setTweak(arg.section(' ', 0, 0), arg.section(' ', 1).toUtf8());
        } else if (what == "show" && items.contains(arg)) {        // "show KEY": scrolled to that setting's row
            ensureWidgetVisible(items[arg].box, 0, 40);
        } else if (what == "mount" && items.contains("screen")) {      // "mount TURN": chosen in "Screen mounted", as by hand
            QComboBox *c = items["screen"].choice;
            c->setCurrentIndex(qMax(0, c->findData(arg.toInt())));
            emit c->activated(c->currentIndex());
        } else if (what == "bootimage") {      // "bootimage FILE|off": as chosen in "Boot image", without the file picker
            setSettings(QJsonObject{{"boot_image", arg.isEmpty() ? QStringLiteral("off") : arg}}, tr("Boot image"));
        } else if (what == "disk") {       // "disk FILE": chosen with Change…, without the file picker
            setSettings(QJsonObject{{"disk", arg}}, tr("Disk image"));
        } else if (what == "copydisk") {   // "copydisk": Copy into folder… pressed (its question follows)
            QTimer::singleShot(0, this, [this] { copyDisk(); });
        } else if (what == "mountlist" && items.contains("screen")) {  // "mountlist FILE.png": its list, open, as a picture
            QComboBox *c = items["screen"].choice;
            c->showPopup();
            QApplication::processEvents();
            c->view()->window()->grab().save(arg);
            c->hidePopup();
        }
    }

protected:
    void showEvent(QShowEvent *e) override
    {
        QScrollArea::showEvent(e);
        fetch();
    }

private:
    struct Item {
        QString key;
        QWidget *box = nullptr;
        QLabel *name = nullptr, *line = nullptr, *tag = nullptr, *detail = nullptr;
        QPushButton *more = nullptr;
        Switch *onOff = nullptr;
        QSpinBox *spin = nullptr;
        QDoubleSpinBox *real = nullptr;
        QComboBox *choice = nullptr;
        QLineEdit *edit = nullptr;
        QPushButton *button = nullptr;
        QLabel *link = nullptr;         // what it changes on the Hardware page, with "Show them"
        QCheckBox *check = nullptr;     // (the disk image: keep it unchanged)
        QPushButton *button2 = nullptr; // (the disk image: Copy into folder…)
        resonance::Choice *profile = nullptr;      // (kind "profile": a file, or the model's)
    };

    QLabel *words(const QString &text, const QColor &color, int weight = QFont::Normal, double scale = 1)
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

    void fetch()
    {
        if (asking || id.isEmpty() || !isVisible() || !window()->isVisible())
            return;
        asking = true;
        const QByteArray i = id.toUtf8();
        const QString asked = id;
        async(this, [i] {
            // (and the hardware file: the CFS rows and the networks its parts allow, hwsettings.h)
            const QJsonObject hw = take(nvm_hw_file_json(i.constData()));
            return QJsonObject{{"tweaks", take(nvm_tweaks_json(i.constData()))}, {"status", take(nvm_status_json(i.constData()))}, {"hw", hw},
                               {"kits", hw["adopted"].toBool() ? take(nvm_hw_do_json(i.constData(), "{\"op\":\"kits\"}")) : QJsonObject()}};
        },
              [this, asked](const QJsonObject &r) {
            asking = false;
            if (asked != id)
                return fetch();
            if (r["tweaks"].toObject()["ok"].toBool())
                tweaks = r["tweaks"].toObject();
            if (r["status"].toObject()["ok"].toBool())
                status = r["status"].toObject();
            hw = r["hw"].toObject();
            kits = r["kits"].toObject();
            rebuild();
        });
    }

    // ---- what there is

    static bool isOn(const QJsonValue &saved) { return saved.isString() ? saved.toString() != "off" : saved.isBool() ? saved.toBool() : saved.toDouble() > 1; }

    // away from what the real printer does
    static bool differs(const QJsonObject &t)
    {
        if (t.contains("differs"))
            return t["differs"].toBool();
        const QJsonObject val = t["value"].toObject();
        const QString kind = val["kind"].toString();
        if (kind == "number")
            return t["saved"].toDouble(1) != val["default"].toDouble(1);
        return isOn(t["saved"]) != isOn(val["default"]);
    }
    static QString nameOf(const QJsonObject &t) { return t["short"].toString(t["label"].toString()); }
    static QString lineOf(const QJsonObject &t)
    {
        if (!t["line"].toString().isEmpty())
            return t["line"].toString();
        const QString d = t["description"].toString();       // (a core without the short lines: the first sentence)
        const int stop = d.indexOf(QStringLiteral(". "));
        return stop > 0 ? d.left(stop + 1) : d;
    }
    QJsonObject tweak(const QString &tid) const
    {
        for (const auto &v : tweaks["tweaks"].toArray())
            if (v.toObject()["id"].toString() == tid)
                return v.toObject();
        return {};
    }
    // the version the serial touch screen is told (status "screen_version", the Plus 4's): another than the printer's
    // software says (seen at a start, else what QIDI's image is known to say), while the screen is there
    bool screenToldOtherwise() const
    {
        const QJsonObject v = status["screen_version"].toObject();
        if (v.isEmpty() || !v["told"].isDouble() || v["screen_off"].toBool())
            return false;
        const QJsonValue said = v["printer_said"].isDouble() ? v["printer_said"] : v["image_says"];
        return !said.isDouble() || said.toDouble() != v["told"].toDouble();
    }
    int simulatedChips() const
    {
        int n = 0;
        for (const auto &v : tweaks["chips"].toArray())
            n += v.toObject()["kind"].toString() == "simulated";
        return n;
    }

    // The page made again when what it lists changed (another printer, a tweak more), else only
    // its values
    void rebuild()
    {
        QStringList fast, disk;
        bool hidden = false;
        for (const auto &v : tweaks["tweaks"].toArray()) {
            const QJsonObject t = v.toObject();
            const QString layer = t["layer"].toString();
            if (t["advanced"].toBool() && !advanced && !differs(t)) {
                hidden = true;
                continue;
            }
            // (the accelerometers' settings only where the printer has one; a core that does not count them: all)
            if (QStringList{"resonance", "accel_ideal", "accel_exact"}.contains(t["id"].toString()) && tweaks["accelerometers"].isDouble() && tweaks["accelerometers"].toInt() == 0 && !differs(t))
                continue;
            (layer == "image" || layer == "disk" ? disk : fast) << QStringLiteral("tweak:") + t["id"].toString();
        }
        if (!tweaks["chips"].toArray().isEmpty())
            fast << QStringLiteral("chips");
        if (status["touch_screen"].isObject())      // (a touch screen with a processor of its own: the Plus 4's)
            fast << QStringLiteral("touchscreen");
        QStringList net, own, cfs, boot;
        if (hwk::cfsState(hw, kits).applies)
            cfs << QStringLiteral("cfs_kit") << QStringLiteral("cfs") << QStringLiteral("cfs_emulation");
        if (!status.isEmpty()) {
            net << QStringLiteral("network");
            if (status["boot_image"].isObject())        // (the boards that can start one: the status says)
                boot << QStringLiteral("bootimage");
            if (status["disk"].isObject())
                boot << QStringLiteral("disk");
            own << QStringLiteral("name");
            if (mount::has(status))
                own << QStringLiteral("screen");
            if (status["screen_version"].isObject())       // (a touch screen with a processor of its own: the Plus 4's)
                own << QStringLiteral("screenversion");
            own << QStringLiteral("lag");
            bool fixed = false;
            for (const char *k : {"slow", "busy_slow", "probe_slow"})
                fixed = fixed || status["settings"].toObject()[k].toDouble() > 0;
            if (fixed)
                own << QStringLiteral("fixed");
            own << QStringLiteral("sound");
        }
        const QStringList all = QStringList() << fast << QStringLiteral("|") << disk << QStringLiteral("|") << cfs << QStringLiteral("|") << net << QStringLiteral("|") << boot << QStringLiteral("|") << own << (hidden ? "h" : "");
        if (all != shown || id.isEmpty()) {
            shown = all;
            items.clear();
            while (QLayoutItem *it = groups->takeAt(0)) {
                if (it->widget())
                    it->widget()->deleteLater();
                delete it;
            }
            if (!id.isEmpty()) {
                group(tr("Faster, less faithful"), tr("Each of these makes the printer behave less like the real one. All are off unless you choose them."), fast,
                      hidden || advanced ? (advanced ? tr("Fewer") : tr("Show the settings for special cases")) : QString());
                group(tr("Changes to the printer's own disk"), tr("scribbler leaves the printer's disk alone. These are the exceptions, and each says what it writes."), disk, QString());
                group(tr("CFS filament boxes"), tr("These three are shortcuts: each changes parts of the printer's hardware."), cfs, QString());
                group(tr("Network"), hwk::netFromParts(hw) ? tr("How the printer sees the outside world. The choices come from the network parts on the Hardware page.")
                                                           : tr("How the printer sees the outside world."), net, QString());
                group(tr("Startup and storage"), tr("What the printer starts, and the disk image it uses. Changes take effect the next time it starts."), boot, QString());
                group(tr("This printer"), tr("Stored on this computer only: nothing here is written to the printer."), own, QString());
            }
        }
        refreshItems();
    }

    // a titled group: its sentence, and a box with a row for each setting
    void group(const QString &title, const QString &lead, const QStringList &keys, const QString &footLink)
    {
        if (keys.isEmpty())
            return;
        const shell::Look l = shell::look();
        auto *g = new QWidget;
        auto *v = new QVBoxLayout(g);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(4);
        v->addWidget(words(title, l.text, QFont::DemiBold, 1.15));
        v->addWidget(words(lead, l.soft));
        v->addSpacing(4);
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("shellCard"));
        auto *cl = new QVBoxLayout(card);
        cl->setContentsMargins(1, 1, 1, 1);
        cl->setSpacing(0);
        for (const QString &key : keys) {
            if (cl->count()) {
                auto *rule = new QFrame;
                rule->setFixedHeight(1);
                rule->setStyleSheet(QStringLiteral("background: %1;").arg(shell::blend(l.card, l.line, 0.7).name()));
                cl->addWidget(rule);
            }
            cl->addWidget(row(key));
        }
        v->addWidget(card);
        if (!footLink.isEmpty()) {
            auto *b = new QPushButton(footLink);
            b->setProperty("shell", "link");
            b->setCursor(Qt::PointingHandCursor);
            connect(b, &QPushButton::clicked, this, [this] {
                advanced = !advanced;
                QTimer::singleShot(0, this, [this] { rebuild(); });
            });
            v->addWidget(b, 0, Qt::AlignLeft);
        }
        groups->addWidget(g);
    }

    // one setting: its name and one line; "More"; what it is set with
    QWidget *row(const QString &key)
    {
        const shell::Look l = shell::look();
        Item it;
        it.key = key;
        it.box = new QWidget;
        auto *v = new QVBoxLayout(it.box);
        v->setContentsMargins(16, 10, 14, 10);
        v->setSpacing(6);
        auto *h = new QHBoxLayout;
        h->setSpacing(12);
        auto *texts = new QVBoxLayout;
        texts->setSpacing(2);
        it.name = words(QString(), l.text, QFont::Medium);
        it.line = words(QString(), l.soft);
        texts->addWidget(it.name);
        texts->addWidget(it.line);
        h->addLayout(texts, 1);
        it.tag = new QLabel;
        QFont tf = it.tag->font();
        tf.setPixelSize(l.small());
        it.tag->setFont(tf);
        h->addWidget(it.tag);
        it.more = new QPushButton(tr("More"));
        it.more->setProperty("shell", "link");
        it.more->setStyleSheet(QStringLiteral("QPushButton { padding: 6px 4px; }"));
        it.more->setCursor(Qt::PointingHandCursor);
        connect(it.more, &QPushButton::clicked, this, [this, key] {
            open.contains(key) ? (void)open.remove(key) : (void)open.insert(key);
            refreshItems();
        });
        h->addWidget(it.more);
        // what it is set with
        if (key.startsWith("tweak:")) {
            const QString tid = key.mid(6);
            const QJsonObject val = tweak(tid)["value"].toObject();
            const QString kind = val["kind"].toString();
            if (kind == "factor" || kind == "number") {
                it.spin = new QSpinBox;
                it.spin->setRange(val["min"].toInt(1), val["ui_max"].toInt(val["max"].toInt(10)));
                it.spin->setSuffix(tr(" times"));
                it.spin->setAccessibleName(tr("%1: how many times").arg(nameOf(tweak(tid))));
                h->addWidget(it.spin);
                QSpinBox *spin = it.spin;
                connect(spin, &QSpinBox::editingFinished, this, [this, tid, kind, spin] {
                    const QJsonObject t = tweak(tid);
                    const int n = spin->value();
                    // (leaving the box is not a choice: only a number other than the one shown is written)
                    if (n == spin->property("shown").toInt())
                        return;
                    spin->setProperty("shown", n);
                    if (kind == "number")
                        setTweak(tid, QByteArray::number(n));
                    else if (isOn(t["saved"]))
                        setTweak(tid, n == t["value"].toObject()["on"].toInt(20) ? QByteArray("\"on\"") : QByteArray::number(n));
                });
            }
            if (kind == "profile") {
                // (a file chosen, or the model's again: the Tweaks tab's control, not a switch)
                it.profile = new resonance::Choice;
                it.profile->onSet = [this, tid](const QByteArray &value) { setTweak(tid, value); };
                h->addWidget(it.profile);
            } else if (kind != "number") {
                it.onOff = new Switch;
                h->addWidget(it.onOff);
                QSpinBox *spin = it.spin;
                connect(it.onOff, &QAbstractButton::clicked, this, [this, tid, kind, spin](bool on) {
                    const int usual = tweak(tid)["value"].toObject()["on"].toInt(20);
                    setTweak(tid, !on ? QByteArray("\"off\"") : kind == "factor" && spin && spin->value() != usual && spin->value() > 1 ? QByteArray::number(spin->value()) : QByteArray("\"on\""));
                });
            }
            const QJsonObject act = tweak(tid)["action"].toObject();
            if (!act.isEmpty()) {
                it.button = new QPushButton(act["label"].toString());
                it.button->setProperty("shell", "small");
                connect(it.button, &QPushButton::clicked, this, [this, tid] { prepare(tid); });
                h->insertWidget(h->count() - 1, it.button);
            }
        } else if (key == "chips") {
            it.button = new QPushButton(tr("Change…"));
            it.button->setProperty("shell", "small");
            it.button->setToolTip(tr("Each chip's choice is on the Hardware page, with the rest of the printer's hardware"));
            connect(it.button, &QPushButton::clicked, this, [this] { if (onChips) onChips(); });
            h->addWidget(it.button);
        } else if (key == "touchscreen") {
            // the panel's own firmware, our model of the panel, or no screen (`screen`)
            it.choice = new QComboBox;
            it.choice->setAccessibleName(tr("Touch screen"));
            it.choice->addItem(tr("Simulated (our model of the panel)"), QStringLiteral("simulated"));
            it.choice->setItemData(0, tr("Our model of the panel runs the screen program: much lighter on this computer. New printers start with it"), Qt::ToolTipRole);
            it.choice->addItem(tr("Emulated"), QStringLiteral("emulated"));
            it.choice->setItemData(1, tr("The panel's own firmware runs in an emulated processor: the most faithful"), Qt::ToolTipRole);
            it.choice->addItem(tr("Off"), QStringLiteral("off"));
            it.choice->setItemData(2, tr("No touch screen: use the printer through its web page"), Qt::ToolTipRole);
            QComboBox *c = it.choice;
            connect(c, &QComboBox::activated, this, [this, c] {
                if (c->currentData().toString() != c->property("shown").toString())
                    setSettings(QJsonObject{{"screen", c->currentData().toString()}}, tr("Touch screen"));
            });
            h->addWidget(it.choice);
        } else if (key == "network") {
            it.choice = new QComboBox;
            it.choice->setAccessibleName(tr("Network"));
            QComboBox *c = it.choice;
            connect(c, &QComboBox::activated, this, [this, c] {
                if (c->currentData().toString() != c->property("shown").toString())
                    setSettings(QJsonObject{{"network", c->currentData().toString()}}, tr("Network"));
            });
            h->addWidget(it.choice);
        } else if (key == "bootimage") {
            // its own system, the boot image chosen, or another file (the file picker)
            it.choice = new QComboBox;
            it.choice->setAccessibleName(tr("Boot image"));
            QComboBox *c = it.choice;
            connect(c, &QComboBox::activated, this, [this, c] {
                const QString want = c->currentData().toString();
                const bool own = status["boot_image"].toObject()["file"].isNull();
                if (want == "own" && !own) {
                    setSettings(QJsonObject{{"boot_image", "off"}}, tr("Boot image"));
                } else if (want == "choose") {
                    const QString f = QFileDialog::getOpenFileName(this, tr("Choose a boot image"), QString(), tr("Boot images (*.uImage *.uimage *.img *.bin);;All files (*)"));
                    if (!f.isEmpty())
                        setSettings(QJsonObject{{"boot_image", QDir::toNativeSeparators(f)}}, tr("Boot image"));
                    else
                        refreshItems();     // (cancelled: back to what is set)
                }
            });
            h->addWidget(it.choice);
        } else if (key == "disk") {
            // the disk image file: another one (Change…), a copy in the printer's folder; below, keep it unchanged
            it.button2 = new QPushButton(tr("Copy into folder…"));
            it.button2->setProperty("shell", "small");
            it.button2->setToolTip(tr("Copy this disk image into the printer's folder and use the copy. The file it came from is left as it is."));
            connect(it.button2, &QPushButton::clicked, this, [this] { copyDisk(); });
            h->addWidget(it.button2);
            it.button = new QPushButton(tr("Change…"));
            it.button->setProperty("shell", "small");
            it.button->setToolTip(tr("Use another disk image file. Nothing is copied: the printer reads and writes that file where it is."));
            connect(it.button, &QPushButton::clicked, this, [this] {
                const QString now = status["disk"].toObject()["path"].toString();
                const QString f = QFileDialog::getOpenFileName(this, tr("Choose a disk image"), QFileInfo(now).absolutePath(), tr("Disk images (*.img *.bin);;All files (*)"));
                if (!f.isEmpty() && QFileInfo(f).absoluteFilePath() != QFileInfo(now).absoluteFilePath())
                    setSettings(QJsonObject{{"disk", QDir::toNativeSeparators(f)}}, tr("Disk image"));
            });
            h->addWidget(it.button);
            it.check = new QCheckBox(tr("Keep this image unchanged (changes are thrown away when the printer stops)"));
            QCheckBox *c = it.check;
            connect(c, &QCheckBox::clicked, this, [this](bool on) { setSettings(QJsonObject{{"disk_changes", on ? "discard" : "keep"}}, tr("Keep this image unchanged")); });
        } else if (key == "name") {
            it.edit = new QLineEdit;
            it.edit->setMaxLength(60);
            it.edit->setMinimumWidth(240);
            it.edit->setAccessibleName(tr("Name"));
            QLineEdit *e = it.edit;
            connect(e, &QLineEdit::editingFinished, this, [this, e] {
                const QString to = e->text().trimmed();
                if (!to.isEmpty() && to != status["name"].toString())
                    setSettings(QJsonObject{{"name", to}}, tr("Name"));
            });
            h->addWidget(it.edit);
        } else if (key == "screen") {
            it.choice = new QComboBox;
            it.choice->setAccessibleName(tr("Screen mounted"));
            QComboBox *c = it.choice;
            connect(c, &QComboBox::activated, this, [this, c] {
                if (c->currentData().toInt() != mount::chosen(status))
                    setSettings(mount::setting(status, c->currentData().toInt()), tr("Screen mounted"));
            });
            h->addWidget(it.choice);
        } else if (key == "screenversion") {
            // the screen program's own version, another number (typed in the box beside), or what the printer's software says
            it.spin = new QSpinBox;
            it.spin->setRange(0, 2147483647);
            it.spin->setAccessibleName(tr("Version number the screen is told"));
            it.spin->hide();
            h->addWidget(it.spin);
            it.choice = new QComboBox;
            it.choice->setAccessibleName(tr("Version the screen is told"));
            QComboBox *c = it.choice;
            QSpinBox *n = it.spin;
            connect(c, &QComboBox::activated, this, [this, c, n] {
                const QString want = c->currentData().toString();
                if (want == c->property("shown").toString())
                    return;
                if (want == "number") {     // (written once the number is typed: the box beside)
                    n->show();
                    n->setFocus();
                    n->selectAll();
                    return;
                }
                n->hide();
                setSettings(QJsonObject{{"screen_version", want == "off" ? QJsonValue("off") : QJsonValue()}}, tr("Version the screen is told"));
            });
            connect(n, &QSpinBox::editingFinished, this, [this, c, n] {
                if (c->currentData().toString() != "number" || (c->property("shown").toString() == "number" && n->value() == n->property("shown").toInt()))
                    return;
                n->setProperty("shown", n->value());
                c->setProperty("shown", QStringLiteral("number"));
                setSettings(QJsonObject{{"screen_version", n->value()}}, tr("Version the screen is told"));
            });
            h->addWidget(it.choice);
        } else if (key == "lag") {
            it.real = new QDoubleSpinBox;
            it.real->setRange(0, 50);
            it.real->setSingleStep(0.5);
            it.real->setDecimals(1);
            it.real->setSpecialValueText(tr("default (20 times)"));
            it.real->setSuffix(tr(" times"));
            it.real->setAccessibleName(tr("At most this much slower"));
            QDoubleSpinBox *s = it.real;
            connect(s, &QDoubleSpinBox::editingFinished, this, [this, s] {
                // (leaving the box is not a choice: only a value other than the one shown is written - so opening the
                // settings never writes the default as a setting of its own)
                if (s->value() == s->property("shown").toDouble())
                    return;
                s->setProperty("shown", s->value());
                setSettings(QJsonObject{{"lag_slow", s->value() > 0 ? QJsonValue(s->value()) : QJsonValue()}}, tr("Slow-down limit"));
            });
            h->addWidget(it.real);
        } else if (key == "fixed") {
            it.button = new QPushButton(tr("Remove"));
            it.button->setProperty("shell", "small");
            connect(it.button, &QPushButton::clicked, this, [this] {
                setSettings(QJsonObject{{"busy_slow", QJsonValue()}, {"probe_slow", QJsonValue()}, {"slow", QJsonValue()}}, tr("Fixed slow-down"));
            });
            h->addWidget(it.button);
        } else if (key == "cfs_kit" || key == "cfs_emulation") {
            it.onOff = new Switch;
            connect(it.onOff, &QAbstractButton::clicked, this, [this, key](bool on) {
                setSettings(QJsonObject{{key, key == "cfs_kit" ? (on ? "on" : "off") : (on ? "firmware" : "model")}}, key == "cfs_kit" ? tr("CFS kit") : tr("How the CFS boxes run"));
            });
            h->addWidget(it.onOff);
        } else if (key == "cfs") {
            it.choice = new QComboBox;
            it.choice->setAccessibleName(tr("Number of CFS boxes"));
            for (int n = 0; n <= 4; n++)
                it.choice->addItem(QString::number(n), n);
            QComboBox *c = it.choice;
            connect(c, &QComboBox::activated, this, [this, c] {
                if (c->currentData().toInt() != c->property("shown").toInt())
                    setSettings(QJsonObject{{"cfs", c->currentData().toInt()}}, tr("Number of CFS boxes"));
            });
            h->addWidget(it.choice);
        } else if (key == "sound") {
            it.onOff = new Switch;
            connect(it.onOff, &QAbstractButton::clicked, this, [this](bool on) { setSettings(QJsonObject{{"sound", on ? "on" : "off"}}, tr("Sounds")); });
            h->addWidget(it.onOff);
        }
        v->addLayout(h);
        if (it.check)
            v->addWidget(it.check);
        it.detail = words(QString(), l.soft);
        it.detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        it.detail->hide();
        // (not as wide as the row: easier to read; a margin, since a label held to a width of its own is cut at its last line)
        auto *dl = new QHBoxLayout;
        dl->setContentsMargins(0, 0, 0, 0);
        dl->addWidget(it.detail, 1);
        dl->addSpacing(150);
        v->addLayout(dl);
        if (key.startsWith(QStringLiteral("cfs")) || key == "network") {
            it.link = new QLabel;
            it.link->setTextFormat(Qt::RichText);
            it.link->setWordWrap(true);
            connect(it.link, &QLabel::linkActivated, this, [this](const QString &href) {
                if (onHardware)
                    onHardware(href.section(' ', 0, 0), href.section(' ', 1));
            });
            it.link->hide();
            v->insertWidget(1, it.link);
        }
        if (it.onOff)
            it.onOff->setAccessibleName(key);
        items.insert(key, it);
        return it.box;
    }

    // ---- the values

    void refreshItems()
    {
        const shell::Look l = shell::look();
        const bool running = tweaks["running"].toBool();
        const QJsonObject set = status["settings"].toObject();
        int n = 0;
        for (const auto &v : tweaks["tweaks"].toArray())
            n += differs(v.toObject());
        const int sim = simulatedChips();
        n += sim > 0;
        n += screenToldOtherwise();
        summary->setText(tweaks.isEmpty() ? QString() : n == 0 ? tr("Same as the real printer: nothing turned on") : n == 1 ? tr("1 thing differs from the real printer") : tr("%1 things differ from the real printer").arg(n));
        summary->setVisible(!tweaks.isEmpty());
        summary->setStyleSheet(QStringLiteral("background: %1; color: %2; border-radius: 8px; padding: 7px 14px; font-weight: 500;")
                                   .arg((n ? l.noteBack : l.okBack).name(), (n ? l.waitText : l.okText).name()));
        const auto blocked = hwk::netBlocked(hw);
        for (Item &it : items) {
            QString name, line, detail, tag, tagTip;
            bool amber = false;
            if (it.key.startsWith("tweak:")) {
                const QString tid = it.key.mid(6);
                const QJsonObject t = tweak(tid), val = t["value"].toObject();
                const QString kind = val["kind"].toString(), layer = t["layer"].toString();
                const bool busy = pending.contains(tid), can = t["enabled"].toBool() && !busy, away = differs(t);
                const QJsonValue saved = t["saved"];
                name = nameOf(t);
                line = lineOf(t);
                detail = t["description"].toString();
                if (!t["warning"].toString().isEmpty())
                    detail += QStringLiteral("\n\n") + t["warning"].toString();
                if (!t["state"].toString().isEmpty())
                    detail += QStringLiteral("\n\n") + tr("Now: %1.").arg(t["state"].toString());
                if (!t["enabled"].toBool() && !t["why_not"].toString().isEmpty())
                    detail += QStringLiteral("\n") + t["why_not"].toString();
                if (it.profile) {
                    // (which profile, and its modes: rich text, as on the Tweaks tab)
                    it.line->setTextFormat(Qt::RichText);
                    it.detail->setTextFormat(Qt::RichText);
                    line = resonance::line(t);
                    detail = resonance::detail(t);
                    it.profile->show(t, can);
                }
                if (it.onOff) {
                    it.onOff->setChecked(isOn(saved));
                    it.onOff->setEnabled(can);
                    it.onOff->setWarn(away);
                    it.onOff->setAccessibleName(name);
                    it.onOff->setToolTip(t["enabled"].toBool() ? QString() : t["why_not"].toString());
                }
                if (it.spin && !it.spin->hasFocus()) {
                    QSignalBlocker b(it.spin);
                    const int v = kind == "factor" ? (saved.isDouble() ? saved.toInt() : val["on"].toInt(20)) : int(saved.toDouble(1));
                    if (v > it.spin->maximum())     // (set higher on the command line: shown as it is)
                        it.spin->setMaximum(v);
                    it.spin->setValue(v);
                    it.spin->setProperty("shown", it.spin->value());
                    it.spin->setEnabled(can);
                    it.spin->setVisible(kind == "number" || isOn(saved));
                    it.spin->setToolTip(t["warning"].toString());
                }
                if (it.button) {
                    const QJsonObject a = t["action"].toObject();
                    it.button->setEnabled(a["enabled"].toBool() && !busy);
                    it.button->setToolTip(a["enabled"].toBool() ? QString() : a["why_not"].toString());
                }
                if (busy) {
                    tag = tr("working…");
                } else if (t["pending"].toBool()) {
                    tag = tr("from the next start");
                    amber = true;
                } else if (!t["enabled"].toBool() && tid == "adb") {
                    tag = tr("set when the printer was created");
                } else if (!t["enabled"].toBool()) {
                    tag = layer == "image" && running ? tr("only while off") : layer == "live" && !running ? tr("applied while running") : tr("not now");
                    tagTip = t["why_not"].toString();
                } else if (away && it.onOff && !it.onOff->isChecked()) {
                    tag = tr("differs");        // (something the real printer does is switched off)
                    amber = true;
                } else if (away && it.profile) {
                    tag = tr("differs");        // (a profile of one's own)
                    amber = true;
                } else if (layer == "live" && running) {
                    tag = tr("immediate");
                }
            } else if (it.key == "chips") {
                const int all = int(tweaks["chips"].toArray().size());
                name = tr("Controller chips");
                line = sim == 0 ? tr("All %1 emulated: each runs the device's actual firmware.").arg(all)
                                : tr("%1 of %2 simulated: our own translation of the firmware's code (fast, but only as accurate as our translation).").arg(sim).arg(all);
                detail = tr("Emulated: the chip runs the device's actual firmware in an emulated processor (most accurate). "
                            "Simulated: our own translation of the firmware's code into scribbler's engine (fast; only as accurate as our translation). "
                            "You choose for each chip on the Hardware page.");
                if (sim) {
                    tag = tr("differs");
                    amber = true;
                }
            } else if (it.key == "touchscreen") {
                const QJsonObject ts = status["touch_screen"].toObject();
                const QString mode = ts["setting"].toString("emulated"), now = ts["now"].toString();
                if (!it.choice->view()->isVisible()) {
                    QSignalBlocker b(it.choice);
                    it.choice->setCurrentIndex(qMax(0, it.choice->findData(mode)));
                    it.choice->setProperty("shown", mode);
                }
                name = tr("Touch screen");
                line = mode == "simulated" ? tr("Simulated: our model of the panel runs QIDI's screen program. It uses a few per cent of a core instead of about one.")
                     : mode == "off"       ? tr("Off: the printer runs without its touch screen. Use it through its web page.")
                                           : tr("Emulated: the panel's own firmware runs QIDI's screen program, as on the real printer. It uses about one core of this computer.");
                if (!ts["program"].toBool() && mode != "off")
                    line += QStringLiteral(" ") + tr("The screen program (QD_Plus4_UI) isn't in the firmware folder yet, so the printer starts without a screen.");
                detail = tr("The touch screen has a processor of its own. Simulated (what new printers start with): scribbler's own model of the panel runs "
                            "QIDI's screen program, without the panel's firmware. It draws the same screens and gives the same replies in our tests, but it is "
                            "our model, so it may differ from a real panel in ways the tests don't cover. Emulated (the most faithful choice): the panel's "
                            "processor runs its own firmware, which runs the screen program, at about one core of this computer. Either way the panel "
                            "keeps the same flash, so switching keeps the screen program, one updated from the printer included, and the settings the "
                            "program saved. Takes effect the next time the printer starts. Command line: scribbler set %1 screen=simulated|emulated|off.").arg(id);
                if (running && !now.isEmpty() && now != (mode == "off" ? QString() : mode)) {
                    tag = tr("from the next start");
                    amber = true;
                } else if (running && now.isEmpty() && mode != "off" && ts["program"].toBool()) {
                    tag = tr("from the next start");
                    amber = true;
                } else if (mode != "emulated") {
                    tag = tr("differs");
                    tagTip = mode == "simulated" ? tr("Our model of the panel, not its own firmware") : tr("The printer runs without its touch screen");
                    amber = true;
                }
            } else if (it.key == "network") {
                const QString netNow = set["network"].toString("none");
                if (!it.choice->view()->isVisible()) {
                    QSignalBlocker b(it.choice);
                    it.choice->clear();
                    for (const auto &v : status["networks"].toArray())
                        it.choice->addItem(netName(v.toString()), v.toString());
                    it.choice->setCurrentIndex(qMax(0, it.choice->findData(netNow)));
                    it.choice->setProperty("shown", it.choice->currentData());
                    // (a network whose part is disabled can't be chosen: said in the list)
                    if (auto *m = qobject_cast<QStandardItemModel *>(it.choice->model()))
                        for (int i = 0; i < it.choice->count(); i++)
                            if (blocked.contains(it.choice->itemData(i).toString()) && it.choice->itemData(i).toString() != netNow) {
                                m->item(i)->setEnabled(false);
                                m->item(i)->setText(tr("%1 (not fitted)").arg(it.choice->itemText(i)));
                            }
                }
                name = tr("Connection");
                line = netNow == "ethernet" ? tr("A cable into the emulator's own small network.")
                       : netNow == "wifi" ? tr("The emulated Wi-Fi chip: join \"scribbler-open\" or \"scribbler\" on the printer's screen.")
                       : netNow == "both" ? tr("A cable and the Wi-Fi chip together.")
                                          : tr("Nothing plugged in: no web page, no slicer, no job service.");
                if (blocked.contains(netNow)) {
                    line = tr("%1 is chosen, but %2: the printer won't start. Enable it, or choose another network.").arg(netName(netNow), blocked[netNow].first);
                    tag = tr("won't start");
                    amber = true;
                }
                if (it.link) {
                    QStringList ways;
                    for (auto b = blocked.begin(); b != blocked.end(); ++b)
                        if (b.key() != "both" && !ways.contains(b.value().second))
                            ways << b.value().second;
                    it.link->setText(ways.isEmpty() ? QString() : tr("Not available: %1. <a href=\"select part:%2\">Show it</a>").arg(blocked.value(blocked.contains("wifi") ? QStringLiteral("wifi") : QStringLiteral("ethernet")).first, ways.first()));
                    it.link->setVisible(!ways.isEmpty());
                }
                detail = tr("With a cable the printer gets an address automatically, and its web page and Creality's LAN protocol are reachable on this computer (127.0.0.1). "
                            "On Wi-Fi it sees the networks \"scribbler\" (password \"scribbler\") and \"scribbler-open\"; join one from the printer's screen. "
                            "With both, as on a real K1 Max, this computer uses whichever is active: Ethernet first, Wi-Fi when Ethernet goes down.");
            } else if (it.key == "bootimage") {
                const QJsonObject b = status["boot_image"].toObject();
                const QString file = b["file"].toString(), now = b["now"].toString();
                if (!it.choice->view()->isVisible()) {
                    QSignalBlocker block(it.choice);
                    it.choice->clear();
                    it.choice->addItem(tr("The printer's own system (from its disk)"), QStringLiteral("own"));
                    if (!file.isEmpty())
                        it.choice->addItem(file, QStringLiteral("file"));
                    it.choice->insertSeparator(it.choice->count());
                    it.choice->addItem(tr("Choose a file…"), QStringLiteral("choose"));
                    it.choice->setCurrentIndex(file.isEmpty() ? 0 : 1);
                }
                name = tr("Boot image");
                line = file.isEmpty() ? tr("Starts the system on its own disk, as the real printer does.")
                                      : tr("Starts %1 instead of its own system. Its disk stays connected.").arg(file);
                if (b["pending"].toBool()) {
                    line += QStringLiteral(" ") + (now.isEmpty() ? tr("Running its own system until the next start.") : tr("Running %1 until the next start.").arg(now));
                    tag = tr("from the next start");
                    amber = true;
                } else if (!file.isEmpty()) {
                    tag = tr("not its own system");
                    amber = true;
                }
                detail = tr("A boot image of your own is started in place of the system on the printer's disk, for example nocry's rescue image. "
                            "It must be a uImage that unpacks itself and needs nothing passed to it. "
                            "The disk stays connected as usual, so the system you start can read and write it. "
                            "The file is copied into the printer's folder; the original isn't needed afterwards. "
                            "Takes effect the next time the printer starts. "
                            "Command line: scribbler set %1 boot_image=FILE (off: its own system again).").arg(id);
            } else if (it.key == "disk") {
                const QJsonObject d = status["disk"].toObject(), run = d["run"].toObject();
                const QString path = QDir::toNativeSeparators(d["path"].toString());
                const bool missing = d["missing"].toBool(), discard = d["changes"].toString() == "discard";
                // (a long path shortened in its middle: the folder's start and the file's name stay)
                const QString shortPath = it.line->fontMetrics().elidedText(path, Qt::ElideMiddle, 340);
                name = tr("Disk image");
                line = missing ? tr("Missing: %1. Put the file back, or choose another one.").arg(shortPath)
                               : tr("%1 · %2").arg(shortPath, QLocale().formattedDataSize(qint64(d["bytes"].toDouble()), 1, QLocale::DataSizeTraditionalFormat));
                line += QStringLiteral("\n") + (discard ? tr("Changes are thrown away when the printer stops; the file stays as it is.") : tr("Changes are written to this file."));
                if (running && !run.isEmpty() && (run["changes"].toString() == "discard") != discard)
                    line += QStringLiteral(" ") + (run["changes"].toString() == "discard" ? tr("(This run throws its changes away.)") : tr("(This run writes its changes to the file.)"));
                it.line->setToolTip(path);
                it.button->setEnabled(!running);
                it.button2->setVisible(!d["in_folder"].toBool(true) && !missing);
                it.button2->setEnabled(!running);
                {
                    QSignalBlocker block(it.check);
                    it.check->setChecked(discard);
                }
                if (missing) {
                    tag = tr("missing");
                    amber = true;
                } else if (running) {
                    tag = tr("only while off");
                    tagTip = tr("The disk image can be changed while the printer is off.");
                }
                detail = tr("The printer's eMMC as a file, like a virtual machine's disk: the printer's system reads and writes it where it is. "
                            "Change… makes another image file the printer's disk; nothing is copied. It must be an image of the same kind: the same partitions as the disk now. "
                            "The controller chips' flash, the settings and the hardware stay as they are: they don't change with the disk. "
                            "One running printer at a time can use a file. "
                            "Copy into folder… copies the image into the printer's folder and uses the copy. "
                            "Deleting the printer never deletes an image outside its folder. "
                            "Command line: scribbler set %1 disk=FILE, disk_changes=keep|discard; scribbler disk %1 copy.").arg(id);
            } else if (it.key == "name") {
                name = tr("Name");
                line = tr("Shown in the list and on the printer's window.");
                if (!it.edit->hasFocus())
                    it.edit->setText(status["name"].toString());
            } else if (it.key == "screen") {
                const int turn = mount::chosen(status), built = mount::asBuilt(status), shown = mount::now(status);
                if (!it.choice->view()->isVisible()) {
                    QSignalBlocker b(it.choice);
                    it.choice->clear();
                    for (const mount::Choice &c : mount::choices(status))
                        it.choice->addItem(c.label, c.turn);
                    it.choice->setCurrentIndex(qMax(0, it.choice->findData(turn)));
                }
                name = tr("Screen mounted");
                const QString known = mount::name(status, turn);
                line = turn == built ? tr("As built: %1, as the printer ships.").arg(mount::shape(status, turn))
                     : known.isEmpty() ? tr("Turned to %1°, %2: not as built, like a remounted screen.").arg(turn).arg(mount::shape(status, turn))
                                       : tr("%1: %2°, %3. Not as built, like a remounted screen.").arg(known).arg(turn).arg(mount::shape(status, turn));
                detail = tr("How the printer's screen is mounted: the window shows its picture rotated clockwise by this much, and touch follows the rotation. "
                            "The firmware is not told: it draws as it always does, so its screens appear sideways at a rotation they were not designed for "
                            "(Creality's on the Nebula Pad at 0°; SimpleAF's GrumpyScreen is drawn for the landscape holder that SimpleAF's guide uses). "
                            "A real screen can be mounted this way, so this does not count as a difference from the real printer. "
                            "A running printer's window rotates immediately. Command line: scribbler set %1 rotate=0|90|180|270 (null: as built, %2°).").arg(id).arg(built);
                if (shown >= 0 && shown != turn) {
                    tag = tr("from the next start");
                    amber = true;
                } else if (shown >= 0) {
                    tag = tr("immediate");
                }
            } else if (it.key == "screenversion") {
                const QJsonObject v = status["screen_version"].toObject();
                const QString setting = v["setting"].toString();
                const int program = v["program"].toInt(), told = v["told"].toInt();
                // (what the program shows itself as on its notice: "UI:213" for 20103)
                const QString label = v["program_label"].isString() ? tr(" (UI %1)").arg(v["program_label"].toString()) : QString();
                // what the printer's software says: seen on the line at a start, else what QIDI's image is known to say
                const QString reports = v["printer_said"].isDouble() ? QString::number(v["printer_said"].toInt())
                                                                     : tr("%1 on QIDI's June 2024 image").arg(v["image_says"].toInt());
                if (!it.choice->view()->isVisible() && !it.spin->hasFocus()) {
                    QSignalBlocker b(it.choice), b2(it.spin);
                    it.choice->clear();
                    it.choice->addItem(tr("%1, the screen program's own").arg(program), QStringLiteral("program"));
                    it.choice->setItemData(0, tr("The number the screen program expects to be told"), Qt::ToolTipRole);
                    it.choice->addItem(tr("Another number"), QStringLiteral("number"));
                    it.choice->addItem(tr("The printer software's own"), QStringLiteral("off"));
                    it.choice->setCurrentIndex(qMax(0, it.choice->findData(setting)));
                    it.choice->setProperty("shown", setting);
                    it.spin->setValue(setting == "number" ? told : program);
                    it.spin->setProperty("shown", it.spin->value());
                    it.spin->setVisible(setting == "number");
                }
                name = tr("Version the screen is told");
                if (setting == "off")
                    line = tr("The printer software's own (%1), as on a real Plus 4. The screen shows \"UI version doesn't match firmware\" "
                              "unless that is the number its program%2 expects, %3.").arg(reports, label).arg(program);
                else if (told == program)
                    line = tr("%1, the number the screen program%2 expects, so it shows no version notice. The printer's software reports %3; "
                              "a real Plus 4 with these versions shows \"UI version doesn't match firmware\".").arg(told).arg(label, reports);
                else
                    line = tr("%1, in place of the printer software's %2. The screen shows \"UI version doesn't match firmware\" "
                              "unless this is the number its program%3 expects, %4.").arg(told).arg(reports, label).arg(program);
                detail = tr("When it starts, the printer's software (QIDI's xindi) tells the touch screen its version, and the screen program compares that with "
                            "its own. scribbler can change that number on its way to the screen, so the screen is told another one. Only that one "
                            "message changes: the printer's software, its files and its disk stay exactly as they are, and so does everything else "
                            "on the line. This is on by default, so the screen shows no notice; choose \"The printer software's own\" for a screen "
                            "that behaves as on a real Plus 4. The notice blocks nothing either way. "
                            "The number the screen program expects is read from the program itself (%1); QIDI's screen program 2.1.3 calls itself "
                            "UI 213 and expects 20103. Takes effect the next time the printer starts. "
                            "Command line: scribbler set %2 screen_version=NUMBER|program|off.")
                             .arg(v["program_from"].toString() == "default" ? tr("not found in it, so %1 is assumed").arg(program)
                                                                             : tr("%1 here").arg(program),
                                  id);
                if (v["screen_off"].toBool()) {
                    line = tr("No effect while the touch screen is off (screen=off).") + QStringLiteral(" ") + line;
                    tag = tr("no effect");
                    tagTip = tr("The printer runs without its touch screen (screen=off)");
                } else if (screenToldOtherwise()) {
                    tag = tr("differs");
                    tagTip = tr("A real Plus 4 with these versions shows the version notice");
                    amber = true;
                }
            } else if (it.key == "lag") {
                name = tr("Slow-down limit");
                line = tr("The most it may slow down from real time when this computer is busy.");
                detail = tr("Time slows down for the whole printer, as much as needed, when a chip's emulator falls behind, the board's processors are too busy, "
                            "or one of Klipper's deadlines gets close; Klipper never sees the clock jump. Default: at most 20 times; 1: never.");
                if (!it.real->hasFocus()) {
                    QSignalBlocker b(it.real);
                    // (a number, or the text the command line stores: "lag_slow=20")
                    it.real->setValue(set["lag_slow"].toVariant().toDouble());
                    it.real->setProperty("shown", it.real->value());
                }
            } else if (it.key == "fixed") {
                QStringList fixed;
                for (const char *k : {"slow", "busy_slow", "probe_slow"})
                    if (set[k].toDouble() > 0)
                        fixed << QStringLiteral("%1=%2").arg(QLatin1String(k)).arg(set[k].toDouble());
                name = tr("Fixed slow-down, set by hand");
                line = tr("Set on the command line: %1. Without it, time slows down automatically, only where needed.").arg(fixed.join(", "));
                tag = tr("differs");
                amber = true;
            } else if (it.key.startsWith(QStringLiteral("cfs"))) {
                const hwk::CfsState c = hwk::cfsState(hw, kits);
                const QString showKit = QStringLiteral("filter %1").arg(tr("CFS kit"));
                if (it.key == "cfs_kit") {
                    name = tr("CFS kit fitted");
                    line = tr("The K1 Series CFS Upgrade Kit: cutter, its switch, head sensor, purge chute and wiper, the USB cable and its boxes.");
                    detail = tr("Turning it on adds the kit's parts to the hardware, as Add > K1 Series CFS Upgrade Kit does with its usual choices; turning it off removes them again, "
                                "as Remove kit does. Changes you made to those parts go with them; Undo on the Hardware page brings them back.");
                    it.onOff->setChecked(c.fitted);
                    QString list = c.names.mid(0, 4).join(QStringLiteral(", ")).toHtmlEscaped();
                    if (c.names.size() > 4)
                        list += QStringLiteral("…");
                    it.link->setText(c.fitted ? tr("Changes the kit's %1 parts (%2) on the Hardware page. <a href=\"%3\">Show them</a>").arg(c.parts.size()).arg(list, showKit)
                                              : tr("Changes the kit's parts on the Hardware page. <a href=\"add kit:%1\">Show where they go</a>").arg(c.kit));
                } else if (it.key == "cfs") {
                    name = tr("Number of CFS boxes");
                    line = tr("Boxes on the kit's USB cable, 0 to 4.");
                    detail = tr("Each box is a part on the kit's USB cable: CFS box 1 to 4. With 0 the cable stays, with nothing on it.");
                    if (!it.choice->view()->isVisible()) {
                        QSignalBlocker b(it.choice);
                        it.choice->setCurrentIndex(int(c.boxes.size()));
                        it.choice->setProperty("shown", int(c.boxes.size()));
                    }
                    it.choice->setEnabled(c.fitted);
                    it.link->setText(!c.fitted ? tr("Needs the kit.")
                                     : c.boxes.isEmpty() ? tr("Changes the CFS box parts on the Hardware page.")
                                     : (c.boxes.size() == 1 ? tr("Adds or removes CFS box parts on the Hardware page; there is 1 now. <a href=\"filter %1\">Show it</a>").arg(tr("CFS box"))
                                                           : tr("Adds or removes CFS box parts on the Hardware page; there are %1 now. <a href=\"filter %2\">Show them</a>").arg(c.boxes.size()).arg(tr("CFS box"))));
                } else {
                    name = tr("CFS boxes run their own firmware");
                    line = c.run == "mixed" ? tr("Chosen per box on the Hardware page.")
                                            : tr("On: each box runs its real firmware, emulated. Off: scribbler's model of a box, lighter and less faithful.");
                    detail = tr("Sets \"Runs as\" on every CFS box part. A box can also be set on its own on the Hardware page; this row then says \"Chosen per box\".");
                    it.onOff->setChecked(c.run == "emulated");
                    it.onOff->setEnabled(c.fitted && !c.boxes.isEmpty());
                    it.link->setText(!c.fitted ? tr("Needs the kit.") : tr("Changes how each CFS box part runs on the Hardware page. <a href=\"filter %1\">Show them</a>").arg(tr("CFS box")));
                    if (c.fitted && c.run != "emulated" && !c.boxes.isEmpty()) {
                        tag = tr("model");
                        tagTip = tr("scribbler's own model of the box: lighter, less faithful than its firmware");
                    }
                }
                it.line->setEnabled(it.key == "cfs_kit" || c.fitted);
                it.link->setVisible(true);
            } else if (it.key == "sound") {
                const QJsonValue s = set["sound"];
                name = tr("Printer beeps on this computer");
                line = s.isString() ? tr("Set for this printer.") : tr("Uses the setting in Preferences, unless set here.");
                detail = tr("You hear the printer's buzzer while its window is open. The speaker button at the bottom of that window is the same switch, and also sets the volume.");
                it.onOff->setChecked(s.isString() ? s.toString() == "on" : soundDefaultOn());
                it.onOff->setAccessibleName(name);
            }
            it.name->setText(name);
            it.line->setText(line);
            it.detail->setText(detail);
            it.more->setVisible(!detail.isEmpty());
            const bool opened = open.contains(it.key) && !detail.isEmpty();
            it.more->setText(opened ? tr("Less") : tr("More"));
            it.more->setAccessibleName(opened ? tr("Less about %1").arg(name) : tr("More about %1").arg(name));
            it.detail->setVisible(opened);
            it.tag->setText(tag);
            it.tag->setToolTip(tagTip);
            it.tag->setVisible(!tag.isEmpty());
            QPalette p = it.tag->palette();
            p.setColor(QPalette::WindowText, amber ? l.waitText : l.softer);
            it.tag->setPalette(p);
        }
        // the staged restart
        const QJsonObject rs = tweaks["restart"].toObject();
        QStringList what;
        for (const auto &w : rs["items"].toArray())
            what << w.toObject()["what"].toString();
        restartNote->setVisible(restarting || (running && rs["needed"].toBool()));
        restartText->setText(restarting ? tr("Restarting Klipper… (waiting for it to come back)")
                             : tr("Klipper needs a restart for: %1.").arg(what.join("; ")) + (rs["allowed"].toBool() ? QString() : QStringLiteral(" ") + rs["why"].toString()));
        restartButton->setVisible(!restarting);
        restartButton->setEnabled(rs["allowed"].toBool());
        foot->setText(id.isEmpty() ? QString() : tr("Changes take effect at the printer's next start%1. The same settings from the command line: scribbler set %2 NAME=VALUE (scribbler tweaks %2 lists them).")
                                                     .arg(running ? tr(" (power it off and start it again)") : QString(), id));
    }

    static QString netName(const QString &key)
    {
        return key == "ethernet" ? tr("Ethernet cable") : key == "wifi" ? tr("Wi-Fi") : key == "both" ? tr("Ethernet and Wi-Fi") : key == "none" ? tr("None") : key;
    }

    // ---- changes

    void say(const QString &text, bool bad = false)
    {
        QPalette p = said->palette();
        p.setColor(QPalette::WindowText, bad ? shell::look().waitText : shell::look().soft);
        said->setPalette(p);
        said->setText(text);
        said->setVisible(!text.isEmpty());
    }

    void setTweak(const QString &tid, const QByteArray &value)
    {
        pending.insert(tid);
        const QByteArray i = id.toUtf8(), t = tid.toUtf8();
        const QString name = nameOf(tweak(tid));
        async(this, [i, t, value] { return take(nvm_tweak_set_json(i.constData(), t.constData(), value.constData())); }, [this, tid, name](const QJsonObject &r) {
            pending.remove(tid);
            QStringList notes;
            for (const auto &n : r["notes"].toArray())
                notes << n.toString();
            say(r["ok"].toBool() ? tr("%1: %2.").arg(name, notes.join("; ")) : r["error"].toString(), !r["ok"].toBool());
            fetch();
            if (onChanged)
                onChanged();
        });
        refreshItems();
    }

    void setSettings(const QJsonObject &o, const QString &name)
    {
        const QByteArray i = id.toUtf8(), v = QJsonDocument(o).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, name](const QJsonObject &r) {
            QString error = r["error"].toString();
            if (error.startsWith(QStringLiteral("kernel: ")))     // (the boot image's setting, by its command-line name)
                error = tr("Can't use that boot image: %1").arg(error.mid(8));
            say(r["ok"].toBool() ? tr("%1: saved.").arg(name) : error, !r["ok"].toBool());
            fetch();
            if (onChanged)
                onChanged();
        });
    }

    // the disk image copied into the printer's folder, and made its disk (nvm_disk_copy_json): asked first, with its size
    void copyDisk()
    {
        const QJsonObject d = status["disk"].toObject();
        const QString size = QLocale().formattedDataSize(qint64(d["bytes"].toDouble()), 1, QLocale::DataSizeTraditionalFormat);
        if (QMessageBox::question(this, tr("Copy into folder"),
                                  tr("Copy %1 (%2) into the printer's folder and use the copy?\n\nThe file it came from is left as it is. Where the file system can, the copy shares its blocks with the original and takes no room at first.")
                                      .arg(QDir::toNativeSeparators(d["path"].toString()), size))
            != QMessageBox::Yes)
            return;
        say(tr("Copying the disk image (%1)…").arg(size));
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_disk_copy_json(i.constData())); }, [this](const QJsonObject &r) {
            say(r["ok"].toBool() ? tr("The printer now uses its own copy: %1.").arg(QDir::toNativeSeparators(r["path"].toString())) : r["error"].toString(), !r["ok"].toBool());
            fetch();
        });
    }

    void prepare(const QString &tid)
    {
        pending.insert(tid);
        const QString name = nameOf(tweak(tid));
        say(tr("%1: working (this can take a few minutes)…").arg(name));
        const QByteArray i = id.toUtf8(), t = tid.toUtf8();
        async(this, [i, t] { return take(nvm_tweak_prepare_json(i.constData(), t.constData())); }, [this, tid, name](const QJsonObject &r) {
            pending.remove(tid);
            say(r["ok"].toBool() ? tr("%1: done%2.").arg(name, r["staged"].toBool() ? tr("; restart Klipper to keep it") : QString()) : r["error"].toString(), !r["ok"].toBool());
            fetch();
        });
        refreshItems();
    }

    void restartNow()
    {
        restarting = true;
        refreshItems();
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_tweaks_restart_json(i.constData())); }, [this](const QJsonObject &r) {
            restarting = false;
            say(!r["ok"].toBool() ? r["error"].toString()
                : r["ready"].toBool() ? tr("Klipper came back ready (%1 s).").arg(r["seconds"].toDouble())
                                      : tr("Klipper did not come back ready: %1 %2").arg(r["state"].toString(), r["message"].toString()),
                !r["ok"].toBool() || !r["ready"].toBool());
            fetch();
        });
    }

    QString id;
    QJsonObject tweaks, status, hw, kits;      // (hw, kits: nvm_hw_file_json's, the op "kits")
    QStringList shown;              // what the page lists, as it was built
    QHash<QString, Item> items;
    QSet<QString> open, pending;
    bool advanced = false, asking = false, restarting = false;
    QLabel *summary, *restartText, *said, *foot;
    QFrame *restartNote;
    QPushButton *restartButton;
    QVBoxLayout *groups;
    QTimer *timer;
};
