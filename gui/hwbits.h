// The Hardware page's small pieces (hardware.h): a printer's hardware file as the page reads it
// (hwk::View over nvm_hw_file_json's answer), the tags beside a part ("CFS kit", "changed",
// "disabled", "after restart"), and a row of the page's tree - the connector in grey, the plain
// name, the tags at its right. Plain names first everywhere; Klipper's words are grey and second.
#pragma once
#include "widgets.h"
#include "shell.h"

namespace hwk {

// a name inside a sentence: "the hot end thermistor", but "the Wi-Fi", "the CFS box" (capitals past the first kept)
inline QString inSentence(const QString &name)
{
    for (int i = 1; i < name.size(); i++)
        if (name[i].isUpper())
            return name;
    return name.left(1).toLower() + name.mid(1);
}

inline QString tr(const char *s) { return QObject::tr(s); }

// "model_fan" -> "Model fan"
inline QString human(const QString &id)
{
    QString s = id;
    s.replace('_', ' ');
    return s.isEmpty() ? s : s.left(1).toUpper() + s.mid(1);
}

// "K1 family mainboard SoC (Ingenic X2000E)" -> "K1 family mainboard SoC · Ingenic X2000E"
inline QString dotted(QString name)
{
    const int at = name.indexOf(QStringLiteral(" ("));
    if (at > 0 && name.endsWith(')'))
        name = name.left(at) + QStringLiteral(" · ") + name.mid(at + 2, name.size() - at - 3);
    return name;
}

// A number as the file writes it: 60, 7.53
inline QString num(double d) { return QString::number(d, 'g', 10); }

// A value of the file in words: 60, "low", [30, 42] -> "30 – 42"
inline QString valueText(const QJsonValue &v)
{
    if (v.isString())
        return v.toString();
    if (v.isDouble())
        return num(v.toDouble());
    if (v.isBool())
        return v.toBool() ? tr("yes") : tr("no");
    if (v.isArray()) {
        QStringList all;
        for (const auto &x : v.toArray())
            all << valueText(x);
        return all.join(QStringLiteral(" – "));
    }
    if (v.isNull() || v.isUndefined())
        return tr("none");
    return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
}

// A board's role, as a person says it: the board's name in the file ("main", "nozzle") to words
inline QString boardRole(const QString &id, bool host)
{
    if (host)
        return tr("Printer computer");
    static const QHash<QString, const char *> known{{"main", "Mainboard"}, {"mainboard", "Mainboard"}, {"nozzle", "Tool head board"}, {"head", "Tool head board"},
                                                    {"toolhead", "Tool head board"}, {"bed", "Bed board"}, {"eboard", "eBoard"}, {"heater", "Heater board"},
                                                    {"level", "Level board"}};
    if (known.contains(id))
        return tr(known.value(id));
    const QString h = human(id);
    return h.endsWith(QStringLiteral("board"), Qt::CaseInsensitive) ? h : h + tr(" board");
}

// What a kind of connector is, in words ("stepper" -> "Motor socket")
inline QString connectorKind(const QString &type)
{
    static const QHash<QString, const char *> words{
        {"stepper", "Motor socket"}, {"motor", "Motor socket"}, {"heater", "24 V switched output"}, {"power", "24 V switched output"}, {"fan", "24 V switched output"},
        {"fan-tach", "Fan with speed signal"}, {"tach", "Fan with speed signal"}, {"thermistor", "Thermistor input"}, {"analog", "Thermistor input"},
        {"switch", "Switch input"}, {"gpio", "Switch input"}, {"input", "Switch input"}, {"spi", "SPI device"}, {"hx711", "Strain gauge"},
        {"uart", "Line to another board"}, {"serial", "Line to another board"}, {"line", "Line to another board"}, {"usb", "USB socket"},
        {"wifi", "Wi-Fi"}, {"sdio", "Wi-Fi"}, {"rs485", "RS-485 line"}};
    return words.contains(type) ? tr(words.value(type)) : human(type);
}

// ---- tags

struct Tag {
    enum Kind { Plain, Kit, Added, Changed, Off, Wait, Sim, Emu, Draft, Bad, Ok } kind = Plain;
    QString text;
};

// A tag's colours: (background, text, border); an invalid background: none
inline std::tuple<QColor, QColor, QColor> tagColors(Tag::Kind k, const shell::Look &l)
{
    switch (k) {
    case Tag::Kit: return {l.picked, l.text, QColor()};
    case Tag::Added: return {QColor(), l.okText, shell::blend(l.okBack, l.okText, 0.35)};
    case Tag::Changed: return {QColor(), l.link, QColor()};
    case Tag::Off: return {QColor(), l.softer, l.line};
    case Tag::Wait: return {l.waitBack, l.waitText, QColor()};
    case Tag::Sim: return {QColor(), l.waitText, QColor()};
    case Tag::Emu: return {QColor(), l.softer, QColor()};
    case Tag::Draft: return {l.waitBack, l.waitText, QColor()};
    case Tag::Bad: return {l.badBack, l.badText, QColor()};
    case Tag::Ok: return {QColor(), l.okText, QColor()};
    default: return {QColor(), l.soft, l.line};
    }
}

inline QFont tagFont(const QFont &base)
{
    QFont f = base;
    f.setPixelSize(qMax(10, qRound(shell::look().base * 0.8)));
    f.setWeight(QFont::Normal);
    return f;
}

inline int tagWidth(const QFontMetrics &fm, const QString &t) { return fm.horizontalAdvance(t) + 14; }

// Tags drawn from `right` leftwards, centred on y; returns the x they start at
inline int drawTags(QPainter &p, const QList<Tag> &tags, int right, int cy, const QFont &base)
{
    const shell::Look l = shell::look();
    const QFont f = tagFont(base);
    const QFontMetrics fm(f);
    p.setFont(f);
    const int h = fm.height() + 3;
    int x = right;
    for (int i = int(tags.size()) - 1; i >= 0; i--) {
        const Tag &t = tags[i];
        const int w = tagWidth(fm, t.text);
        x -= w;
        const QRectF r(x, cy - h / 2.0, w, h);
        auto [back, text, border] = tagColors(t.kind, l);
        p.setBrush(back.isValid() ? QBrush(back) : Qt::NoBrush);
        QPen pen(border.isValid() ? border : Qt::transparent);
        if (t.kind == Tag::Off)
            pen.setStyle(Qt::DashLine);
        p.setPen(pen);
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), h / 2.0, h / 2.0);
        p.setPen(text);
        p.drawText(r, Qt::AlignCenter, t.text);
        x -= 5;
    }
    return x;
}

// Tags as a widget of their own (a detail's title, a dialog's row)
class Tags : public QWidget
{
public:
    explicit Tags(const QList<Tag> &t = {}) : tags(t) { setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed); }
    void set(const QList<Tag> &t)
    {
        tags = t;
        updateGeometry();
        update();
    }
    QSize sizeHint() const override
    {
        const QFontMetrics fm(tagFont(font()));
        int w = 0;
        for (const Tag &t : tags)
            w += tagWidth(fm, t.text) + 5;
        return {qMax(0, w), fm.height() + 5};
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        drawTags(p, tags, width(), height() / 2, font());
    }

private:
    QList<Tag> tags;
};

// ---- a row of the tree: [connector] name · sub ........ tags

class TreeRow : public QAbstractButton
{
public:
    QString key, conn, name, sub;
    QList<Tag> tags;
    int depth = 0;
    bool head = false, off = false, struck = false, quiet = false, warn = false, fold = false, folded = false;
    std::function<void()> onFold;

    TreeRow()
    {
        setCheckable(true);
        setAutoExclusive(false);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return {200, qMax(27, fontMetrics().height() + 9)}; }
    QSize minimumSizeHint() const override { return {120, sizeHint().height()}; }

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        if (fold && onFold && e->position().x() < indent() + 14) {
            onFold();
            return;
        }
        QAbstractButton::mousePressEvent(e);
    }
    int indent() const { return 6 + depth * 16; }
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0, 1, 0, -1);
        if (!quiet && (isChecked() || underMouse())) {
            p.setPen(Qt::NoPen);
            p.setBrush(isChecked() ? l.picked : l.over);
            p.drawRoundedRect(r, 5, 5);
        }
        if (hasFocus() && !quiet) {
            p.setPen(QPen(l.mark, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
        }
        int x = indent();
        const int cy = height() / 2;
        if (fold) {
            p.setPen(l.softer);
            QFont a = font();
            a.setPixelSize(qMax(8, qRound(l.base * 0.7)));
            p.setFont(a);
            p.drawText(QRect(x, 0, 12, height()), Qt::AlignCenter, folded ? QStringLiteral("▸") : QStringLiteral("▾"));
            x += 16;
        }
        // the tags first, from the right: the name gets what is left
        const int tagsAt = tags.isEmpty() ? width() - 6 : drawTags(p, tags, width() - 8, cy, font());
        if (!conn.isEmpty() || (!head && depth > 0)) {
            QFont m = QFontDatabase::systemFont(QFontDatabase::FixedFont);
            m.setPixelSize(qMax(9, qRound(l.base * 0.8)));
            p.setFont(m);
            p.setPen(l.softer);
            const int cw = 96;
            p.drawText(QRect(x, 0, cw - 6, height()), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(m).elidedText(conn, Qt::ElideRight, cw - 6));
            x += cw;
        }
        QFont f = font();
        f.setWeight(head ? QFont::DemiBold : QFont::Normal);
        p.setFont(f);
        const int room = tagsAt - x - 6 - (warn ? 14 : 0);
        const QFontMetrics fm(f);
        const QString n = fm.elidedText(name, Qt::ElideRight, room);
        p.setPen(off || quiet ? l.softer : l.text);
        p.drawText(QRect(x, 0, room, height()), Qt::AlignLeft | Qt::AlignVCenter, n);
        const int nw = fm.horizontalAdvance(n);
        // (something the config check says of it: a dot after its name)
        if (warn) {
            p.setPen(Qt::NoPen);
            p.setBrush(l.dotWait);
            p.drawEllipse(QPointF(x + nw + 8, cy), 3.5, 3.5);
        }
        if (struck) {
            p.setPen(QPen(l.softer, 1));
            p.drawLine(QPointF(x, cy + 0.5), QPointF(x + nw, cy + 0.5));
        }
        if (warn)
            x += 14;
        if (!sub.isEmpty() && nw + 20 < room) {
            QFont s = font();
            s.setPixelSize(l.small());
            p.setFont(s);
            p.setPen(l.softer);
            const int sx = x + nw + 6;
            p.drawText(QRect(sx, 0, room - nw - 6, height()), Qt::AlignLeft | Qt::AlignVCenter,
                       QFontMetrics(s).elidedText(QStringLiteral("· ") + sub, Qt::ElideRight, room - nw - 6));
        }
    }
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
};

// ---- the printer's hardware file, as nvm_hw_file_json says it

class View
{
public:
    QJsonObject data;       // nvm_hw_file_json's answer
    QJsonObject tweaks;     // nvm_tweaks_json's (the chips' Klipper names)

    QJsonObject file() const { return data["hardware_file"].toObject(); }
    QJsonObject choices() const { return data["choices"].toObject(); }
    bool running() const { return data["running"].toBool(); }

    QList<QJsonObject> parts() const
    {
        QList<QJsonObject> out;
        for (const char *list : {"parts", "disabled"})
            for (const auto &v : file()[QLatin1String(list)].toArray())
                out << v.toObject();
        return out;
    }
    QJsonObject part(const QString &pid) const
    {
        for (const QJsonObject &p : parts())
            if (p["id"].toString() == pid)
                return p;
        return {};
    }
    QString partName(const QJsonObject &p) const
    {
        const QString label = p["label"].toString().trimmed();
        return label.isEmpty() ? human(p["id"].toString()) : label;
    }
    QString partName(const QString &pid) const { return part(pid).isEmpty() ? human(pid) : partName(part(pid)); }

    QJsonObject board(const QString &b) const { return file()["boards"].toObject()[b].toObject(); }
    bool isHost(const QString &b) const { return board(b)["host"].toBool(); }
    QString boardName(const QString &b) const { return b.isEmpty() ? QString() : boardRole(b, isHost(b)); }
    QString boardWhat(const QString &b) const { return dotted(board(b)["name"].toString()); }
    bool boardOff(const QString &b) const { return board(b)["enabled"].isBool() && !board(b)["enabled"].toBool(); }
    // boards in the page's order: the printer's computer first, then as the file has them
    QStringList boards() const
    {
        const QJsonObject bs = file()["boards"].toObject();
        QStringList order = bs.keys();
        std::stable_sort(order.begin(), order.end(), [&](const QString &a, const QString &b) {
            const int ra = bs[a].toObject()["host"].toBool() ? 0 : a == "main" ? 1 : 2, rb = bs[b].toObject()["host"].toBool() ? 0 : b == "main" ? 1 : 2;
            return ra < rb;
        });
        return order;
    }

    QJsonObject connector(const QString &where) const
    {
        for (const auto &v : choices()["connectors"].toArray())
            if (v.toObject()["where"].toString() == where)
                return v.toObject();
        return {};
    }
    QList<QJsonObject> connectorsOf(const QString &b) const
    {
        QList<QJsonObject> out;
        for (const auto &v : choices()["connectors"].toArray())
            if (v.toObject()["board"].toString() == b)
                out << v.toObject();
        return out;
    }
    QJsonObject typeOf(const QString &is) const
    {
        for (const auto &v : choices()["types"].toArray())
            if (v.toObject()["id"].toString() == is)
                return v.toObject();
        return {};
    }

    // where a part is: "main.X_MOTOR" (a connector), "main.mcu.PA8" (a pin), "cfs_cable.RS485" (a part's port), "" (mounted)
    QString on(const QJsonObject &p) const
    {
        if (p["on"].isObject() && !p["on"].toObject().isEmpty())
            return p["on"].toObject().begin().value().toString();
        return p["on"].toString();
    }
    // the part whose port it is on ("cfs_cable"), or nothing
    QString hostPart(const QJsonObject &p) const
    {
        const QString o = on(p);
        const QString first = o.section('.', 0, 0);
        // (contains(), not [] on the copy: that operator[] is the one that adds the key, as null)
        return !o.isEmpty() && !part(first).isEmpty() && !file()["boards"].toObject().contains(first) ? first : QString();
    }
    // the board a part is on (its host part's, for a part on a part)
    QString boardOf(const QJsonObject &p) const
    {
        const QString hp = hostPart(p);
        if (!hp.isEmpty())
            return boardOf(part(hp));
        return on(p).section('.', 0, 0);
    }
    bool rawPin(const QJsonObject &p) const { return hostPart(p).isEmpty() && on(p).split('.').size() == 3; }
    QString connName(const QJsonObject &p) const
    {
        const QStringList w = on(p).split('.');
        return w.size() == 3 ? w[2] : w.value(1);
    }

    // where a part is, in words: "Tool head board · TH0", "Tool head board · pin PA9", "CFS cable · RS485", "on the tool head"
    QString whereWords(const QJsonObject &p) const
    {
        const QString o = on(p);
        if (o.isEmpty())
            return p["mount"].toString() == "head" ? tr("Mounted on the tool head") : p["mount"].toString() == "bed" ? tr("Mounted on the bed") : tr("Mounted on the frame");
        const QString hp = hostPart(p);
        if (!hp.isEmpty())
            return QStringLiteral("%1 · %2").arg(partName(hp), o.section('.', 1));
        const QStringList w = o.split('.');
        if (w.size() == 3)
            return tr("%1 · pin %2").arg(boardName(w[0]), w[2]);
        return QStringLiteral("%1 · %2").arg(boardName(w[0]), w.value(1));
    }

    // the chips: [{name, board, family, serial, run}]
    QList<QJsonObject> chips() const
    {
        QList<QJsonObject> out;
        for (const auto &v : file()["chips"].toArray())
            out << v.toObject();
        return out;
    }
    QString chipOfBoard(const QString &b) const
    {
        for (const QJsonObject &c : chips())
            if (c["board"].toString() == b)
                return c["name"].toString();
        return {};
    }
    // Klipper's name of a chip's pins: "nozzle_mcu:" ("" for the mcu)
    QString klipperPrefix(const QString &chip) const
    {
        for (const auto &v : tweaks["chips"].toArray())
            if (v.toObject()["name"].toString() == chip) {
                const QString k = v.toObject()["klipper"].toString();
                const QString n = k.startsWith(QStringLiteral("mcu ")) ? k.mid(4) : k;
                return n.isEmpty() || n == "mcu" ? QString() : n + ':';
            }
        return chip == "mcu" || chip.isEmpty() ? QString() : chip + QStringLiteral("_mcu:");
    }
    // a part's first pin in Klipper's words: "nozzle_mcu:PA0"
    QString klipperPin(const QJsonObject &p) const
    {
        const QJsonArray pins = p["pins"].toArray();
        if (pins.isEmpty())
            return {};
        const QString pin = pins[0].toString().section(' ', -1);
        const QString b = boardOf(p);
        const QString chip = rawPin(p) ? on(p).section('.', 1, 1) : connector(on(p))["chip"].toString(chipOfBoard(b));
        return klipperPrefix(chip) + pin;
    }

    QStringList changes() const
    {
        QStringList out;
        for (const auto &v : file()["changes"].toArray())
            out << v.toString();
        return out;
    }
    bool added(const QString &pid) const
    {
        // (a printer with no template - one of the user's own, drafted from its printer.cfg - has nothing "added")
        const QJsonObject f = file();
        return f.contains(QStringLiteral("template_parts")) && !f.value(QStringLiteral("template_parts")).toArray().contains(QJsonValue(pid));
    }
    bool changed(const QString &pid) const { return changes().contains(QStringLiteral("parts.") + pid); }

    QString kitName(const QString &kit) const
    {
        return kit == "creality/k1-cfs-kit" ? tr("CFS kit") : kit == "openams/cortex-bridge" ? tr("OpenAMS kit") : human(kit.section('/', -1));
    }

    QJsonArray findings() const { return file()["config_check"].toObject()["findings"].toArray(); }
    QList<QJsonObject> findingsOf(const QString &pid) const
    {
        QList<QJsonObject> out;
        for (const auto &v : findings())
            if (v.toObject()["part"].toString() == pid && !v.toObject()["acknowledged"].toBool() && v.toObject()["class"].toString() != "note")
                out << v.toObject();
        return out;
    }
};

// A label as the page writes its words: wrapped, plain text, in a colour
inline QLabel *words(const QString &text, const QColor &color, int weight = QFont::Normal, double scale = 1)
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

// A label of rich text (grey Klipper words in it): `html` is the caller's, already escaped where it must be
inline QLabel *rich(const QString &html, const QColor &color = QColor())
{
    auto *w = new QLabel(html);
    w->setWordWrap(true);
    w->setTextFormat(Qt::RichText);
    w->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    if (color.isValid()) {
        QPalette p = w->palette();
        p.setColor(QPalette::WindowText, color);
        w->setPalette(p);
    }
    return w;
}

// Klipper's words in grey and the fixed font, for rich text
inline QString k(const QString &t)
{
    return QStringLiteral("<span style=\"font-family: monospace; color: %1;\">%2</span>").arg(shell::look().softer.name(), t.toHtmlEscaped());
}

inline QPushButton *button(const QString &text, const char *kind, const char *prop = "shell")
{
    auto *b = new QPushButton(text);
    b->setProperty(prop, kind);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

// A thin rule
inline QFrame *rule()
{
    auto *r = new QFrame;
    r->setFixedHeight(1);
    r->setStyleSheet(QStringLiteral("background: %1;").arg(shell::look().line.name()));
    return r;
}

} // namespace hwk
