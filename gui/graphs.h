// The printer window's Graphs panel: the temperatures, and the printer's speed against a real
// one (100 %: its time runs as fast as real time), over the whole run. The temperatures are those
// the printer shows (shell::temp); where the thermistor's own differs (a firmware with a table of
// its own), that is a faint line beside it and in the words above. The last ten minutes are
// shown and followed; the bar under the graphs goes back, and the span can be the whole run.
// What happened is marked on both (the start, a print's start and end, a heater's new target,
// a USB stick put in).
#pragma once
#include "shell.h"
#include <cmath>

class RunGraphs : public QWidget
{
public:
    RunGraphs()
    {
        const shell::Look l = shell::look();
        nozzleColor = l.dark ? QColor(0xff, 0x9d, 0x6b) : QColor(0xd2, 0x52, 0x1c);
        bedColor = l.dark ? QColor(0x6b, 0xc6, 0xff) : QColor(0x1c, 0x74, 0xc4);
        chamberColor = l.soft;
        speedColor = l.dark ? QColor(0x7f, 0xe0, 0xa4) : QColor(0x1b, 0x8f, 0x4e);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(10, 8, 10, 8);
        v->setSpacing(4);
        // the two graphs one over the other, or side by side where the panel is low and wide (resizeEvent)
        pair = new QBoxLayout(QBoxLayout::TopToBottom);
        pair->setSpacing(8);
        auto *one = new QVBoxLayout, *two = new QVBoxLayout;
        one->setSpacing(4);
        two->setSpacing(4);
        tempWords = new QLabel;
        tempWords->setTextFormat(Qt::RichText);
        tempWords->setWordWrap(true);       // (with the thermistors' figures beside the printer's it may need two lines)
        one->addWidget(tempWords);
        temps = new Plot(this, false);
        one->addWidget(temps, 1);
        speedWords = new QLabel;
        speedWords->setTextFormat(Qt::RichText);
        two->addWidget(speedWords);
        speeds = new Plot(this, true);
        two->addWidget(speeds, 1);
        pair->addLayout(one, 3);
        pair->addLayout(two, 2);
        v->addLayout(pair, 1);
        auto *row = new QHBoxLayout;
        row->setSpacing(8);
        span = new QComboBox;
        span->addItem(tr("10 minutes"), 600);
        span->addItem(tr("1 hour"), 3600);
        span->addItem(tr("Whole run"), 0);
        span->setToolTip(tr("How much time the graphs show"));
        span->setAccessibleName(tr("Time shown"));
        row->addWidget(span);
        bar = new QScrollBar(Qt::Horizontal);
        bar->setToolTip(tr("Back through the run; at the right end the graphs follow the printer"));
        bar->setAccessibleName(tr("Time shown, back through the run"));
        row->addWidget(bar, 1);
        v->addLayout(row);
        connect(span, &QComboBox::currentIndexChanged, this, [this] { follow = true; place(); });
        connect(bar, &QScrollBar::valueChanged, this, [this](int at) {
            if (!placing)
                follow = at >= bar->maximum();
            temps->update();
            speeds->update();
        });
        words();
        place();
    }

    // one reading: at (seconds, this computer's clock); chamber: NaN where the printer has none;
    // speed: per cent of real time; ...At: the thermistors' where they differ from what the
    // printer shows (shell::Temp's "at"), else NaN
    // printer, computed: shell::Temp's "computed" (the printer's figures worked out from its configuration)
    void add(double at, double nozzle, double bed, double chamber, double speed,
             double nozzleAt = std::nan(""), double bedAt = std::nan(""), double chamberAt = std::nan(""), bool computed = false)
    {
        if (!rows.isEmpty() && at - rows.last().at < 0.9)
            return;     // (one a second is enough for a run of hours)
        rows.append({at, float(nozzle), float(bed), float(chamber), float(speed), float(nozzleAt), float(bedAt), float(chamberAt), computed});
        lowest = rows.size() == 1 ? speed : qMin(lowest, speed);
        words();
        place();
    }

    // something happened now
    void mark(const QString &what)
    {
        if (rows.isEmpty())
            return;
        if (!marks.isEmpty() && rows.last().at - marks.last().at < 3)     // (at the same moment: one mark, both said)
            marks.last().what += QStringLiteral(", ") + what;
        else
            marks.append({rows.last().at, what});
        temps->update();
        speeds->update();
    }

    void clear()
    {
        rows.clear();
        marks.clear();
        follow = true;
        words();
        place();
    }

    bool isEmpty() const { return rows.isEmpty(); }
    QSize sizeHint() const override { return {420, 230}; }
    QSize minimumSizeHint() const override { return {300, 170}; }

protected:
    void resizeEvent(QResizeEvent *) override
    {
        const bool beside = height() < 330 && width() > 420;
        pair->setDirection(beside ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        pair->setStretch(0, beside ? 1 : 3);
        pair->setStretch(1, beside ? 1 : 2);
    }

private:
    struct Row {
        double at;
        float nozzle, bed, chamber, speed;
        float nozzleAt, bedAt, chamberAt;       // at the thermistors, where they differ (NaN where not)
        bool computed;                          // the printer's figures worked out, not Klipper's
    };
    struct Mark {
        double at;
        QString what;
    };

    // the time shown: from, to
    QPair<double, double> shown() const
    {
        if (rows.isEmpty())
            return {0, 600};
        const double first = rows.first().at, last = rows.last().at;
        const int want = span->currentData().toInt();
        const double len = want ? want : qMax(60.0, last - first);
        const double from = want ? (follow ? qMax(first, last - len) : first + bar->value()) : first;
        return {from, from + len};
    }

    void place()
    {
        placing = true;
        const int want = span->currentData().toInt();
        const double all = rows.isEmpty() ? 0 : rows.last().at - rows.first().at;
        const int back = want ? qMax(0, int(std::ceil(all - want))) : 0;
        bar->setRange(0, back);
        bar->setPageStep(want ? want : 1);
        bar->setSingleStep(qMax(1, want / 20));
        bar->setEnabled(back > 0);
        if (follow)
            bar->setValue(back);
        placing = false;
        temps->update();
        speeds->update();
    }

    void words()
    {
        const shell::Look l = shell::look();
        auto part = [](const QColor &c, const QString &t) { return QStringLiteral("<span style=\"color: %1\">%2</span>").arg(c.name(), t.toHtmlEscaped()); };
        const QString gap = QStringLiteral("&nbsp;&nbsp;&nbsp;");
        QString t = QStringLiteral("<b>%1</b>").arg(tr("Temperature"));
        QString s = QStringLiteral("<b>%1</b>").arg(tr("Speed against a real printer"));
        if (!rows.isEmpty()) {
            const Row &r = rows.last();
            // (where the thermistor's differs: beside it)
            auto at = [&](float v) {
                return std::isnan(v) ? QString() : (r.computed ? tr(" (computed; %1 at the thermistor)") : tr(" (%1 at the thermistor)")).arg(double(v), 0, 'f', 1);
            };
            t += gap + part(nozzleColor, tr("Nozzle %1 °C").arg(r.nozzle, 0, 'f', 0) + at(r.nozzleAt))
                 + gap + part(bedColor, tr("Bed %1 °C").arg(r.bed, 0, 'f', 0) + at(r.bedAt));
            if (!std::isnan(r.chamber))
                t += gap + part(chamberColor, tr("Chamber %1 °C").arg(r.chamber, 0, 'f', 0) + at(r.chamberAt));
            s += gap + part(speedColor, tr("%1 % now").arg(r.speed, 0, 'f', 0)) + gap + part(l.soft, tr("lowest %1 %").arg(lowest, 0, 'f', 0));
        }
        tempWords->setText(t);
        speedWords->setText(s);
    }

    class Plot : public QWidget
    {
    public:
        Plot(RunGraphs *of, bool speed) : g(of), speed(speed)
        {
            setMinimumHeight(60);
            setMouseTracking(true);
            setAccessibleName(speed ? RunGraphs::tr("The printer's speed as a percentage of real time, over the run")
                                    : RunGraphs::tr("Nozzle, bed and chamber temperature over the run"));
        }

    protected:
        void paintEvent(QPaintEvent *) override
        {
            const shell::Look l = shell::look();
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            QFont f = font();
            f.setPixelSize(l.small());
            p.setFont(f);
            const QFontMetrics fm(f);
            const int left = fm.horizontalAdvance(QStringLiteral("000")) + 8, foot = fm.height() + 2;
            const QRectF r = QRectF(rect()).adjusted(left, 6, -2, -foot);
            p.setPen(Qt::NoPen);
            p.setBrush(l.dark ? shell::blend(l.window, Qt::black, 0.25) : shell::blend(l.window, Qt::white, 0.6));
            p.drawRoundedRect(r, 4, 4);
            const QPair<double, double> span = g->shown();
            const double from = span.first, to = span.second;      // (not a structured binding: a lambda below captures them, which C++17 does not allow)
            const auto &rows = g->rows;
            // the rows in the time shown
            qsizetype a = 0, b = rows.size();
            while (a < b && rows[a].at < from)
                a++;
            while (b > a && rows[b - 1].at > to)
                b--;
            double top = 100;
            if (!speed) {
                for (qsizetype i = a; i < b; i++)
                    for (float v : {rows[i].nozzle, rows[i].bed, rows[i].nozzleAt, rows[i].bedAt})
                        if (!std::isnan(v))
                            top = qMax(top, double(v));
                top = std::ceil((top + 10) / 50) * 50;
            } else {
                for (qsizetype i = a; i < b; i++)
                    top = qMax(top, double(rows[i].speed));
                top = std::ceil(top / 50) * 50;      // (above 100: a printer run faster than real time)
            }
            auto x = [&](double at) { return r.left() + (at - from) / (to - from) * r.width(); };
            auto y = [&](double v) { return r.bottom() - qBound(0.0, v, top) / top * (r.height() - 4) - 2; };
            // the scale
            double step = speed ? 50 : top > 200 ? 100 : 50;
            while ((r.height() - 4) * step / top < fm.height() && step < top)     // (no figure over another in a low graph)
                step *= 2;
            for (double v = 0; v <= top; v += step) {
                p.setPen(QPen(l.line, 1));
                if (v > 0)
                    p.drawLine(QPointF(r.left(), y(v)), QPointF(r.right(), y(v)));
                p.setPen(l.softer);
                p.drawText(QRectF(0, y(v) - 8, left - 5, 16), Qt::AlignRight | Qt::AlignVCenter, QString::number(v));
            }
            if (speed) {     // a real printer's speed
                p.setPen(QPen(l.softer, 1, Qt::DashLine));
                p.drawLine(QPointF(r.left(), y(100)), QPointF(r.right(), y(100)));
            }
            // what happened
            p.setClipRect(r.adjusted(0, -3, 0, 0));
            double taken[3] = {-1e9, -1e9, -1e9};      // (how far the words on each line reach)
            for (const Mark &m : g->marks) {
                if (m.at < from || m.at > to)
                    continue;
                p.setPen(QPen(l.softer, 1, Qt::DotLine));
                p.drawLine(QPointF(x(m.at), r.top()), QPointF(x(m.at), r.bottom()));
                if (!speed) {
                    // its words beside its line, a line lower where the one before is in the way
                    const QString t = fm.elidedText(m.what, Qt::ElideRight, int(qBound(160.0, r.width() * 0.4, 460.0)));     // (whole in the tool tip)
                    const double w = fm.horizontalAdvance(t) + 6;
                    const double at = qMin(x(m.at) + 3, r.right() - w);
                    int row = 0;
                    while (row < 2 && taken[row] > at)
                        row++;
                    if (taken[row] > at || r.top() + (row + 1) * fm.height() > r.bottom())
                        continue;       // (no room: it is in the tool tip)
                    taken[row] = at + w + 4;
                    p.setPen(l.soft);
                    p.drawText(QRectF(at, r.top() + 1 + row * fm.height(), w, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, t);
                }
            }
            // the lines: at most two points a pixel (the speed's lowest of each stretch: dips are what matters)
            auto line = [&](float Row::*field, const QColor &c, double width, bool least) {
                const qsizetype step = qMax<qsizetype>(1, (b - a) / qMax(1, int(r.width() * 2)));
                QPolygonF pts;
                for (qsizetype i = a; i < b; i += step) {
                    float v = rows[i].*field;
                    for (qsizetype k = i + 1; least && k < qMin(b, i + step); k++)
                        v = qMin(v, rows[k].*field);
                    if (!std::isnan(v))
                        pts << QPointF(x(rows[i].at), y(v));
                }
                p.setPen(QPen(c, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                if (pts.size() == 1)
                    p.drawPoint(pts[0]);
                else
                    p.drawPolyline(pts);
            };
            // the thermistors' where they differ: faint, broken where they agree
            auto faint = [&](float Row::*field, QColor c) {
                const qsizetype step = qMax<qsizetype>(1, (b - a) / qMax(1, int(r.width() * 2)));
                c.setAlphaF(0.4);
                p.setPen(QPen(c, 1.2, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
                QPolygonF pts;
                auto draw = [&] {
                    if (pts.size() > 1)
                        p.drawPolyline(pts);
                    pts.clear();
                };
                for (qsizetype i = a; i < b; i += step) {
                    const float v = rows[i].*field;
                    if (std::isnan(v))
                        draw();
                    else
                        pts << QPointF(x(rows[i].at), y(v));
                }
                draw();
            };
            if (speed) {
                line(&Row::speed, g->speedColor, 1.8, true);
            } else {
                faint(&Row::chamberAt, g->chamberColor);
                faint(&Row::bedAt, g->bedColor);
                faint(&Row::nozzleAt, g->nozzleColor);
                line(&Row::chamber, g->chamberColor, 1.4, false);
                line(&Row::bed, g->bedColor, 1.8, false);
                line(&Row::nozzle, g->nozzleColor, 1.8, false);
            }
            p.setClipping(false);
            if (!rows.isEmpty()) {      // the time of day under it
                p.setPen(l.softer);
                const QString fmt = to - from > 7200 ? QStringLiteral("HH:mm") : QStringLiteral("HH:mm:ss");
                const QString t0 = QDateTime::fromSecsSinceEpoch(qint64(from)).toString(fmt), t1 = QDateTime::fromSecsSinceEpoch(qint64(qMin(to, rows.last().at))).toString(fmt);
                const double end = qMax(x(qMin(to, rows.last().at)), r.left() + fm.horizontalAdvance(t1));
                if (end - fm.horizontalAdvance(t1) > r.left() + fm.horizontalAdvance(t0) + 12)     // (room for both)
                    p.drawText(QRectF(r.left(), r.bottom() + 1, r.width() / 2, foot), Qt::AlignLeft | Qt::AlignVCenter, t0);
                p.drawText(QRectF(end - 200, r.bottom() + 1, 200, foot), Qt::AlignRight | Qt::AlignVCenter, t1);
            }
            if (rows.isEmpty()) {
                p.setPen(l.softer);
                p.drawText(r, Qt::AlignCenter, RunGraphs::tr("Drawn while the printer runs"));
            }
        }

        // what happened near the mouse, and when
        void mouseMoveEvent(QMouseEvent *e) override
        {
            const auto [from, to] = g->shown();
            const int left = fontMetrics().horizontalAdvance(QStringLiteral("000")) + 8;
            const double at = from + (e->position().x() - left) / qMax(1, width() - left - 2) * (to - from);
            QStringList said;
            for (const Mark &m : g->marks)
                if (qAbs(m.at - at) < (to - from) / 60)
                    said << QStringLiteral("%1  %2").arg(QDateTime::fromSecsSinceEpoch(qint64(m.at)).toString(QStringLiteral("HH:mm:ss")), m.what);
            setToolTip(said.join('\n'));
        }

    private:
        RunGraphs *g;
        bool speed;
    };

    QVector<Row> rows;
    QVector<Mark> marks;
    double lowest = 100;
    bool follow = true, placing = false;
    QColor nozzleColor, bedColor, chamberColor, speedColor;
    QLabel *tempWords, *speedWords;
    Plot *temps, *speeds;
    QBoxLayout *pair;
    QComboBox *span;
    QScrollBar *bar;
};
