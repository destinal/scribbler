// The printer window's Bed panel: the shape of the bed, set by hand - how far it is from flat,
// in millimetres - with a picture of the heights that makes. The firmware finds the shape the
// way it would on a real printer: by probing.
//
// A shape is a sum of terms, each a control word of the simulated machine with an amount. The
// three there are (bed_tilt_x, bed_tilt_y, bed_bow) are in terms() with the height each gives;
// a further one is a line there. A term the printer's status names ("bed_shape") that is not in
// the list yet gets a slider all the same, under its own name, and is left out of the picture.
// Amounts: up to 0.5 mm is what a real bed shows; up to 1.5 mm is allowed and said to be exaggerated.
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
        // shapes at a touch
        auto *quick = new QHBoxLayout;
        quick->setSpacing(6);
        const struct {
            QString label;
            double x, y, bow;
        } shapes[] = {{tr("Flat"), 0, 0, 0}, {tr("Tilted"), 0.3, 0.2, 0}, {tr("Bowl"), 0, 0, -0.3}, {tr("Dome"), 0, 0, 0.3}};
        for (const auto &s : shapes) {
            auto *b = new QToolButton;
            b->setText(s.label);
            b->setProperty("shell", "chip");
            const double x = s.x, y = s.y, bow = s.bow;
            connect(b, &QToolButton::clicked, this, [this, x, y, bow] { set({{QStringLiteral("tilt_x"), x}, {QStringLiteral("tilt_y"), y}, {QStringLiteral("bow"), bow}}); });
            quick->addWidget(b);
        }
        quick->addStretch(1);
        v->addLayout(quick);
        auto *row = new QHBoxLayout;
        row->setSpacing(12);
        map = new Map(this);
        row->addWidget(map, 0, Qt::AlignTop);
        auto *side = new QVBoxLayout;
        side->setSpacing(6);
        grid = new QGridLayout;
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(4);
        side->addLayout(grid);
        note = new QLabel;
        note->setWordWrap(true);
        QPalette np = note->palette();
        np.setColor(QPalette::WindowText, l.soft);
        note->setPalette(np);
        side->addWidget(note);
        side->addStretch(1);
        row->addLayout(side, 1);
        v->addLayout(row);
        auto *legend = new QLabel(tr("Orange is high, blue is low. Above 0.5 mm is more than a real bed shows. The printer finds the shape by probing."));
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
        for (const Term &t : terms())
            addTerm(t);
        said();
    }

    // The shape as the machine has it (status "printer"."bed_shape"): the sliders follow, except
    // one that is held or was just moved here
    void sync(const QJsonObject &shape)
    {
        for (const QString &key : shape.keys())
            if (!rows.contains(key) && shape[key].isDouble())
                addTerm({key, QStringLiteral("bed_") + key, QString(key).replace('_', ' '), nullptr});
        setting = true;
        for (auto it = rows.begin(); it != rows.end(); ++it)
            if (shape.contains(it.key()) && !it->slider->isSliderDown() && (!it->moved.isValid() || it->moved.elapsed() > 2000))
                it->slider->setValue(qRound(shape[it.key()].toDouble() * 100));
        setting = false;
    }

    void flat()
    {
        QHash<QString, double> zero;
        for (auto it = rows.begin(); it != rows.end(); ++it)
            zero.insert(it.key(), 0);
        set(zero);
    }

    QSize sizeHint() const override { return {400, 250}; }

private:
    struct Term {
        QString key;        // in the status' bed_shape
        QString word;       // the control word
        QString label;
        std::function<double(double, double)> height;   // per mm of amount, at u, v from -1 (left, front) to 1; none: not drawn
    };
    static QList<Term> terms()
    {
        return {
            {QStringLiteral("tilt_x"), QStringLiteral("bed_tilt_x"), tr("Higher at the right"), [](double u, double) { return u; }},
            {QStringLiteral("tilt_y"), QStringLiteral("bed_tilt_y"), tr("Higher at the back"), [](double, double v) { return v; }},
            {QStringLiteral("bow"), QStringLiteral("bed_bow"), tr("Higher in the middle"), [](double u, double v) { return 1 - (u * u + v * v) / 2; }},
        };
    }
    struct Row {
        Term term;
        QSlider *slider;
        QLabel *value;
        QElapsedTimer moved;
    };

    void addTerm(const Term &t)
    {
        const int at = grid->rowCount();
        auto *s = new QSlider(Qt::Horizontal);
        s->setRange(-150, 150);
        s->setSingleStep(5);
        s->setPageStep(10);
        s->setAccessibleName(t.label);
        s->setToolTip(tr("%1, in mm (%2)").arg(t.label, t.word));
        auto *value = new QLabel;
        value->setMinimumWidth(value->fontMetrics().horizontalAdvance(tr("%1 mm, exaggerated").arg(QStringLiteral("-0.00"))));
        grid->addWidget(new QLabel(t.label), at, 0, 1, 2);
        grid->addWidget(s, at + 1, 0);
        grid->addWidget(value, at + 1, 1);
        grid->setColumnStretch(0, 1);
        rows.insert(t.key, {t, s, value, QElapsedTimer()});
        const QString key = t.key;
        connect(s, &QSlider::valueChanged, this, [this, key](int v) {
            said();
            if (setting)
                return;
            rows[key].moved.start();
            if (control)
                control(QStringLiteral("%1=%2").arg(rows[key].term.word).arg(v / 100.0));
        });
    }

    // several amounts at once, as one message to the machine
    void set(const QHash<QString, double> &to)
    {
        QStringList words;
        setting = true;
        for (auto it = rows.begin(); it != rows.end(); ++it) {
            if (!to.contains(it.key()))
                continue;
            it->slider->setValue(qRound(to[it.key()] * 100));
            it->moved.start();
            words << QStringLiteral("%1=%2").arg(it->term.word).arg(to[it.key()]);
        }
        setting = false;
        said();
        if (control && !words.isEmpty())
            control(words.join(' '));
    }

    double heightAt(double u, double v) const
    {
        double z = 0;
        for (const Row &r : rows)
            if (r.term.height)
                z += r.slider->value() / 100.0 * r.term.height(u, v);
        return z;
    }

    // the amounts in words, and the picture
    void said()
    {
        const shell::Look l = shell::look();
        bool any = false, undrawn = false;
        for (Row &r : rows) {
            const double mm = r.slider->value() / 100.0;
            const bool much = qAbs(mm) > 0.5;
            r.value->setText(much ? tr("%1 mm, exaggerated").arg(mm, 0, 'f', 2) : tr("%1 mm").arg(mm, 0, 'f', 2));
            QPalette p = r.value->palette();
            p.setColor(QPalette::WindowText, much ? l.waitText : l.text);
            r.value->setPalette(p);
            any = any || r.slider->value();
            undrawn = undrawn || (r.slider->value() && !r.term.height);
        }
        double hi = 0, lo = 0;
        for (int j = 0; j < Map::N; j++)
            for (int i = 0; i < Map::N; i++) {
                const double z = heightAt(i * 2.0 / (Map::N - 1) - 1, 1 - j * 2.0 / (Map::N - 1));
                hi = qMax(hi, z);
                lo = qMin(lo, z);
            }
        QString t = !any ? tr("Perfectly flat.") : tr("Highest %1 mm, lowest %2 mm.").arg(QStringLiteral("%1%2").arg(hi > 0 ? "+" : "").arg(hi, 0, 'f', 2)).arg(lo, 0, 'f', 2);
        if (undrawn)
            t += ' ' + tr("Part of the shape is not in the picture yet.");
        note->setText(t);
        map->update();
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
            setToolTip(BedPanel::tr("The bed from above, its back at the top"));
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
                    const double z = bed->heightAt(i * 2.0 / (N - 1) - 1, 1 - j * 2.0 / (N - 1));
                    const double t = qBound(-1.0, z / 0.5, 1.0);      // (full colour at half a millimetre)
                    p.setBrush(shell::blend(flat, t >= 0 ? high : low, qAbs(t)));
                    p.drawRoundedRect(QRectF(1 + i * 17, 1 + j * 17, 15, 15), 3, 3);
                }
        }

    private:
        BedPanel *bed;
    };

    QGridLayout *grid;
    QLabel *note;
    Map *map;
    QHash<QString, Row> rows;
    bool setting = false;
};
