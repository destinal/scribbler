// The Hardware page's "Tool holders" card (a Creator 5 on its hardware file): where each holder IS -
// hardware, which can be changed here (a bracket replaced or bumped) - beside where the firmware
// believes it is (printer.cfg's [creator5_toolchanger] tN_dock_x/y, or the printer's saved
// calibration over them), the difference and what a pickup there does on the simulated printer.
// The data is the hardware status's "holders" (host/core hw/netlist/holders.rs table()); a change
// is the op "holder" (holders.rs set(): in place, kept in the history, the firmware not told).
#pragma once
#include "widgets.h"
#include <functional>

inline QWidget *holderCard(const QJsonArray &holders, bool editable, std::function<void(int, double, double)> move)
{
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("shellCard"));
    auto *v = new QVBoxLayout(card);
    v->setContentsMargins(14, 8, 12, 8);
    v->setSpacing(6);
    auto *title = new QLabel(QObject::tr("<b>Tool holders</b> - actual position and where the firmware thinks they are"));
    title->setWordWrap(true);
    v->addWidget(title);
    auto *g = new QGridLayout;
    g->setHorizontalSpacing(12);
    const QString heads[] = {QObject::tr("Holder"), QObject::tr("Actual position (mm)"), QString(), QObject::tr("Firmware thinks"),
                             QObject::tr("Difference"), QObject::tr("At pickup")};
    for (int c = 0; c < 6; c++)
        g->addWidget(new QLabel(heads[c]), 0, c);
    int row = 1;
    for (const auto &r : holders) {
        const QJsonObject h = r.toObject();
        const int tool = h["tool"].toInt();
        g->addWidget(new QLabel(QStringLiteral("T%1").arg(tool)), row, 0);
        auto *xy = new QHBoxLayout;
        QDoubleSpinBox *box[2];
        for (int k = 0; k < 2; k++) {
            box[k] = new QDoubleSpinBox;
            box[k]->setRange(-50, 500);
            box[k]->setDecimals(3);
            box[k]->setSingleStep(0.1);
            box[k]->setPrefix(k ? QStringLiteral("Y ") : QStringLiteral("X "));
            box[k]->setValue(h["at"].toArray().at(k).toDouble());
            box[k]->setEnabled(editable);
            xy->addWidget(box[k]);
        }
        g->addLayout(xy, row, 1);
        auto *moveIt = new QPushButton(QObject::tr("Move"));
        moveIt->setToolTip(QObject::tr("Holder T%1 has moved (a bracket replaced or bumped). Saved in the hardware file's history. "
                                       "The firmware isn't told: it keeps using its old position until you run its holder "
                                       "calibration. Takes effect at the next start.").arg(tool));
        moveIt->setEnabled(editable);
        QObject::connect(moveIt, &QPushButton::clicked, moveIt, [move, tool, box] { move(tool, box[0]->value(), box[1]->value()); });
        g->addWidget(moveIt, row, 2);
        const QJsonArray b = h["believed"].toArray();
        auto *believed = new QLabel(b.isEmpty() ? QObject::tr("Unknown") : QStringLiteral("X %1  Y %2").arg(b[0].toDouble()).arg(b[1].toDouble()));
        believed->setToolTip(h["from"].toString());
        g->addWidget(believed, row, 3);
        const QJsonArray off = h["off"].toArray();
        g->addWidget(new QLabel(off.isEmpty() ? QString() : QStringLiteral("%1, %2").arg(off[0].toDouble(), 0, 'f', 3).arg(off[1].toDouble(), 0, 'f', 3)), row, 4);
        const QString will = h["will"].toString();
        auto *verdict = new QLabel(off.isEmpty() ? QString() : will.isEmpty() ? QObject::tr("OK") : QObject::tr("<b>Will miss</b>: %1").arg(will));
        verdict->setWordWrap(true);
        g->addWidget(verdict, row, 5);
        row++;
    }
    g->setColumnStretch(5, 1);
    v->addLayout(g);
    auto *about = new QLabel(QObject::tr("Holders are part of the frame. The firmware's numbers come from its last holder calibration "
                                         "(EXTRUDER_POSITION_CALIBRATE - use \"Carriage by hand\" in the printer window). If the two "
                                         "differ, the simulated printer behaves as a real one would."));
    about->setWordWrap(true);
    about->setEnabled(false);
    v->addWidget(about);
    return card;
}
