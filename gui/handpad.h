// "Carriage by hand", in the printer window's "At the printer" panel (a Creator 5): a person pushing
// the carriage while the X and Y motors are off, as the firmware's holder calibration asks
// (OpenCreator's EXTRUDER_POSITION_CALIBRATE: "Move the master carriage by hand to T1 ...").
// A top view of the holder side - the frame, each holder where it IS (the hardware), the heads in
// them, the carriage - which the carriage can be dragged in; an arrow pad (10, 1, 0.1 mm); one
// button a holder, "Push into holder N" (to its line, then in until it stops); "Let go"; each
// head's holder and grab switch as the firmware reads them; whether the motors are free.
// Every control is one `control` word (host/cli's help: hand=holderN, hand=X/Y, hand=off) and the
// view follows what the simulated machine's status says (printer.hand, .motors_free, .holders), so
// a hand given on the command line shows here too. The simulator refuses a hand while the motors
// hold (and says why: shown in the window's status bar), and lets go by itself when they come on.
#pragma once
#include "widgets.h"
#include <QPainter>
#include <QMouseEvent>
#include <functional>

class HandPad : public QWidget
{
    // the top view: X to the right, Y up (the printer seen from above, the front at the bottom)
    class Top : public QWidget
    {
    public:
        std::function<void(double, double)> dropped;    // the carriage let go of at (x, y), mm
        QJsonArray holders;                             // [{"x", "y", "holder", "grab"}]
        QJsonArray where;                               // each head: "dock" | "carriage" | "out"
        double x = 0, y = 0;                            // the carriage
        bool free = false;
        int tool = -1;                                  // the head on the carriage

        Top() { setMinimumSize(260, 230); setMouseTracking(true); }

    protected:
        // the part of the printer shown: the holders' side, with room before them
        QRectF world() const
        {
            double x1 = 0, y0 = 1e9, y1 = -1e9;
            for (const auto &v : holders) {
                const QJsonObject h = v.toObject();
                x1 = qMax(x1, h["x"].toDouble());
                y0 = qMin(y0, h["y"].toDouble());
                y1 = qMax(y1, h["y"].toDouble());
            }
            if (holders.isEmpty())
                return QRectF(0, 0, 300, 260);
            // (from far enough left to show the carriage: it is drawn wherever it is)
            const double left = qMin(x1 - 80, x - 40), top = qMin(y0 - 40, y - 30), bottom = qMax(y1 + 40, y + 30);
            return QRectF(left, top, x1 + 20 - left, bottom - top);
        }
        QPointF toScreen(double wx, double wy) const
        {
            const QRectF w = world(), r = QRectF(rect()).adjusted(8, 8, -8, -8);
            const double k = qMin(r.width() / w.width(), r.height() / w.height());
            return QPointF(r.left() + (wx - w.left()) * k, r.bottom() - (wy - w.top()) * k);
        }
        QPointF toWorld(QPointF p) const
        {
            const QRectF w = world(), r = QRectF(rect()).adjusted(8, 8, -8, -8);
            const double k = qMin(r.width() / w.width(), r.height() / w.height());
            return QPointF(w.left() + (p.x() - r.left()) / k, w.top() + (r.bottom() - p.y()) / k);
        }
        double scale() const { return QLineF(toScreen(0, 0), toScreen(1, 0)).length(); }

        void paintEvent(QPaintEvent *) override
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            const QPalette pal = palette();
            p.fillRect(rect(), pal.base());
            const double k = scale();
            // the frame at the right
            const QRectF w = world();
            p.setPen(QPen(pal.mid().color(), 2));
            p.drawLine(toScreen(w.right() - 4, w.top()), toScreen(w.right() - 4, w.bottom()));
            for (qsizetype i = 0; i < holders.size(); i++) {
                const QJsonObject h = holders[i].toObject();
                const double hx = h["x"].toDouble(), hy = h["y"].toDouble();
                // the holder (to the frame), and its head in it unless the head is on the carriage or taken away
                const QString at = where.at(i).toString();
                p.setPen(Qt::NoPen);
                p.setBrush(pal.mid());
                p.drawRect(QRectF(toScreen(hx + 6, hy + 8), toScreen(w.right() - 4, hy - 8)));
                if (at == "dock") {
                    p.setBrush(pal.button());
                    p.setPen(QPen(pal.text().color(), 1));
                    p.drawRect(QRectF(toScreen(hx, hy + 20), toScreen(hx + 14, hy - 20)));
                }
                // its two switches: holder, grab
                const QPointF lamp = toScreen(hx + 9, hy);
                for (int s = 0; s < 2; s++) {
                    const bool on = h[s ? "grab" : "holder"].toBool();
                    p.setPen(QPen(pal.text().color(), 1));
                    p.setBrush(on ? QColor(46, 160, 67) : pal.base().color());
                    p.drawEllipse(lamp + QPointF(0, (s ? 6 : -6)), 4, 4);
                }
                p.setPen(pal.text().color());
                p.drawText(toScreen(hx - 28, hy) + QPointF(0, 4), QStringLiteral("T%1").arg(i));
            }
            // the carriage: its face at x, a head on it reaching further
            const QPointF c = toScreen(x, y);
            p.setPen(QPen(pal.highlight().color(), 2));
            p.setBrush(QColor(pal.highlight().color().red(), pal.highlight().color().green(), pal.highlight().color().blue(), 60));
            p.drawRect(QRectF(c + QPointF(-30 * k, -15 * k), c + QPointF(0, 15 * k)));
            if (tool >= 0) {
                p.drawRect(QRectF(c + QPointF(0, -20 * k), c + QPointF(14 * k, 20 * k)));
                p.drawText(c + QPointF(2, 4), QStringLiteral("T%1").arg(tool));
            }
            if (dragging) {
                p.setPen(QPen(pal.highlight().color(), 1, Qt::DashLine));
                p.setBrush(Qt::NoBrush);
                p.drawLine(c, dragTo);
                p.drawRect(QRectF(dragTo + QPointF(-30 * k, -15 * k), dragTo + QPointF(0, 15 * k)));
            }
            p.setPen(pal.placeholderText().color());
            p.drawText(rect().adjusted(6, 4, -6, -4), Qt::AlignLeft | Qt::AlignTop, QStringLiteral("X %1  Y %2").arg(x, 0, 'f', 2).arg(y, 0, 'f', 2));
        }
        void mousePressEvent(QMouseEvent *e) override
        {
            if (!free || e->button() != Qt::LeftButton)
                return;
            dragging = true;
            dragTo = e->position();
            update();
        }
        void mouseMoveEvent(QMouseEvent *e) override
        {
            setCursor(free ? Qt::OpenHandCursor : Qt::ForbiddenCursor);
            if (dragging) {
                dragTo = e->position();
                update();
            }
        }
        void mouseReleaseEvent(QMouseEvent *e) override
        {
            if (!dragging)
                return;
            dragging = false;
            const QPointF at = toWorld(e->position());
            update();
            if (dropped)
                dropped(at.x(), at.y());
        }

    private:
        bool dragging = false;
        QPointF dragTo;
    };

public:
    HandPad(int holders, std::function<void(const QString &)> control, QWidget *parent = nullptr) : QWidget(parent), send(std::move(control))
    {
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);

        // what the firmware is waiting for a hand to do, when it says so (asked())
        hint = new QLabel;
        hint->setWordWrap(true);
        hint->setObjectName("handhint");
        hint->setStyleSheet("QLabel#handhint { border: 1px solid palette(highlight); border-radius: 4px; padding: 5px; }");
        hint->hide();
        outer->addWidget(hint);

        motors = new QLabel;
        motors->setWordWrap(true);
        outer->addWidget(motors);

        auto *row = new QHBoxLayout;
        top = new Top;
        top->setToolTip(tr("Top view of the tool holders, at their actual positions. With the X and Y motors off, drag the "
                           "carriage: it stops where the frame or a tool head would stop it. Each holder has two lights: "
                           "tool in holder (top) and tool touching the carriage (bottom)."));
        top->dropped = [this](double x, double y) { send(QStringLiteral("hand=%1/%2").arg(x, 0, 'f', 2).arg(y, 0, 'f', 2)); };
        row->addWidget(top, 1);

        auto *side = new QVBoxLayout;
        for (int n = 0; n < holders; n++) {
            auto *b = new QPushButton(tr("Push into holder T%1").arg(n));
            b->setToolTip(tr("Line the carriage up with holder T%1 and push it in until it stops against the tool").arg(n));
            connect(b, &QPushButton::clicked, this, [this, n] { send(QStringLiteral("hand=holder%1").arg(n)); });
            side->addWidget(b);
            pushes << b;
        }
        auto *pad = new QGridLayout;
        step = new QComboBox;
        step->addItems({"10", "1", "0.1"});
        step->setCurrentIndex(1);
        step->setToolTip(tr("Step size for the arrows (mm)"));
        const struct { const char *text; int dx, dy, r, c; } arrows[] = {{"↑", 0, 1, 0, 1}, {"←", -1, 0, 1, 0}, {"→", 1, 0, 1, 2}, {"↓", 0, -1, 2, 1}};
        for (const auto &a : arrows) {
            auto *b = new QToolButton;
            b->setText(QString::fromUtf8(a.text));
            b->setToolTip((a.dx > 0 ? tr("Push right (+X)") : a.dx < 0 ? tr("Push left (-X)") : a.dy > 0 ? tr("Push back (+Y)") : tr("Push forward (-Y)")));
            const int dx = a.dx, dy = a.dy;
            connect(b, &QToolButton::clicked, this, [this, dx, dy] {
                const double s = step->currentText().toDouble();
                send(QStringLiteral("hand=%1/%2").arg(top->x + dx * s, 0, 'f', 2).arg(top->y + dy * s, 0, 'f', 2));
            });
            pad->addWidget(b, a.r, a.c);
            arrowButtons << b;
        }
        pad->addWidget(step, 1, 1);
        side->addLayout(pad);
        letGo = new QPushButton(tr("Let go"));
        letGo->setToolTip(tr("Let go of the carriage. It stays where it is. This also happens by itself when the motors turn on."));
        connect(letGo, &QPushButton::clicked, this, [this] { send("hand=off"); });
        side->addWidget(letGo);
        side->addStretch(1);
        row->addLayout(side);
        outer->addLayout(row);
    }

    // the simulated machine's status ("printer"): the view follows it
    void sync(const QJsonObject &p)
    {
        const QJsonObject hand = p["hand"].toObject(), docks = p["docks"].toObject();
        const QJsonArray mf = p["motors_free"].toArray();
        free = mf.size() == 2 && mf[0].toBool() && mf[1].toBool();
        top->holders = p["holders"].toArray();
        top->where = docks["at"].toArray();
        top->tool = docks["tool"].toInt(-1);
        top->x = p["x"].toDouble();
        top->y = p["y"].toDouble();
        top->free = free;
        top->update();
        holding = hand["holding"].toBool();
        const QString state = hand["state"].toString();
        QString m = free ? tr("<b>X and Y motors off</b> - you can push the carriage.")
                         : tr("<b>X and Y motors on</b> - the carriage can't be pushed. The firmware turns them off with M18 or for its holder calibration.");
        if (holding)
            m += QStringLiteral(" ") + (state == "moving" ? tr("Pushing...")
                                         : state == "stopped" ? tr("Holding - something is in the way.")
                                                              : tr("Holding the carriage."));
        else if (hand["let_go"].toString() == "the motors came on")
            m += QStringLiteral(" ") + tr("Let go when the motors turned on.");
        motors->setText(m);
        for (auto *b : std::as_const(pushes))
            b->setEnabled(free);
        for (auto *b : std::as_const(arrowButtons))
            b->setEnabled(free);
        step->setEnabled(free);
        letGo->setEnabled(holding);
        showHint();
    }

    // What the firmware waits for a hand to do, as the core read it from the printer's console (the
    // job status's "asks", moonraker.rs c5_asks_of: {"step": "holder_hand" | "holder_release", "tool", "text"}).
    void asked(const QJsonObject &asks)
    {
        askStep = asks["step"].toString();
        askTool = asks["tool"].toInt(-1);
        showHint();
    }

    void forget() { asked(QJsonObject()); }

private:
    void showHint()
    {
        QString t;
        if (askStep == "holder_hand")
            t = tr("<b>The printer is waiting for you to push the carriage into holder T%1.</b> Click \"Push into holder T%1\" "
                   "or drag the carriage there.").arg(askTool);
        else if (askStep == "holder_release")
            t = tr("<b>T%1 found.</b> Let go now - the printer measures the holder in a few seconds. "
                   "(If you don't, the carriage is released when the motors turn on.)").arg(askTool);
        hint->setText(t);
        hint->setVisible(!t.isEmpty());
        for (qsizetype n = 0; n < pushes.size(); n++) {
            QFont f = pushes[n]->font();
            f.setBold(askStep == "holder_hand" && n == askTool);
            pushes[n]->setFont(f);
        }
        QFont f = letGo->font();
        f.setBold(askStep == "holder_release" && holding);
        letGo->setFont(f);
    }

    std::function<void(const QString &)> send;
    QLabel *hint, *motors;
    Top *top;
    QComboBox *step;
    QPushButton *letGo;
    QList<QPushButton *> pushes;
    QList<QToolButton *> arrowButtons;
    bool free = false, holding = false;
    QString askStep;
    int askTool = -1;
};
