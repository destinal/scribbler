// What the Settings page and a start say of a printer's hardware file (settings.h, main.cpp): the CFS
// settings, which change the kit's parts (cfs_kit, cfs, cfs_emulation edit the file on such a printer),
// the networks its network parts allow, and a start refused because the network chosen has no part.
#pragma once
#include "hwbits.h"

namespace hwk {

// The K1 CFS kit on a printer on its hardware file: whether it can have it, has it, its parts and boxes
struct CfsState {
    bool applies = false, fitted = false;
    QString kit, run;           // run: "model", "emulated", or "mixed"
    QStringList parts, names, boxes;
};

inline CfsState cfsState(const QJsonObject &hw, const QJsonObject &kits)
{
    CfsState s;
    if (!hw["adopted"].toBool())
        return s;
    s.kit = QStringLiteral("creality/k1-cfs-kit");
    for (const auto &x : kits["kits"].toArray())
        if (x.toObject()["id"].toString() == s.kit)
            s.applies = x.toObject()["fits"].toBool() || x.toObject()["fitted"].toBool();
    View v;
    v.data = hw;
    for (const QJsonObject &p : v.parts()) {
        if (p["kit"].toString() != s.kit)
            continue;
        s.fitted = true;
        s.applies = true;
        s.parts << p["id"].toString();
        s.names << v.partName(p);
        if (p["is"].toString().startsWith(QStringLiteral("unit/"))) {
            s.boxes << p["id"].toString();
            const QString r = p["run"].toString(QStringLiteral("model"));
            s.run = s.run.isEmpty() || s.run == r ? r : QStringLiteral("mixed");
        }
    }
    return s;
}

// The networks a printer's network parts don't allow: network key -> (why in words, the part to show)
inline QHash<QString, QPair<QString, QString>> netBlocked(const QJsonObject &hw)
{
    QHash<QString, QPair<QString, QString>> out;
    if (!hw["adopted"].toBool())
        return out;
    View v;
    v.data = hw;
    bool wifiPart = false, wifiOn = false, ethPart = false, ethOn = false;
    QString wifiId, ethId;
    for (const QJsonObject &p : v.parts()) {
        if (p["is"].toString() == "net/wifi") {
            wifiPart = true;
            wifiOn = wifiOn || p["enabled"].toBool(true);
            wifiId = p["id"].toString();
        } else if (p["is"].toString() == "net/usb-ethernet") {
            ethPart = true;
            ethOn = ethOn || p["enabled"].toBool(true);
            ethId = p["id"].toString();
        }
    }
    if (wifiPart && !wifiOn) {
        out.insert(QStringLiteral("wifi"), {tr("the printer's Wi-Fi module is disabled on the Hardware page"), wifiId});
        out.insert(QStringLiteral("both"), {tr("the printer's Wi-Fi module is disabled on the Hardware page"), wifiId});
    }
    if (ethPart && !ethOn) {
        out.insert(QStringLiteral("ethernet"), {tr("the printer's USB Ethernet adapter is disabled on the Hardware page"), ethId});
        out.insert(QStringLiteral("both"), {tr("the printer's USB Ethernet adapter is disabled on the Hardware page"), ethId});
    }
    return out;
}

// whether the printer's network choices come from parts of its hardware file
inline bool netFromParts(const QJsonObject &hw)
{
    if (!hw["adopted"].toBool())
        return false;
    View v;
    v.data = hw;
    for (const QJsonObject &p : v.parts())
        if (p["kind"].toString() == "net")
            return true;
    return false;
}

// A start refused because the network chosen is a part that is disabled or missing: said with the ways out.
// True where the refusal was of that kind (and said); `settings`: the Settings page; `enableAndStart(part)`.
inline bool startRefused(QWidget *parent, const QString &name, const QString &error, std::function<void()> settings, std::function<void(const QString &)> enableAndStart)
{
    static const QRegularExpression disabled(QStringLiteral("network setting is \"(\\w+)\", but this printer's (Wi-Fi|Ethernet) part \"([a-z0-9_]+)\" is disabled"));
    static const QRegularExpression missing(QStringLiteral("network setting is \"(\\w+)\", but this printer's hardware file has no (Wi-Fi|Ethernet) adapter"));
    const auto d = disabled.match(error), m = missing.match(error);
    if (!d.hasMatch() && !m.hasMatch())
        return false;
    const shell::Look l = shell::look();
    QMessageBox box(QMessageBox::Warning, QObject::tr("%1 can't start").arg(name), QString(), QMessageBox::Cancel, parent);
    const bool wifi = (d.hasMatch() ? d.captured(2) : m.captured(2)) == "Wi-Fi";
    if (d.hasMatch())
        box.setText(wifi ? QObject::tr("Its network is set to Wi-Fi, but its Wi-Fi module is disabled on the Hardware page.")
                         : QObject::tr("Its network is set to Ethernet, but its USB Ethernet adapter is disabled on the Hardware page."));
    else
        box.setText(QObject::tr("Its network is set to Ethernet, but it has no USB Ethernet adapter fitted."));
    box.setInformativeText(d.hasMatch() ? (wifi ? QObject::tr("Enable the module, or choose another network in Settings.") : QObject::tr("Enable the adapter, or choose another network in Settings."))
                                        : QObject::tr("Add one on the Hardware page, or choose another network in Settings."));
    QPushButton *other = box.addButton(QObject::tr("Choose another network"), QMessageBox::ActionRole);
    QPushButton *enable = d.hasMatch() ? box.addButton(QObject::tr("Enable it and start"), QMessageBox::AcceptRole) : nullptr;
    if (enable)
        box.setDefaultButton(enable);
    (void)l;
    box.exec();
    if (box.clickedButton() == other && settings)
        settings();
    else if (enable && box.clickedButton() == enable && enableAndStart)
        enableAndStart(d.captured(3));
    return true;
}

} // namespace hwk
