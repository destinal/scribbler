// "Look closely", under the printer window's machine view (the Snapmaker U1): what a person sees
// bending down to a dock while the carriage is near it - as the screen's "Toolhead Attach/Detach
// Coordinate Adjustment" asks (MOVE_TO_PARK_CALIBRATION_POINT brings the carriage 12 mm before the
// dock; the person moves X until the carriage's locating pin is under the head's socket). Seen from
// the front: the head's socket over the carriage's pin, green when they are in line well enough
// for the carriage to go in (within 1 mm: the simulator's DOCK_ALIGN_MM), red when not, and the
// offset in mm. With a head on the carriage, its side pin against the dock's bracket slot (the
// wiki's check of Y). The real procedure depends on this look; nothing here moves anything.
#pragma once
#include "widgets.h"
#include <QPainter>

class LookClosely : public QWidget
{
public:
    LookClosely() { setMinimumHeight(110); hide(); }

    // the simulated machine's status ("printer"): shown while the carriage is within NEAR_MM of a dock
    void sync(const QJsonObject &p)
    {
        const QJsonObject d = p["docks"].toObject();
        const QJsonArray xs = d["x"].toArray(), latch = d["latch"].toArray();     // latch: [[travel, retract], ...]
        if (p.contains("hand") || xs.isEmpty()) {      // (the Creator 5's holders: "Carriage by hand" shows them)
            setVisible(false);
            return;
        }
        x = p["x"].toDouble();
        y = p["y"].toDouble();
        dockY = d["y"].toDouble();
        tool = d["tool"].toInt(-1);
        dock = -1;
        double best = 1e9;
        for (qsizetype i = 0; i < xs.size(); i++) {
            // empty: the carriage goes in at the dock's X; with this dock's head: at the X it latched at, less its retract
            const QJsonArray lr = latch.at(i).toArray();
            const double l = lr.at(0).toDouble(), want = xs[i].toDouble() + (tool == i ? l - std::copysign(lr.at(1).toDouble(), l) : 0);
            if (std::abs(x - want) < best) {
                best = std::abs(x - want);
                dock = int(i);
                wantX = want;
            }
        }
        const bool nearby = dock >= 0 && best <= NEAR_MM + 10 && y >= dockY - NEAR_MM - 12;
        setVisible(nearby);
        if (nearby)
            update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QPalette pal = palette();
        p.fillRect(rect(), pal.base());
        const double off = x - wantX, k = 14;          // 14 pixels a millimetre
        const bool inLine = std::abs(off) <= 1.0;
        const QColor good(46, 160, 67), bad(207, 34, 46), c = inLine ? good : bad;
        const QPointF mid(width() / 3.0, height() / 2.0);
        // the head's socket (fixed) and the carriage's locating pin under it, off by `off`
        p.setPen(QPen(pal.text().color(), 1.5));
        p.setBrush(pal.button());
        p.drawRect(QRectF(mid.x() - 40, mid.y() - 44, 80, 30));
        p.setBrush(pal.base());
        p.drawRect(QRectF(mid.x() - 6, mid.y() - 20, 12, 8));          // the socket
        const double px = mid.x() + qBound(-40.0, off * k, 40.0);
        p.setPen(QPen(c, 2));
        p.setBrush(c);
        p.drawRect(QRectF(px - 5, mid.y() - 8, 10, 22));                // the pin, on the carriage
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(px - 40, mid.y() + 14, 80, 20));              // the carriage
        p.setPen(pal.text().color());
        QFont f = p.font();
        f.setBold(true);
        p.setFont(f);
        const QString what = tool >= 0 && tool == dock ? tr("Head %1 going into its dock").arg(dock + 1) : tr("Dock %1, front view").arg(dock + 1);
        p.drawText(QRectF(width() * 2 / 3.0 - 30, 6, width() / 3.0 + 24, 20), Qt::AlignLeft, tr("Look closely"));
        f.setBold(false);
        p.setFont(f);
        QStringList lines{what,
                          inLine ? tr("Pin lines up with the socket (%1 mm off)").arg(off, 0, 'f', 2)
                                 : tr("Pin is %1 mm %2 of the socket - the carriage would hit the head").arg(std::abs(off), 0, 'f', 2).arg(off > 0 ? tr("right") : tr("left"))};
        if (tool >= 0 && tool == dock)
            lines << tr("Side pin %1 mm %2 the bracket slot").arg(std::abs(y - dockY), 0, 'f', 2).arg(y < dockY ? tr("before") : tr("in"));
        p.drawText(QRectF(width() * 2 / 3.0 - 30, 28, width() / 3.0 + 24, height() - 30), Qt::AlignLeft | Qt::TextWordWrap, lines.join("\n"));
    }

private:
    static constexpr double NEAR_MM = 15;
    double x = 0, y = 0, dockY = 0, wantX = 0;
    int tool = -1, dock = -1;
};
