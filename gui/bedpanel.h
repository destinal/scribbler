// The printer window's Bed panel: the shape of the bed, set by hand - how far it is from flat,
// in millimetres - with a picture of the heights that makes. The firmware finds the shape the
// way it would on a real printer: by probing.
//
// A shape is a sum of terms, each a control word of the simulated machine with an amount
// (printer_boards.c, bed_surface(); the status' "bed_shape" reads them back): tilt, bow, twist,
// one corner, a bump or dent, waviness, and a bow that comes as the bed heats. The buttons put
// a usual amount of one term on top of what is there; only the sliders of terms that are not
// zero are shown. A term the status names that is not known here gets a slider all the same,
// under its own name, and is left out of the picture while it is dragged.
// Amounts: up to 0.5 mm is what a real bed shows; up to 1.5 mm is allowed and said to be exaggerated
// (the amount in amber, and a line that names it).
// The picture is the status' own 9 x 9 grid where it gives one; while a slider is held, and for
// two seconds after, it is worked out here from the same formulas.
#pragma once
#include "shell.h"
#include <cmath>

class BedPanel : public QScrollArea
{
public:
    std::function<void(const QString &)> control;      // the words go to the machine (nvm_control_json)

    BedPanel()
    {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        const shell::Look l = shell::look();
        auto *page = new QWidget;
        page->setStyleSheet(shell::sheet(l));
        auto *v = new QVBoxLayout(page);
        v->setContentsMargins(10, 8, 10, 8);
        v->setSpacing(8);
        // shapes at a touch: each puts its own term on (or takes it off again); they add up
        quick = new shell::ChipRow;
        quick->setToolTip(tr("Adds a typical amount of one shape to the current one; click again to remove it. Flat removes everything."));
        auto shape = [this](const QString &label, const QString &tip, std::function<void(bool)> go, bool checks = true) {
            auto *a = new QAction(label, this);
            a->setCheckable(checks);
            a->setToolTip(tip);
            connect(a, &QAction::triggered, this, go);
            return a;
        };
        flatAct = shape(tr("Flat"), tr("Removes the whole shape (bed=flat)"), [this](bool) { flat(); }, false);
        tiltAct = shape(tr("Tilted"), tr("Higher at the right and at the back"), [this](bool on) { set({{"tilt_x", on ? 0.3 : 0}, {"tilt_y", on ? 0.2 : 0}}); });
        bowlAct = shape(tr("Bowl"), tr("Lower in the middle"), [this](bool on) { set({{"bow", on ? -0.3 : 0}}); });
        domeAct = shape(tr("Dome"), tr("Higher in the middle"), [this](bool on) { set({{"bow", on ? 0.3 : 0}}); });
        twistAct = shape(tr("Twisted"), tr("Two opposite corners up, the other two down"), [this](bool on) { set({{"twist", on ? 0.3 : 0}}); });
        cornerAct = shape(tr("One corner high"), tr("Only one corner higher: you choose which"), [this](bool) { chooseCorner(); });
        bumpAct = shape(tr("Bump"), tr("A local bump, like debris under the plate; a negative amount is a dent"), [this](bool on) {
            // (a machine that was never told where has it at 0, 0 - the front left corner: the middle then)
            if (on && amount("bump_x") == 0 && amount("bump_y") == 0)
                set({{"bump", 0.25}, {"bump_x", qRound(bedW / 2)}, {"bump_y", qRound(bedD / 2)}});
            else
                set({{"bump", on ? 0.25 : 0}});
        });
        waveAct = shape(tr("Wavy"), tr("Waviness, like a magnetic sheet"), [this](bool on) { set({{"wave", on ? 0.15 : 0}}); });
        quick->setActions({flatAct, tiltAct, bowlAct, domeAct});
        v->addWidget(quick);
        // what the machine refused, whole (an amount beyond 1.5 mm, a width out of range)
        wrong = new QLabel;
        wrong->setWordWrap(true);
        wrong->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPalette wp = wrong->palette();
        wp.setColor(QPalette::WindowText, l.waitText);
        wrong->setPalette(wp);
        wrong->hide();
        v->addWidget(wrong);
        auto *row = new QHBoxLayout;
        row->setSpacing(12);
        map = new Map(this);
        row->addWidget(map, 0, Qt::AlignTop);
        auto *side = new QVBoxLayout;
        side->setSpacing(4);
        mainRows = grid();
        side->addLayout(mainRows);
        note = new QLabel;
        note->setWordWrap(true);
        QPalette np = note->palette();
        np.setColor(QPalette::WindowText, l.soft);
        note->setPalette(np);
        side->addWidget(note);
        over = new QLabel;
        over->setWordWrap(true);
        QPalette op = over->palette();
        op.setColor(QPalette::WindowText, l.waitText);
        over->setPalette(op);
        over->hide();
        side->addWidget(over);
        auto *links = new QHBoxLayout;
        links->setSpacing(16);
        allButton = new QPushButton;
        allButton->setProperty("shell", "link");
        allButton->setCursor(Qt::PointingHandCursor);
        connect(allButton, &QPushButton::clicked, this, [this] { showAll = !showAll; said(); });
        links->addWidget(allButton);
        moreButton = new QPushButton;
        moreButton->setProperty("shell", "link");
        moreButton->setCursor(Qt::PointingHandCursor);
        moreButton->setToolTip(tr("A bow that grows as the bed heats, and probe repeatability"));
        connect(moreButton, &QPushButton::clicked, this, [this] { moreOpen = !moreOpen; said(); });
        links->addWidget(moreButton);
        links->addStretch(1);
        side->addLayout(links);
        moreBox = new QWidget;
        auto *mv = new QVBoxLayout(moreBox);
        mv->setContentsMargins(0, 2, 0, 0);
        mv->setSpacing(4);
        moreRows = grid();
        mv->addLayout(moreRows);
        nowLabel = new QLabel;
        nowLabel->setPalette(np);
        mv->addWidget(nowLabel);
        side->addWidget(moreBox);
        side->addStretch(1);
        row->addLayout(side, 1);
        v->addLayout(row);
        auto *legend = new QLabel(tr("Orange is high, blue is low. An amount can be up to 1.5 mm. The printer finds the shape by probing."));
        legend->setWordWrap(true);
        QFont lf = legend->font();
        lf.setPixelSize(l.small());
        legend->setFont(lf);
        QPalette lp = legend->palette();
        lp.setColor(QPalette::WindowText, l.softer);
        legend->setPalette(lp);
        v->addWidget(legend);
        v->addStretch(1);
        setWidget(page);
        for (const Knob &k : knobs())
            addKnob(k);
        // (a slider let go of: its row folds away a moment later if it is at zero)
        fold = new QTimer(this);
        fold->setSingleShot(true);
        fold->setInterval(2200);
        connect(fold, &QTimer::timeout, this, [this] { said(); });
        said();
    }

    // the bed's size in mm (a bump's place is in millimetres)
    void setBed(double w, double d)
    {
        bedW = w > 0 ? w : 220;
        bedD = d > 0 ? d : 220;
        setting = true;
        if (rows.contains("bump_x")) {
            rows["bump_x"].slider->setRange(0, qRound(bedW));
            rows["bump_x"].slider->setValue(qRound(bedW / 2));
        }
        if (rows.contains("bump_y")) {
            rows["bump_y"].slider->setRange(0, qRound(bedD));
            rows["bump_y"].slider->setValue(qRound(bedD / 2));
        }
        setting = false;
    }

    // The shape as the machine has it (status "printer"."bed_shape"): the sliders follow, except
    // one that is held or was just moved here
    void sync(const QJsonObject &shape)
    {
        // (an emulator from before the further shapes names three terms: only those are offered then)
        const bool more = shape.contains("twist");
        if (more != further || !offered) {
            further = more;
            offered = true;
            QList<QAction *> acts = {flatAct, tiltAct, bowlAct, domeAct};
            if (further)
                acts << twistAct << cornerAct << bumpAct << waveAct;
            quick->setActions(acts);
        }
        for (const QString &key : shape.keys())
            if (!rows.contains(key) && shape[key].isDouble())
                addKnob({key, QStringLiteral("bed_") + key, QString(key).replace('_', ' '), QString(), -1.5, 1.5, 0.01, 2, 0, QString(), false, true, 0});
        const QJsonObject settings = shape["more"].toObject();
        // a bed with load cells under it: something can be put on it (the machine names "weight" only there)
        if (settings.contains("weight") && !rows.contains("weight")) {
            addKnob({QStringLiteral("weight"), QStringLiteral("bed_weight"), tr("Weight on the bed"),
                     tr("A known weight on the middle of the bed, for calibrating the load cells; 0 takes it off"), 0, 10000, 100, 0, 3, QString(), true, false, 0});
            moreButton->setToolTip(tr("A bow that grows as the bed heats, probe repeatability, and a weight on the bed"));
            if (settings["weight"].toDouble() > 0)
                moreOpen = true;
        }
        bool busy = false;
        setting = true;
        for (auto it = rows.begin(); it != rows.end(); ++it) {
            const bool held = it->slider->isSliderDown() || (it->moved.isValid() && it->moved.elapsed() < 2000);
            busy = busy || held;
            const QJsonValue v = it->knob.height ? shape[it.key()] : settings[it.key()];
            if (v.isDouble() && !held)
                it->slider->setValue(qRound(v.toDouble() / it->knob.step));
        }
        setting = false;
        const QJsonObject now = shape["now"].toObject();
        warmth = now["warmth"].toDouble();
        // (the bed's own temperature, at its thermistor, which the warm shape follows - not what the printer shows: shell::temp)
        nowLabel->setText(now.isEmpty() ? QString() : tr("Now: bed %1 °C at the thermistor, %2 % of the way to warm").arg(now["bed"].toDouble(), 0, 'f', 0).arg(warmth * 100, 0, 'f', 0));
        nowLabel->setVisible(!now.isEmpty());
        // the machine's own picture of it
        machineGrid.clear();
        const QJsonArray g = shape["grid"].toArray();
        if (g.size() == Map::N)
            for (const auto &line : g)
                for (const auto &z : line.toArray())
                    machineGrid << z.toDouble();
        if (machineGrid.size() != Map::N * Map::N)
            machineGrid.clear();
        if (!moreSeen) {        // (set already, by a script: said, not hidden)
            moreSeen = true;
            moreOpen = moreSet();
        }
        if (!busy)
            said();
    }

    // perfectly flat again: the whole shape away (the probe's noise is not part of the shape)
    void flat()
    {
        setting = true;
        for (auto it = rows.begin(); it != rows.end(); ++it)
            if (it->knob.height) {
                it->slider->setValue(0);
                it->moved.start();
            }
        setting = false;
        machineGrid.clear();
        said();
        if (!control)
            return;
        if (further) {
            control(QStringLiteral("bed=flat"));
        } else {
            QStringList words;
            for (auto it = rows.begin(); it != rows.end(); ++it)
                if (it->knob.height)
                    words << it->knob.word + QStringLiteral("=0");
            control(words.join(' '));
        }
    }

    // What the machine answered to words about the bed: a refusal is said whole and stays until
    // the next change is taken; the sliders go back to what the machine has
    void answered(const QString &error)
    {
        QString said = error;
        if (said.startsWith("control: "))
            said = said.mid(9);
        wrong->setText(error.isEmpty() ? QString() : tr("Not changed: %1").arg(said));
        wrong->setVisible(!error.isEmpty());
        if (error.isEmpty())
            return;
        for (auto it = rows.begin(); it != rows.end(); ++it)
            it->moved.invalidate();
    }

    QSize sizeHint() const override { return {420, 260}; }

private:
    struct Knob {
        QString key;        // in the status' bed_shape (a height) or its "more" (a setting)
        QString word;       // the control word
        QString label;
        QString tip;        // said in full where the label is short
        double lo, hi, step;
        int decimals;
        int unit;           // 0 mm, 1 times, 2 °C, 3 g
        QString of;         // a setting of this term: shown with it
        bool more;          // in the "more" area
        bool height = true; // an amount of height (its key is directly in bed_shape)
        double usual = 0;   // a setting's value before the machine said one
    };
    static QList<Knob> knobs()
    {
        auto h = [](const char *key, const QString &label, const QString &tip, bool more = false) {
            return Knob{QLatin1String(key), QStringLiteral("bed_") + QLatin1String(key), label, tip, -1.5, 1.5, 0.01, 2, 0, QString(), more, true, 0};
        };
        auto s = [](const char *key, const QString &label, const QString &tip, double lo, double hi, double step, int decimals, int unit, const char *of, bool more, double usual) {
            return Knob{QLatin1String(key), QStringLiteral("bed_") + QLatin1String(key), label, tip, lo, hi, step, decimals, unit, QLatin1String(of), more, false, usual};
        };
        return {
            h("tilt_x", tr("Higher at the right"), tr("Tilt: the right edge this much higher, the left as much lower")),
            h("tilt_y", tr("Higher at the back"), tr("Tilt: the back edge this much higher, the front as much lower")),
            h("bow", tr("Higher in the middle"), tr("A dome; negative values make a bowl")),
            h("twist", tr("Twist"), tr("Back right and front left corners up, the other two down")),
            h("corner_fl", tr("Front left corner"), tr("Only the front left corner higher")),
            h("corner_fr", tr("Front right corner"), tr("Only the front right corner higher")),
            h("corner_bl", tr("Back left corner"), tr("Only the back left corner higher")),
            h("corner_br", tr("Back right corner"), tr("Only the back right corner higher")),
            h("bump", tr("Bump"), tr("A local bump, like debris under the plate; negative values make a dent")),
            s("bump_x", tr("from the left"), tr("Bump position, measured from the bed's left edge"), 0, 220, 1, 0, 0, "bump", false, 110),
            s("bump_y", tr("from the front"), tr("Bump position, measured from the bed's front edge"), 0, 220, 1, 0, 0, "bump", false, 110),
            s("bump_width", tr("width"), tr("The bump's width at half its height"), 2, 200, 1, 0, 0, "bump", false, 30),
            h("wave", tr("Waviness"), tr("Up and down by this much each way, like a magnetic sheet")),
            s("wave_length", tr("crest to crest"), tr("The distance from one wave crest to the next"), 10, 300, 1, 0, 0, "wave", false, 60),
            h("warm_bow", tr("More bow when warm"), tr("A bow that grows as the bed heats: this much at the warm temperature"), true),
            s("warm_gain", tr("Growth when warm"), tr("Bow, twist and waviness are this many times as large when the bed is warm"), 0, 5, 0.1, 1, 1, "", true, 1),
            s("warm_temp", tr("Warm is reached at"), tr("The bed temperature that counts as warm"), 30, 150, 1, 0, 2, "", true, 60),
            s("noise", tr("Probe noise"), tr("Probe repeatability: a random error on each probe, this large on average"), 0, 0.5, 0.01, 2, 0, "", true, 0),
        };
    }
    // A slider that the wheel moves only once it was clicked or tabbed to: the wheel over the
    // view scrolls it, and changes no amount in passing
    class Slider : public QSlider
    {
    public:
        Slider() : QSlider(Qt::Horizontal) { setFocusPolicy(Qt::StrongFocus); }

    protected:
        void wheelEvent(QWheelEvent *e) override
        {
            if (hasFocus())
                QSlider::wheelEvent(e);
            else
                e->ignore();
        }
    };
    struct Row {
        Knob knob;
        QLabel *name;
        QSlider *slider;
        QLabel *value;
        QElapsedTimer moved;
    };

    // the rows of sliders: a line each - what, the slider, the amount - in columns
    static QGridLayout *grid()
    {
        auto *g = new QGridLayout;
        g->setContentsMargins(0, 0, 0, 0);
        g->setHorizontalSpacing(10);
        g->setVerticalSpacing(2);
        g->setColumnStretch(1, 4);
        // (a slider is at most so wide: what is over goes to the right of the amounts, not between the names and the sliders)
        g->addItem(new QSpacerItem(0, 0, QSizePolicy::Expanding, QSizePolicy::Minimum), 0, 3);
        g->setColumnStretch(3, 1);
        return g;
    }

    void addKnob(const Knob &k)
    {
        QGridLayout *g = k.more ? moreRows : mainRows;
        auto *s = new Slider;
        s->setRange(qRound(k.lo / k.step), qRound(k.hi / k.step));
        s->setSingleStep(k.height ? 5 : 1);
        s->setPageStep(10);
        s->setValue(qRound(k.usual / k.step));
        s->setMinimumWidth(70);
        s->setMaximumWidth(380);
        s->setAccessibleName(k.tip.isEmpty() ? k.label : k.tip);
        const QString tip = tr("%1 (%2)").arg(k.tip.isEmpty() ? k.label : k.tip, k.word);
        s->setToolTip(tip);
        auto *value = new QLabel;
        value->setMinimumWidth(value->fontMetrics().horizontalAdvance(QStringLiteral("-0.00 mm")));
        auto *name = new QLabel(k.label);
        name->setToolTip(tip);
        if (!k.of.isEmpty()) {     // (a term's own setting: smaller, set in under it)
            QFont f = name->font();
            f.setPixelSize(shell::look().small());
            name->setFont(f);
            name->setIndent(14);
        }
        const int line = g->rowCount();
        g->addWidget(name, line, 0);
        g->addWidget(s, line, 1);
        g->addWidget(value, line, 2);
        // (the two areas' columns in line)
        nameWidth = qMax(nameWidth, name->sizeHint().width());
        mainRows->setColumnMinimumWidth(0, nameWidth);
        moreRows->setColumnMinimumWidth(0, nameWidth);
        mainRows->setColumnMinimumWidth(2, value->minimumWidth());
        moreRows->setColumnMinimumWidth(2, value->minimumWidth());
        rows.insert(k.key, {k, name, s, value, QElapsedTimer()});
        order << k.key;
        const QString key = k.key;
        connect(s, &QSlider::valueChanged, this, [this, key](int v) {
            if (setting)
                return;
            Row &r = rows[key];
            r.moved.start();
            fold->start();
            said();
            if (control)
                control(QStringLiteral("%1=%2").arg(r.knob.word).arg(v * r.knob.step));
        });
        connect(s, &QSlider::sliderReleased, this, [this] { fold->start(); });
    }

    double amount(const QString &key) const
    {
        const auto it = rows.constFind(key);
        return it == rows.constEnd() ? 0 : it->slider->value() * it->knob.step;
    }

    // several amounts at once, as one message to the machine
    void set(const QList<QPair<QString, double>> &to)
    {
        QStringList words;
        setting = true;
        for (const auto &t : to) {
            const auto it = rows.find(t.first);
            if (it == rows.end())
                continue;
            it->slider->setValue(qRound(t.second / it->knob.step));
            it->moved.start();
            words << QStringLiteral("%1=%2").arg(it->knob.word).arg(t.second);
        }
        setting = false;
        fold->start();
        said();
        if (control && !words.isEmpty())
            control(words.join(' '));
    }

    // "One corner high": which of the four (the other three go to zero), or none
    void chooseCorner()
    {
        const QPair<QString, QString> corners[] = {{"corner_bl", tr("Back left")}, {"corner_br", tr("Back right")}, {"corner_fl", tr("Front left")}, {"corner_fr", tr("Front right")}};
        QMenu m(this);
        for (const auto &c : corners) {
            QAction *a = m.addAction(c.second);
            a->setCheckable(true);
            a->setChecked(amount(c.first) != 0);
            a->setData(c.first);
        }
        m.addSeparator();
        QAction *none = m.addAction(tr("No corner"));
        QAction *got = m.exec(QCursor::pos());
        if (got) {
            QList<QPair<QString, double>> to;
            for (const auto &c : corners)
                to << qMakePair(c.first, got != none && got->data().toString() == c.first ? (amount(c.first) != 0 ? amount(c.first) : 0.3) : 0.0);
            set(to);
        }
        said();     // (the button's tick is what the bed has, whatever was clicked)
    }

    bool moreSet() const
    {
        const double gain = amount("warm_gain");
        return amount("warm_bow") != 0 || amount("noise") != 0 || amount("weight") > 0 || (gain != 0 && qAbs(gain - 1) > 1e-6);
    }

    // The height the terms give at u, v from -1 (left, front) to 1, by the machine's formulas
    double heightAt(double u, double v) const
    {
        const double gain = amount("warm_gain");
        const double grown = gain != 0 && qAbs(gain - 1) > 1e-6 ? 1 + (gain - 1) * warmth : 1;
        const double round = 1 - (u * u + v * v) / 2;
        const double x = (u + 1) / 2 * bedW, y = (v + 1) / 2 * bedD;
        double z = amount("tilt_x") * u + amount("tilt_y") * v + amount("bow") * grown * round + amount("twist") * grown * u * v
                   + amount("corner_fl") * (1 - u) * (1 - v) / 4 + amount("corner_fr") * (1 + u) * (1 - v) / 4
                   + amount("corner_bl") * (1 - u) * (1 + v) / 4 + amount("corner_br") * (1 + u) * (1 + v) / 4
                   + amount("warm_bow") * warmth * round;
        if (const double a = amount("bump")) {
            const double w = amount("bump_width") > 0 ? amount("bump_width") : 30, dx = x - amount("bump_x"), dy = y - amount("bump_y");
            z += a * std::exp(-4 * 0.6931471805599453 * (dx * dx + dy * dy) / (w * w));
        }
        if (const double a = amount("wave")) {
            const double len = amount("wave_length") > 0 ? amount("wave_length") : 60;
            const double turn = 2 * 3.141592653589793;
            z += a * grown * std::sin(turn * x / len) * std::sin(turn * y / len);
        }
        return z;
    }

    // a slider is held, or was moved a moment ago: the picture is worked out here
    bool live() const
    {
        for (const Row &r : rows)
            if (r.slider->isSliderDown() || (r.moved.isValid() && r.moved.elapsed() < 2000))
                return true;
        return false;
    }

    // the picture's height at column i, line j (the back at the top)
    double shownAt(int i, int j) const
    {
        if (!machineGrid.isEmpty() && !live())
            return machineGrid[(Map::N - 1 - j) * Map::N + i];
        return heightAt(i * 2.0 / (Map::N - 1) - 1, 1 - j * 2.0 / (Map::N - 1));
    }

    static QString figure(const Knob &k, double v)
    {
        if (k.unit == 3)
            return tr("%1 g").arg(v, 0, 'f', k.decimals);
        return k.unit == 1 ? tr("%1 times").arg(v, 0, 'f', k.decimals) : k.unit == 2 ? tr("%1 °C").arg(v, 0, 'f', k.decimals) : tr("%1 mm").arg(v, 0, 'f', k.decimals);
    }

    // the amounts in words, which rows are shown, the buttons' ticks, and the picture
    void said()
    {
        const shell::Look l = shell::look();
        bool any = false, undrawn = false;
        int folded = 0;
        QStringList tooMuch;        // the amounts beyond what a real bed shows
        static const QSet<QString> drawn = {"tilt_x", "tilt_y", "bow", "twist", "corner_fl", "corner_fr", "corner_bl", "corner_br", "bump", "wave", "warm_bow"};
        for (const QString &key : std::as_const(order)) {
            Row &r = rows[key];
            const double a = r.slider->value() * r.knob.step;
            const bool held = r.slider->isSliderDown() || (r.moved.isValid() && r.moved.elapsed() < 2000);
            bool amber = false;
            QString t = figure(r.knob, a);
            if (r.knob.height) {
                amber = qAbs(a) > 0.5;
                if (amber)
                    tooMuch << r.knob.label;
                any = any || a != 0;
                undrawn = undrawn || (a != 0 && !drawn.contains(key));
            } else if (key == "noise") {
                amber = a > 0;      // (a deviation from the machine as it is: said)
                t = a > 0 ? tr("on, %1 mm").arg(a, 0, 'f', 2) : tr("off");
            } else if (key == "warm_gain") {
                t = a == 0 || qAbs(a - 1) < 1e-6 ? tr("off") : t;
            } else if (key == "weight") {
                amber = a > 0;      // (something left on the bed: said)
                t = a > 0 ? t : tr("none");
            }
            r.value->setText(t);
            QPalette p = r.value->palette();
            p.setColor(QPalette::WindowText, amber ? l.waitText : l.text);
            r.value->setPalette(p);
            // which rows there are: a term that is not zero (or all of them), a term's settings with it
            bool show = true;
            if (!r.knob.more) {
                if (!r.knob.of.isEmpty()) {
                    show = further && amount(r.knob.of) != 0;
                } else {
                    // (of this machine: the first three always, the further ones where it knows them, and any it names itself)
                    const bool mine = further || key == "tilt_x" || key == "tilt_y" || key == "bow" || !isKnown(key);
                    show = mine && (a != 0 || held || showAll);
                    folded += mine && !show;
                }
            }
            r.name->setVisible(show);
            r.slider->setVisible(show);
            r.value->setVisible(show);
        }
        tiltAct->setChecked(amount("tilt_x") != 0 || amount("tilt_y") != 0);
        bowlAct->setChecked(amount("bow") < 0);
        domeAct->setChecked(amount("bow") > 0);
        twistAct->setChecked(amount("twist") != 0);
        cornerAct->setChecked(amount("corner_fl") != 0 || amount("corner_fr") != 0 || amount("corner_bl") != 0 || amount("corner_br") != 0);
        bumpAct->setChecked(amount("bump") != 0);
        waveAct->setChecked(amount("wave") != 0);
        double hi = 0, lo = 0;
        for (int j = 0; j < Map::N; j++)
            for (int i = 0; i < Map::N; i++) {
                hi = qMax(hi, shownAt(i, j));
                lo = qMin(lo, shownAt(i, j));
            }
        QString t = !any ? tr("Perfectly flat.") : tr("Highest %1 mm, lowest %2 mm.").arg(QStringLiteral("%1%2").arg(hi > 0 ? "+" : "").arg(hi, 0, 'f', 2)).arg(lo, 0, 'f', 2);
        if (undrawn && (machineGrid.isEmpty() || live()))
            t += ' ' + tr("Part of the shape is not shown in the picture yet.");
        note->setText(t);
        over->setText(tr("Exaggerated: %1. More than 0.5 mm is beyond what a real bed shows.").arg(tooMuch.join(QStringLiteral(", "))));
        over->setVisible(!tooMuch.isEmpty());
        allButton->setText(showAll ? tr("Only those in use") : tr("All sliders"));
        allButton->setVisible(showAll || folded > 0);
        QStringList on;
        if (amount("warm_bow") != 0 || (amount("warm_gain") != 0 && qAbs(amount("warm_gain") - 1) > 1e-6))
            on << tr("grows with heat");
        if (amount("noise") > 0)
            on << tr("probe noise on");
        if (amount("weight") > 0)
            on << tr("%1 g on the bed").arg(amount("weight"), 0, 'f', 0);
        moreButton->setText((moreOpen ? tr("Less") : tr("More")) + (on.isEmpty() ? QString() : QStringLiteral(" · ") + on.join(QStringLiteral(" · "))));
        moreButton->setStyleSheet(on.isEmpty() ? QString() : QStringLiteral("QPushButton { color: %1; }").arg(l.waitText.name()));
        moreButton->setVisible(further);
        moreBox->setVisible(further && moreOpen);
        map->update();
    }

    static bool isKnown(const QString &key)
    {
        for (const Knob &k : knobs())
            if (k.key == key)
                return true;
        return false;
    }

    // the bed from above, the back at the top: a square for each place, coloured by its height
    class Map : public QWidget
    {
    public:
        enum { N = 9 };
        explicit Map(BedPanel *of) : bed(of)
        {
            setFixedSize(N * 17 + 2, N * 17 + 2);
            setAccessibleName(BedPanel::tr("Height map of the bed as set"));
            setToolTip(BedPanel::tr("The bed seen from above, back edge at the top"));
        }

    protected:
        void paintEvent(QPaintEvent *) override
        {
            const shell::Look l = shell::look();
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            const QColor flat = shell::blend(l.window, l.text, 0.16), high(0xf0, 0x8a, 0x3c), low(0x3a, 0x8f, 0xe8);
            for (int j = 0; j < N; j++)
                for (int i = 0; i < N; i++) {
                    const double t = qBound(-1.0, bed->shownAt(i, j) / 0.5, 1.0);      // (full colour at half a millimetre)
                    p.setBrush(shell::blend(flat, t >= 0 ? high : low, qAbs(t)));
                    p.drawRoundedRect(QRectF(1 + i * 17, 1 + j * 17, 15, 15), 3, 3);
                }
        }

    private:
        BedPanel *bed;
    };

    shell::ChipRow *quick;
    QAction *flatAct, *tiltAct, *bowlAct, *domeAct, *twistAct, *cornerAct, *bumpAct, *waveAct;
    QGridLayout *mainRows, *moreRows;
    QWidget *moreBox;
    QPushButton *allButton, *moreButton;
    QLabel *note, *over, *nowLabel, *wrong;
    Map *map;
    QTimer *fold;
    QHash<QString, Row> rows;
    QStringList order;                  // the rows' keys as they stand
    QVector<double> machineGrid;        // the status' grid: 9 lines from the front, each from the left; empty: none
    double bedW = 220, bedD = 220, warmth = 0;
    bool setting = false, showAll = false, moreOpen = false, moreSeen = false;
    int nameWidth = 0;
    bool further = false;               // the machine knows the shapes beyond tilt and bow
    bool offered = false;
};
