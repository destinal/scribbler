// The printer window's "Filament units" view: OpenAMS's Cortex Bridge and the Bambu Lab AMS units chained
// behind it, as the person at the printer sees them. At the top the bridge (OpenAMS's relay, the units online,
// its USB cable and 24 V) and the filament path: each AMS's tube to the splitter, Bambu's buffer with OpenAMS's
// arrival mark, the head, and what is loaded. Under it a card per AMS: its air, its dryer, and its bays - each
// spool drawn in its colour, shrinking as it is used, with its tag and what it is doing. A click on a bay opens
// its dialog: the spool (a Bambu spool with its tag, another without one, or none) and the things that can go
// wrong (taken out, run out, stuck in the AMS, blocked at the head, a tag that can't be read) - the same words
// as `scribbler control ID ams1a=...`, so the window and the command line do the same.
//
// What it shows comes from the printer's status ("ams": the hardware file's chain and spools, and "live": the
// running bridge's own report, qemu/hw/arm/cortex_bridge.c.inc). The view changes nothing of the printer's
// files but the spools (kept with the printer, as the command line keeps them). Drying is started by OpenAMS on
// the printer, as on a real one: "Dry…" sends OpenAMS's own command to Klipper.
#pragma once
#include "widgets.h"
#include "shell.h"
#include "hwbits.h"

namespace fil {

inline QString tr(const char *s) { return QObject::tr(s); }

// ---- names

// A colour's name, the nearest of a few (the spool's hex code is in its tip)
inline QString colourName(const QColor &c)
{
    struct Named {
        const char *name;
        QRgb rgb;
    };
    static const Named named[] = {{"Red", 0xE53935}, {"Black", 0x000000}, {"White", 0xFFFFFF}, {"Grey", 0x8E9089}, {"Charcoal", 0x3B3B3B},
                                  {"Green", 0x00AE42}, {"Blue", 0x0A2989}, {"Light blue", 0x5DADE2}, {"Yellow", 0xF4EE2A}, {"Orange", 0xFF6A13},
                                  {"Purple", 0x5E43B7}, {"Pink", 0xF55A74}, {"Brown", 0x9D432C}, {"Beige", 0xF7E6DE}, {"Silver", 0xA6A9AA},
                                  {"Gold", 0xE4BD68}, {"Cyan", 0x0086D6}, {"Magenta", 0xEC008C}};
    QString best;
    double d = 1e9;
    for (const Named &n : named) {
        const QColor o(n.rgb);
        const double e = std::pow(c.red() - o.red(), 2) * 0.3 + std::pow(c.green() - o.green(), 2) * 0.59 + std::pow(c.blue() - o.blue(), 2) * 0.11;
        if (e < d) {
            d = e;
            best = tr(n.name);
        }
    }
    return best;
}

// Bambu Lab's filaments a tag can name: the code its tag carries, the product, and the material the AMS
// reports (from Bambu Studio's filament profiles; the AMS decodes the tag itself and tells the host only this)
struct Product {
    const char *code, *name, *material;
};
inline const QList<Product> &products()
{
    static const QList<Product> list{
        {"GFA00", "PLA Basic", "pla"},  {"GFA01", "PLA Matte", "pla"},   {"GFA05", "PLA Silk", "pla"},  {"GFA09", "PLA Tough", "pla"},
        {"GFG00", "PETG Basic", "petg"}, {"GFG02", "PETG HF", "petg"},   {"GFB00", "ABS", "abs"},       {"GFB01", "ASA", "asa"},
        {"GFU00", "TPU 95A HF", "tpu"}, {"GFC00", "PC", "pc"},           {"GFS04", "PVA", "pva"},
    };
    return list;
}
inline QString productName(const QString &code, const QString &material)
{
    for (const Product &p : products())
        if (code.compare(QLatin1String(p.code), Qt::CaseInsensitive) == 0)
            return QString::fromLatin1(p.name);
    return material.toUpper();
}

// The materials a spool without a tag can be (the bridge's words)
inline QStringList materials() { return {"PLA", "PETG", "ABS", "ASA", "TPU", "PA", "PC", "PVA"}; }

// A spool word ("pla/E53935/80/bambu:GFA00", "none") taken apart
struct Spool {
    bool none = true, tagged = false;
    QString material, code;
    QColor colour = Qt::white;
    int percent = 100;

    static Spool of(const QString &word)
    {
        Spool s;
        if (word.isEmpty() || word == "none")
            return s;
        const QStringList p = word.split('/');
        s.none = false;
        s.material = p.value(0).toUpper();
        s.colour = QColor(QStringLiteral("#") + p.value(1, QStringLiteral("FFFFFF")));
        s.percent = p.value(2, QStringLiteral("100")).toInt();
        s.tagged = p.size() > 3;
        s.code = p.value(3).section(':', 1).toUpper();
        if (s.tagged && s.code.isEmpty()) {
            for (const Product &x : products())
                if (s.material.compare(QLatin1String(x.material), Qt::CaseInsensitive) == 0 && s.code.isEmpty())
                    s.code = QString::fromLatin1(x.code);
        }
        return s;
    }
    QString word() const
    {
        if (none)
            return QStringLiteral("none");
        QString w = QStringLiteral("%1/%2/%3").arg(material.toLower(), colour.name().mid(1).toUpper()).arg(percent);
        if (tagged)
            w += QStringLiteral("/bambu:") + code;
        return w;
    }
};

// "1 h 42 min", "12 min"
inline QString duration(qint64 s)
{
    if (s >= 3600)
        return tr("%1 h %2 min").arg(s / 3600).arg((s % 3600) / 60);
    return tr("%1 min").arg(qMax<qint64>(1, (s + 59) / 60));
}

// ---- pictures

// A spool seen from the side: its flange, the filament wound on it in its colour (thinner as it is used), the hub
inline void paintSpool(QPainter &p, const QRectF &r, const QColor &colour, int percent, bool present, bool dim)
{
    const shell::Look l = shell::look();
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    const QPointF c = r.center();
    const double R = qMin(r.width(), r.height()) / 2 - 1;
    p.setPen(QPen(shell::blend(l.line, l.text, 0.25), 1.5));
    p.setBrush(shell::blend(l.card, Qt::black, l.dark ? 0.35 : 0.08));
    p.drawEllipse(c, R, R);
    const double hub = R * 0.34;
    if (present && percent > 0) {
        const double wound = hub + (R * 0.92 - hub) * std::sqrt(qBound(0, percent, 100) / 100.0);
        QColor fill = colour;
        if (dim)
            fill = shell::blend(fill, l.card, 0.55);
        p.setPen(QPen(fill.lightness() > 220 ? shell::blend(l.line, Qt::black, 0.1) : fill.darker(130), 1));
        p.setBrush(fill);
        p.drawEllipse(c, wound, wound);
    }
    p.setPen(QPen(shell::blend(l.line, l.text, 0.3), 1));
    p.setBrush(shell::blend(l.card, l.text, 0.12));
    p.drawEllipse(c, hub, hub);
    p.setBrush(shell::blend(l.card, Qt::black, 0.45));
    p.drawEllipse(c, hub * 0.4, hub * 0.4);
    p.restore();
}

// One bay of an AMS: its spool, letter, what is left, the filament, its tag and what it is doing. A button: a
// click opens the bay's dialog.
class BayCard : public QAbstractButton
{
public:
    QString letter, title, colourLine, tagLine, state;
    QColor colour = Qt::white, stateColour;
    int percent = 0;
    bool present = false, loaded = false, empty = true, live = false;

    BayCard()
    {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return {170, minimumSizeHint().height()}; }
    QSize minimumSizeHint() const override { return {128, 12 + 54 + 8 + fontMetrics().height() * 4 + 3 * 3 + 12}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(loaded ? l.mark : underMouse() ? shell::blend(l.line, l.text, 0.3) : l.line, 1));
        p.setBrush(loaded ? l.picked : underMouse() ? l.over : shell::blend(l.card, l.window, 0.35));
        p.drawRoundedRect(r, 8, 8);
        const int pad = 12, disc = 54;
        paintSpool(p, QRectF(pad, pad, disc, disc), colour, percent, present && !empty, !present);
        QFont big = font();
        big.setPixelSize(qRound(l.base * 1.3));
        big.setWeight(QFont::DemiBold);
        p.setFont(big);
        p.setPen(l.text);
        const int x0 = pad + disc + 12;
        p.drawText(QRect(x0, pad, width() - x0 - pad, QFontMetrics(big).height()), Qt::AlignLeft | Qt::AlignVCenter, letter);
        QFont sm = font();
        sm.setPixelSize(l.small());
        p.setFont(sm);
        p.setPen(l.soft);
        if (!empty)
            p.drawText(QRect(x0, pad + QFontMetrics(big).height() + 2, width() - x0 - pad, QFontMetrics(sm).height()), Qt::AlignLeft | Qt::AlignVCenter,
                       tr("%1 %").arg(percent));
        int y = pad + disc + 8;
        const QFontMetrics fm = fontMetrics();
        auto line = [&](const QString &t, const QColor &c, bool bold, bool tiny) {
            QFont f = font();
            if (bold)
                f.setWeight(QFont::DemiBold);
            if (tiny)
                f.setPixelSize(l.small());
            p.setFont(f);
            p.setPen(c);
            const QFontMetrics m(f);
            p.drawText(QRect(pad, y, width() - 2 * pad, m.height()), Qt::AlignLeft | Qt::AlignVCenter, m.elidedText(t, Qt::ElideRight, width() - 2 * pad));
            y += fm.height() + 3;
        };
        if (empty) {
            line(tr("Empty"), l.soft, false, false);
            line(tr("Put in a spool…"), l.link, false, false);
            return;
        }
        line(title, l.text, true, false);
        line(colourLine, l.soft, false, false);
        line(tagLine, l.soft, false, true);
        line(state, stateColour.isValid() ? stateColour : l.soft, false, true);
    }
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
};

// The filament path: each AMS's tube to the splitter, the splitter, Bambu's buffer (its slider's place, and
// OpenAMS's arrival mark at 65 %), the head; the loaded filament's way drawn in its colour
class PathView : public QWidget
{
public:
    QStringList units;          // "AMS 1" ...
    int from = -1;              // the unit whose filament is out towards the head (-1: none)
    bool loose = false;         // ... none, but a piece whose spool ran out is past the splitter
    bool atHead = false;        // ... and it reaches the head
    QColor colour;
    double buffer = 0.5;        // 0 stretched, 1 compressed
    bool live = false;

    PathView() { setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
    QSize sizeHint() const override { return {520, minimumSizeHint().height()}; }
    QSize minimumSizeHint() const override { return {300, qMax(76, 22 * int(units.size()) + 30)}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor idle = shell::blend(l.line, l.text, 0.25);
        const QColor fed = colour.isValid() ? (colour.lightness() > 235 ? colour.darker(115) : colour) : l.dotOn;
        QFont sm = font();
        sm.setPixelSize(l.small());
        p.setFont(sm);
        const QFontMetrics fm(sm);
        const int n = qMax(1, int(units.size()));
        const int top = 8, step = 22, labelW = fm.horizontalAdvance(QStringLiteral("AMS 4")) + 8;
        const int midY = top + (n - 1) * step / 2 + 4;
        const double w = width();
        const double splitX = qMax(labelW + 60.0, w * 0.26), bufX = splitX + qMax(50.0, w * 0.10), bufW = qMax(110.0, w * 0.26);
        const double headW = 64, headX = qMin(w - headW - 4, bufX + bufW + qMax(40.0, w * 0.12));
        for (int i = 0; i < units.size(); i++) {
            const int y = top + i * step + 4;
            p.setPen(l.soft);
            p.drawText(QRect(0, y - fm.height() / 2, labelW, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, units[i]);
            const bool mine = i == from;
            p.setPen(QPen(mine ? fed : idle, mine ? 3 : 2));
            QPainterPath path(QPointF(labelW, y));
            path.lineTo(splitX - 40, y);
            path.cubicTo(splitX - 20, y, splitX - 16, midY, splitX, midY);
            p.drawPath(path);
        }
        const bool through = from >= 0 || loose;
        p.setPen(QPen(through ? fed : idle, through ? 3 : 2));
        p.drawLine(QPointF(splitX, midY), QPointF(bufX, midY));
        p.setPen(QPen(atHead ? fed : idle, atHead ? 3 : 2));
        p.drawLine(QPointF(bufX + bufW, midY), QPointF(headX, midY));
        // the splitter
        p.setPen(QPen(idle, 1.5));
        p.setBrush(shell::blend(l.card, l.text, 0.25));
        p.drawEllipse(QPointF(splitX, midY), 6, 6);
        p.setPen(l.softer);
        p.drawText(QRectF(splitX - 50, midY + 9, 100, fm.height()), Qt::AlignHCenter | Qt::AlignTop, tr("splitter"));
        // the buffer: its body, the slider's travel filled to its place, OpenAMS's arrival mark
        const QRectF body(bufX, midY - 13, bufW, 26);
        p.setPen(QPen(idle, 1.2));
        p.setBrush(shell::blend(l.card, l.window, 0.5));
        p.drawRoundedRect(body, 5, 5);
        if (live) {
            const QRectF fill(body.left() + 5, body.top() + 5, (body.width() - 10) * qBound(0.0, buffer, 1.0), body.height() - 10);
            p.setPen(Qt::NoPen);
            p.setBrush(through ? fed : l.dotOn);
            p.drawRoundedRect(fill, 3, 3);
        }
        const double mark = body.left() + 5 + (body.width() - 10) * 0.65;
        p.setPen(QPen(l.waitText, 1.5, Qt::DashLine));
        p.drawLine(QPointF(mark, body.top() + 3), QPointF(mark, body.bottom() - 3));
        p.setPen(l.softer);
        p.drawText(QRectF(body.left() - 30, body.bottom() + 3, body.width() + 60, fm.height()), Qt::AlignHCenter | Qt::AlignTop,
                   live ? tr("buffer %1 % · arrival at 65 %").arg(qRound(buffer * 100)) : tr("buffer · arrival at 65 %"));
        // the head
        const QRectF hb(headX, midY - 14, headW, 28);
        p.setPen(Qt::NoPen);
        p.setBrush(shell::blend(l.card, l.text, 0.22));
        p.drawRoundedRect(hb, 5, 5);
        p.setPen(l.text);
        p.drawText(hb, Qt::AlignCenter, tr("head"));
    }
};

// The air inside a drying AMS over time: its relative humidity since the view saw the dry begin
class RhCurve : public QWidget
{
public:
    QList<double> rh;

    RhCurve() { setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
    QSize sizeHint() const override { return {300, 64}; }
    QSize minimumSizeHint() const override { return {160, 64}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(l.line, 1));
        p.setBrush(shell::blend(l.card, l.window, 0.5));
        p.drawRoundedRect(r, 6, 6);
        QFont sm = font();
        sm.setPixelSize(l.small());
        p.setFont(sm);
        const QFontMetrics fm(sm);
        const QString said = rh.size() > 1 ? tr("RH since the dry began: %1 % → %2 %").arg(qRound(rh.first())).arg(qRound(rh.last()))
                                           : tr("RH since the dry began");
        const int textW = fm.horizontalAdvance(said) + 16;
        p.setPen(l.soft);
        p.drawText(QRectF(r.right() - textW, r.bottom() - fm.height() - 6, textW - 8, fm.height()), Qt::AlignRight | Qt::AlignVCenter, said);
        if (rh.size() < 2)
            return;
        double hi = 0;
        for (double v : rh)
            hi = qMax(hi, v);
        hi = qMax(hi, 10.0);
        const QRectF plot = r.adjusted(8, 8, -8, -fm.height() - 10);
        QPainterPath path;
        for (int i = 0; i < rh.size(); i++) {
            const QPointF pt(plot.left() + plot.width() * i / (rh.size() - 1), plot.bottom() - plot.height() * rh[i] / hi);
            i ? path.lineTo(pt) : path.moveTo(pt);
        }
        p.setPen(QPen(l.mark, 2));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
};

// ---- the bay's dialog

class BayDialog : public QDialog
{
public:
    // control(words): sent to the printer (the window's), at once
    BayDialog(QWidget *parent, const QString &bayWord, const QString &title, const QString &spoolWord, const QJsonObject &live, bool running,
              std::function<void(const QString &)> control)
        : QDialog(parent), key(bayWord), was(spoolWord), send(std::move(control))
    {
        const shell::Look l = shell::look();
        setWindowTitle(title);
        setStyleSheet(shell::sheet(l) + QStringLiteral("QPushButton[shell=\"small\"]:disabled { color: %1; } QPushButton#bayColour { text-align: left; padding-left: 10px; }").arg(l.softer.name()));
        setMinimumWidth(460);
        Spool s = Spool::of(spoolWord);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(20, 16, 20, 16);
        v->setSpacing(10);
        v->addWidget(hwk::words(title, l.text, QFont::DemiBold, 1.1));
        kind = new QButtonGroup(this);
        const QString kinds[] = {tr("A Bambu Lab spool with its tag"), tr("Another spool, without a tag"), tr("Empty")};
        for (int i = 0; i < 3; i++) {
            auto *r = new QRadioButton(kinds[i]);
            r->setObjectName(QStringLiteral("bayKind%1").arg(i));
            kind->addButton(r, i);
            v->addWidget(r);
        }
        kind->button(s.none ? 2 : s.tagged ? 0 : 1)->setChecked(true);
        auto *form = new QFormLayout;
        form->setHorizontalSpacing(14);
        form->setVerticalSpacing(8);
        product = new QComboBox;
        product->setObjectName(QStringLiteral("bayProduct"));
        for (const Product &p : products())
            product->addItem(QStringLiteral("%1 (%2)").arg(QString::fromLatin1(p.name), QString::fromLatin1(p.code)), QString::fromLatin1(p.code));
        if (s.tagged && product->findData(s.code) < 0)
            product->addItem(tr("%1 (%2)").arg(s.material, s.code), s.code);
        product->setCurrentIndex(qMax(0, product->findData(s.code)));
        material = new QComboBox;
        material->setObjectName(QStringLiteral("bayMaterial"));
        material->addItems(materials());
        material->setCurrentIndex(qMax(0, material->findText(s.material.isEmpty() ? QStringLiteral("PLA") : s.material)));
        filamentRow = new QStackedWidget;
        filamentRow->addWidget(product);
        filamentRow->addWidget(material);
        filamentLabel = new QLabel(tr("Filament"));
        form->addRow(filamentLabel, filamentRow);
        colour = s.none ? QColor(0xE53935) : s.colour;
        colourButton = new QPushButton;
        colourButton->setObjectName(QStringLiteral("bayColour"));
        colourButton->setProperty("shell", "plain");
        colourButton->setCursor(Qt::PointingHandCursor);
        connect(colourButton, &QPushButton::clicked, this, [this] {
            const QColor c = QColorDialog::getColor(colour, this, tr("The filament's colour"));
            if (c.isValid()) {
                colour = c;
                follow();
            }
        });
        colourLabel = new QLabel(tr("Colour"));
        form->addRow(colourLabel, colourButton);
        auto *lh = new QHBoxLayout;
        left = new QSlider(Qt::Horizontal);
        left->setObjectName(QStringLiteral("bayLeft"));
        left->setRange(0, 100);
        left->setValue(s.none ? 100 : s.percent);
        leftWords = new QLabel;
        leftWords->setMinimumWidth(QFontMetrics(leftWords->font()).horizontalAdvance(QStringLiteral("100 % (1000 g)")) + 6);
        lh->addWidget(left, 1);
        lh->addWidget(leftWords);
        leftLabel = new QLabel(tr("Left"));
        form->addRow(leftLabel, lh);
        v->addLayout(form);
        reads = hwk::words(QString(), l.soft);
        reads->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(reads);
        // what the AMS reads of it now (the running bridge's report)
        const QString code = live["code"].toString();
        const int state = live["state"].toInt();
        if (!running)
            reads->setText(tr("The printer is off: the spool is in the bay when it starts."));
        else if (state == 2)
            reads->setText(tr("The AMS is reading the tag…"));
        else if (state == 5)
            reads->setText(tr("The AMS can't read the tag."));
        else if (live["present"].toBool() && state >= 3)
            reads->setText(tr("The AMS reads: %1 · %2 · %3 · nozzle %4 to %5 °C")
                               .arg(live["material"].toString(), code.isEmpty() ? tr("no tag") : code, live["rgba"].toString().toUpper())
                               .arg(live["nozzle"].toArray().at(0).toInt())
                               .arg(live["nozzle"].toArray().at(1).toInt()));
        else
            reads->setText(QString());
        reads->setVisible(!reads->text().isEmpty());
        // things going wrong: at once, as the person at the printer does them
        auto *rule = hwk::rule();
        v->addWidget(rule);
        v->addWidget(hwk::words(tr("Make something go wrong"), l.text, QFont::Medium));
        auto *row = new QHBoxLayout;
        row->setSpacing(6);
        const bool present = live["present"].toBool() || !running, jam = live["jam"].toBool(), clog = live["clog"].toBool();
        auto act = [this, row](const QString &text, const QString &tip, const QString &name, const QString &word, bool checked) {
            auto *b = new QPushButton(text);
            b->setObjectName(name);
            b->setProperty("shell", "small");
            b->setCursor(Qt::PointingHandCursor);
            b->setCheckable(checked);
            b->setChecked(checked);
            b->setToolTip(tip);
            connect(b, &QPushButton::clicked, this, [this, word] {
                send(key + word);
                accept();
            });
            row->addWidget(b);
            return b;
        };
        auto *out = act(present || s.none ? tr("Take it out") : tr("Put it back"),
                        present || s.none ? tr("Pulls the filament out of the bay, as a person would (the spool stays on its holder)") : tr("Pushes the filament back into the bay"),
                        QStringLiteral("bayOut"), present || s.none ? QStringLiteral("=out") : QStringLiteral("=in"), false);
        auto *runOut = act(tr("Run it out"), tr("The spool comes to its end: its tail leaves the spool and the bay's sensor clears"), QStringLiteral("bayEmpty"),
                           QStringLiteral("=empty"), false);
        act(jam ? tr("Free it in the AMS") : tr("Stuck in AMS"), tr("The filament stops in the AMS: no motor moves it"), QStringLiteral("bayJam"),
            jam ? QStringLiteral("=ok") + (clog ? QStringLiteral(" ") + key + QStringLiteral("=clog") : QString()) : QStringLiteral("=jam"), false);
        act(clog ? tr("Unblock at head") : tr("Blocked at head"), tr("The filament stops past the buffer, before the extruder's gears"), QStringLiteral("bayClog"),
            clog ? QStringLiteral("=ok") + (jam ? QStringLiteral(" ") + key + QStringLiteral("=jam") : QString()) : QStringLiteral("=clog"), false);
        row->addStretch(1);
        v->addLayout(row);
        for (int i = 0; i < row->count(); i++)
            if (QWidget *b = row->itemAt(i)->widget())
                b->setEnabled(running && !s.none);
        out->setEnabled(running && !s.none);
        runOut->setEnabled(running && present);
        auto *foot = new QHBoxLayout;
        unreadable = new QCheckBox(tr("Tag can't be read"));
        unreadable->setObjectName(QStringLiteral("bayUnreadable"));
        unreadable->setToolTip(tr("The AMS's tag reader fails on this spool: OpenAMS sees the tag as unreadable"));
        unreadable->setChecked(live["tag"].toInt() == 2);
        unreadable->setEnabled(running && s.tagged);
        connect(unreadable, &QCheckBox::clicked, this, [this](bool on) { send(key + (on ? QStringLiteral("_tag=unreadable") : QStringLiteral("_tag=ok"))); });
        foot->addWidget(unreadable);
        foot->addStretch(1);
        auto *cancel = new QPushButton(tr("Cancel"));
        cancel->setProperty("shell", "plain");
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        foot->addWidget(cancel);
        auto *done = new QPushButton(tr("Done"));
        done->setObjectName(QStringLiteral("bayDone"));
        done->setProperty("shell", "main");
        done->setDefault(true);
        connect(done, &QPushButton::clicked, this, [this] {
            const QString now = chosen().word();
            if (now != was)
                send(key + QStringLiteral("=") + now);
            accept();
        });
        foot->addWidget(done);
        v->addLayout(foot);
        connect(kind, &QButtonGroup::idClicked, this, [this] { follow(); });
        connect(product, &QComboBox::currentIndexChanged, this, [this] { follow(); });
        connect(material, &QComboBox::currentIndexChanged, this, [this] { follow(); });
        connect(left, &QSlider::valueChanged, this, [this] { follow(); });
        follow();
    }

    // For pictures and tests
    void play(const QString &what, const QString &arg)
    {
        if (what == "kind")
            kind->button(arg.toInt())->click();
        else if (what == "left")
            left->setValue(arg.toInt());
    }

private:
    QString key, was;
    std::function<void(const QString &)> send;
    QButtonGroup *kind;
    QComboBox *product, *material;
    QStackedWidget *filamentRow;
    QLabel *filamentLabel, *colourLabel, *leftLabel, *leftWords, *reads;
    QPushButton *colourButton;
    QSlider *left;
    QCheckBox *unreadable;
    QColor colour;

    Spool chosen() const
    {
        Spool s;
        const int k = kind->checkedId();
        if (k == 2)
            return s;
        s.none = false;
        s.tagged = k == 0;
        s.colour = colour;
        s.percent = left->value();
        if (s.tagged) {
            s.code = product->currentData().toString();
            for (const Product &p : products())
                if (s.code == QLatin1String(p.code))
                    s.material = QString::fromLatin1(p.material).toUpper();
            if (s.material.isEmpty())
                s.material = QStringLiteral("PLA");
        } else {
            s.material = material->currentText();
        }
        return s;
    }

    void follow()
    {
        const int k = kind->checkedId();
        filamentRow->setCurrentIndex(k == 1 ? 1 : 0);
        for (QWidget *w : {static_cast<QWidget *>(filamentRow), static_cast<QWidget *>(filamentLabel), static_cast<QWidget *>(colourButton),
                           static_cast<QWidget *>(colourLabel), static_cast<QWidget *>(left), static_cast<QWidget *>(leftWords), static_cast<QWidget *>(leftLabel)})
            w->setEnabled(k != 2);
        colourButton->setText(QStringLiteral("  %1  %2").arg(colourName(colour), colour.name().toUpper()));
        QPixmap swatch(14, 14);
        swatch.fill(colour);
        colourButton->setIcon(QIcon(swatch));
        leftWords->setText(tr("%1 % (%2 g)").arg(left->value()).arg(left->value() * 10));
    }
};

// ---- Dry…: OpenAMS's own command, sent to Klipper

class DryDialog : public QDialog
{
public:
    QString command;

    // index: OpenAMS's number for the unit (its oams_idx); known: as Klipper's configuration has it (else a guess), as `theirs`
    DryDialog(QWidget *parent, const QString &unit, const QString &model, int index, bool ht, bool known, const QString &theirs) : QDialog(parent)
    {
        const shell::Look l = shell::look();
        setWindowTitle(tr("Dry the %1").arg(model));
        setStyleSheet(shell::sheet(l));
        setMinimumWidth(440);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(20, 16, 20, 16);
        v->setSpacing(10);
        v->addWidget(hwk::words(tr("Dry the %1 (%2)").arg(model, unit), l.text, QFont::DemiBold, 1.1));
        v->addWidget(hwk::words(tr("OpenAMS starts the dryer, as on a real printer. This sends its command to Klipper; Mainsail's OpenAMS panel does the same."), l.soft));
        auto *form = new QFormLayout;
        form->setHorizontalSpacing(14);
        temp = new QSpinBox;
        temp->setObjectName(QStringLiteral("dryTemp"));
        temp->setRange(30, ht ? 80 : 65);
        temp->setValue(ht ? 65 : 55);
        temp->setSuffix(QStringLiteral(" °C"));
        form->addRow(tr("Temperature"), temp);
        hours = new QDoubleSpinBox;
        hours->setObjectName(QStringLiteral("dryHours"));
        hours->setRange(0.5, 24);
        hours->setSingleStep(0.5);
        hours->setDecimals(1);
        hours->setValue(4);
        hours->setSuffix(tr(" h"));
        form->addRow(tr("For"), hours);
        idx = new QSpinBox;
        idx->setObjectName(QStringLiteral("dryUnit"));
        idx->setRange(1, 16);
        idx->setValue(index);
        idx->setToolTip(tr("The unit's number in OpenAMS's oams.cfg (oams_idx). OpenAMS's installer numbers the units in the order it finds them."));
        form->addRow(tr("OpenAMS's unit number"), idx);
        auto *seen = hwk::words(known ? tr("OpenAMS calls this AMS %1 (unit %2).").arg(theirs).arg(index)
                                      : tr("Klipper doesn't list this AMS yet, so the number is a guess. Check oams_idx in oams.cfg."), known ? l.soft : l.waitText);
        v->addLayout(form);
        v->addWidget(seen);
        line = hwk::words(QString(), l.softer);
        line->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(line);
        auto *foot = new QHBoxLayout;
        foot->addStretch(1);
        auto *cancel = new QPushButton(tr("Cancel"));
        cancel->setProperty("shell", "plain");
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        foot->addWidget(cancel);
        auto *go = new QPushButton(tr("Start drying"));
        go->setProperty("shell", "main");
        go->setDefault(true);
        connect(go, &QPushButton::clicked, this, &QDialog::accept);
        foot->addWidget(go);
        v->addLayout(foot);
        auto follow = [this] {
            command = QStringLiteral("OAMS_DRYER_START OAMS=%1 TARGET=%2 DURATION=%3").arg(idx->value()).arg(temp->value()).arg(qRound(hours->value() * 3600));
            line->setText(command);
        };
        connect(temp, &QSpinBox::valueChanged, this, follow);
        connect(hours, &QDoubleSpinBox::valueChanged, this, follow);
        connect(idx, &QSpinBox::valueChanged, this, follow);
        follow();
    }

private:
    QSpinBox *temp, *idx;
    QDoubleSpinBox *hours;
    QLabel *line;
};

// ---- the view

class FilamentUnits : public QWidget
{
public:
    std::function<void(const QString &)> control;               // words for the printer ("ams1a=out")
    std::function<void(const QString &, std::function<void(const QJsonObject &)>)> gcode;     // a command for Klipper
    QString printer;                                            // its id (what OpenAMS calls each unit: nvm_hw_do_json)

    FilamentUnits()
    {
        const shell::Look l = shell::look();
        setStyleSheet(shell::sheet(l) + QStringLiteral("QPushButton[shell=\"small\"]:disabled { color: %1; }").arg(l.softer.name()));
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *inner = new QWidget;
        v = new QVBoxLayout(inner);
        v->setContentsMargins(10, 10, 10, 10);
        v->setSpacing(10);
        // the bridge
        bridgeCard = new QFrame;
        bridgeCard->setObjectName(QStringLiteral("shellCard"));
        auto *bl = new QVBoxLayout(bridgeCard);
        bl->setContentsMargins(14, 10, 14, 12);
        bl->setSpacing(8);
        auto *bh = new QHBoxLayout;
        bh->setSpacing(10);
        auto *bt = hwk::words(tr("Cortex Bridge"), l.text, QFont::DemiBold, 1.15);
        bt->setWordWrap(false);
        bh->addWidget(bt);
        bridgeLine = new shell::OneLine;
        bridgeLine->setColor(l.soft);
        bh->addWidget(bridgeLine, 1);
        usbChip = chip(tr("USB"), QStringLiteral("filUsb"));
        powerChip = chip(tr("24 V"), QStringLiteral("filPower"));
        connect(usbChip, &QPushButton::clicked, this, [this] { send(usbIn ? QStringLiteral("bridge_usb=out") : QStringLiteral("bridge_usb=in")); });
        connect(powerChip, &QPushButton::clicked, this, [this] { send(powerOn ? QStringLiteral("bridge=off") : QStringLiteral("bridge=on")); });
        bh->addWidget(usbChip);
        bh->addWidget(powerChip);
        bl->addLayout(bh);
        ph = new QBoxLayout(QBoxLayout::LeftToRight);
        ph->setSpacing(14);
        path = new PathView;
        ph->addWidget(path, 1, Qt::AlignVCenter);
        auto *pv = new QVBoxLayout;
        pv->setSpacing(2);
        loadedLine = new shell::OneLine;
        QFont lf = loadedLine->font();
        lf.setWeight(QFont::Medium);
        loadedLine->setFont(lf);
        loadedLine->setMinimumWidth(170);
        loadedLine->setMaximumWidth(260);
        loadedLine->setObjectName(QStringLiteral("filLoaded"));
        followLine = new shell::OneLine;
        followLine->setColor(l.okText);
        followLine->setMinimumWidth(170);
        followLine->setMaximumWidth(260);
        pv->addStretch(1);
        pv->addWidget(loadedLine);
        pv->addWidget(followLine);
        pv->addStretch(1);
        ph->addLayout(pv);
        bl->addLayout(ph);
        v->addWidget(bridgeCard);
        units = new QVBoxLayout;
        units->setSpacing(10);
        v->addLayout(units);
        v->addStretch(1);
        hint = hwk::words(tr("Click a bay to change its spool, or to make something go wrong: run it out, jam it, block it."), l.softer);
        v->addWidget(hint);
        scroll->setWidget(inner);
        outer->addWidget(scroll);
        none = hwk::words(tr("This printer has no filament units. Add OpenAMS with a Cortex Bridge on the Hardware page."), l.soft);
        none->setContentsMargins(14, 14, 14, 14);
        outer->addWidget(none);
        none->hide();
    }

    // the printer's status: its "ams" (null: no bridge) and whether it runs
    void sync(const QJsonObject &ams, bool running)
    {
        on = running;
        data = ams;
        const QJsonObject liveNow = ams["live"].toObject();
        const bool has = !ams.isEmpty();
        none->setVisible(!has);
        parentScroll()->setVisible(has);
        if (!has)
            return;
        const QJsonArray us = ams["units"].toArray();
        // (the cards made again only when the chain changed: their number, names and bays)
        QStringList shape;
        for (const auto &x : us)
            shape << x.toObject()["name"].toString() + ':' + QString::number(x.toObject()["bays"].toArray().size());
        if (shape != built)
            rebuild(us);
        // the bridge
        live = liveNow;
        const bool plugged = !live.isEmpty();
        usbIn = plugged;
        powerOn = live["power"].toBool();
        int online = 0;
        for (const auto &x : live["units"].toArray())
            online += x.toObject()["online"].toBool() && x.toObject()["powered"].toBool();
        QString line;
        if (!running)
            line = tr("the printer is off · lab firmware");
        else if (!plugged)
            line = tr("unplugged from the printer's USB");
        else if (!powerOn)
            line = tr("no 24 V: the AMS units are off");
        else if (live["session"].toBool() && live["spoke"].toBool())
            line = tr("relay connected · %1 AMS online · lab firmware").arg(online);
        else
            line = tr("waiting for OpenAMS's relay · %1 AMS online · lab firmware").arg(online);
        bridgeLine->setText(line);
        bridgeLine->setToolTip(tr("Serial %1 · cut %2 times since it was plugged in").arg(ams["serial"].toString()).arg(live["cuts"].toInt()));
        chipState(usbChip, running && plugged, running);
        chipState(powerChip, running && plugged && powerOn, running && plugged);
        usbChip->setToolTip(!running ? QString() : plugged ? tr("Plugged into the printer's USB. Click to pull its cable.") : tr("Unplugged. Click to plug it back in."));
        powerChip->setToolTip(!running || !plugged ? QString() : powerOn ? tr("The bridge's 24 V supply is on. Click to switch it off.") : tr("The 24 V supply is off. Click to switch it on."));
        // the path: which unit's filament is out, and whether it reaches the head
        const int at = live["at_head"].toInt();
        int from = -1;
        QString loadedBay, loadedWhat;
        QColor col;
        const QJsonArray lu = live["units"].toArray();
        for (int i = 0; i < lu.size(); i++) {
            const QJsonObject u = lu[i].toObject();
            if (u["out"].toInt(-1) >= 0 && u["tip"].toDouble() > 5) {
                from = i;
                const QJsonObject b = u["bays"].toArray().at(u["out"].toInt()).toObject();
                col = rgbaColour(b["rgba"].toString());
                loadedBay = u["name"].toString() + QChar('a' + u["out"].toInt());
                loadedWhat = tr("%1, %2").arg(productName(b["code"].toString(), b["material"].toString()), colourName(col).toLower());
            }
        }
        // a piece whose spool ran out, its tail gone from its AMS: on its way through the tubes, in its spool's colour
        int looseUnit = -1, looseBay = -1;
        for (const auto &x : live["loose"].toArray()) {
            looseUnit = x.toObject()["unit"].toInt(-1);
            looseBay = x.toObject()["bay"].toInt(-1);
        }
        if (from < 0 && looseUnit >= 0 && looseUnit < lu.size()) {
            const QJsonObject b = lu[looseUnit].toObject()["bays"].toArray().at(looseBay).toObject();
            col = rgbaColour(b["rgba"].toString());
        }
        path->units.clear();
        for (const auto &x : us)
            path->units << QStringLiteral("AMS %1").arg(path->units.size() + 1);
        path->from = from;
        path->loose = from < 0 && looseUnit >= 0;
        path->atHead = at > 0;
        path->colour = col;
        path->buffer = live["buffer"].toDouble(0.5);
        path->live = running && plugged;
        path->updateGeometry();
        path->update();
        if (at > 0 && from < 0 && looseUnit >= 0) {
            loadedLine->setText(QStringLiteral("%1%2 · %3").arg(lu.at(looseUnit).toObject()["name"].toString()).arg(QChar('a' + looseBay)).arg(tr("run out")));
            followLine->setText(tr("its end is on its way to the head"));
            followLine->setColor(shell::look().waitText);
        } else if (at > 0) {
            const int u = (at - 1) / 4, b = (at - 1) % 4;
            const QJsonObject bay = lu.at(u).toObject()["bays"].toArray().at(b).toObject();
            loadedLine->setText(QStringLiteral("%1%2 · %3").arg(lu.at(u).toObject()["name"].toString()).arg(QChar('a' + b))
                                    .arg(tr("%1, %2").arg(productName(bay["code"].toString(), bay["material"].toString()), colourName(rgbaColour(bay["rgba"].toString())).toLower())));
            bool follows = false;
            for (const auto &x : lu)
                follows = follows || x.toObject()["follower"].toBool();
            followLine->setText(follows ? tr("loaded · the AMS follows") : tr("loaded"));
            followLine->setColor(shell::look().okText);
        } else if (from >= 0) {
            loadedLine->setText(QStringLiteral("%1 · %2").arg(loadedBay, loadedWhat));
            followLine->setColor(shell::look().soft);
            followLine->setText(lu.at(from).toObject()["motor"].toDouble() < 0 ? tr("going back to its bay") : tr("on its way to the head"));
        } else {
            loadedLine->setText(running ? tr("Nothing loaded") : QString());
            followLine->setText(QString());
        }
        // the units
        for (int i = 0; i < us.size() && i < cards.size(); i++)
            syncUnit(i, us[i].toObject(), unitLive(us[i].toObject()["name"].toString()), at > 0 && (at - 1) / 4 == i ? (at - 1) % 4 : -1);
    }

    // For pictures and tests: "bay ams1a" (its dialog), "dry ams2" (the dryer's)
    void play(const QString &what, const QString &arg)
    {
        if (what == "bay")
            QTimer::singleShot(0, this, [this, arg] { openBay(arg.left(arg.size() - 1), arg.right(1).at(0).toLatin1() - 'a'); });
        else if (what == "dry")
            QTimer::singleShot(0, this, [this, arg] { dry(arg); });
    }

private:
    struct Card {
        QFrame *frame;
        QLabel *title;
        shell::OneLine *sub, *right;
        QPushButton *dryButton, *stopButton, *more;
        QList<BayCard *> bays;
        QWidget *dryRow;
        QLabel *dryText;
        RhCurve *curve;
        QGridLayout *grid;
        int cols;
    };
    QBoxLayout *ph;
    QVBoxLayout *v, *units;
    QFrame *bridgeCard;
    shell::OneLine *bridgeLine;
    QPushButton *usbChip, *powerChip;
    PathView *path;
    shell::OneLine *loadedLine, *followLine;
    QLabel *hint, *none;
    QList<Card> cards;
    QStringList built;
    QJsonObject data, live;
    bool on = false, usbIn = false, powerOn = false;
    QHash<QString, QList<double>> rhSince;      // a unit's RH since its dry began (this view's own record)

    QWidget *parentScroll() const { return none->parentWidget()->findChild<QScrollArea *>(); }

    static QColor rgbaColour(const QString &rgba) { return rgba.size() >= 6 ? QColor(QStringLiteral("#") + rgba.left(6)) : QColor(); }

    void send(const QString &words)
    {
        if (control)
            control(words);
    }

    QPushButton *chip(const QString &text, const QString &name)
    {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setCursor(Qt::PointingHandCursor);
        b->setFlat(true);
        return b;
    }
    void chipState(QPushButton *b, bool good, bool enabled)
    {
        const shell::Look l = shell::look();
        b->setEnabled(enabled);
        b->setStyleSheet(QStringLiteral("QPushButton { background: %1; color: %2; border: 0; border-radius: 11px; padding: 3px 12px; }"
                                        "QPushButton:hover { border: 1px solid %3; }")
                             .arg((good ? l.okBack : l.offBack).name(), (good ? l.okText : l.offText).name(), l.mark.name()));
    }

    QJsonObject unitLive(const QString &name) const
    {
        for (const auto &x : live["units"].toArray())
            if (x.toObject()["name"].toString() == name)
                return x.toObject();
        return {};
    }

    void rebuild(const QJsonArray &us)
    {
        const shell::Look l = shell::look();
        built.clear();
        for (const Card &c : std::as_const(cards))
            c.frame->deleteLater();
        cards.clear();
        for (const auto &x : us) {
            const QJsonObject u = x.toObject();
            built << u["name"].toString() + ':' + QString::number(u["bays"].toArray().size());
            Card c;
            c.frame = new QFrame;
            c.frame->setObjectName(QStringLiteral("shellCard"));
            auto *cl = new QVBoxLayout(c.frame);
            cl->setContentsMargins(14, 10, 14, 12);
            cl->setSpacing(10);
            auto *h = new QHBoxLayout;
            h->setSpacing(10);
            c.title = hwk::words(u["model"].toString(), l.text, QFont::DemiBold, 1.1);
            c.title->setWordWrap(false);
            h->addWidget(c.title);
            c.sub = new shell::OneLine(QStringLiteral("%1 · /dev/oams/%2").arg(u["name"].toString(), u["uid"].toString()));
            c.sub->setColor(l.soft);
            c.sub->setMinimumWidth(60);
            h->addWidget(c.sub, 2);
            c.right = new shell::OneLine;
            h->addWidget(c.right, 3);
            const QString name = u["name"].toString();
            const bool dryer = u["model"].toString() != QLatin1String("AMS");
            c.dryButton = hwk::button(tr("Dry…"), "small");
            c.dryButton->setObjectName(QStringLiteral("filDry:") + name);
            c.dryButton->setVisible(dryer);
            connect(c.dryButton, &QPushButton::clicked, this, [this, name] { dry(name); });
            h->addWidget(c.dryButton);
            c.stopButton = hwk::button(tr("Stop"), "small");
            c.stopButton->setObjectName(QStringLiteral("filStop:") + name);
            c.stopButton->hide();
            connect(c.stopButton, &QPushButton::clicked, this, [this, name] { stopDry(name); });
            h->addWidget(c.stopButton);
            c.more = hwk::button(QStringLiteral("···"), "small");
            c.more->setObjectName(QStringLiteral("filMore:") + name);
            c.more->setToolTip(tr("More things to do to this AMS"));
            connect(c.more, &QPushButton::clicked, this, [this, name] { moreMenu(name); });
            h->addWidget(c.more);
            cl->addLayout(h);
            auto *grid = c.grid = new QGridLayout;
            c.cols = 0;
            grid->setHorizontalSpacing(10);
            grid->setVerticalSpacing(10);
            const int n = int(u["bays"].toArray().size());
            for (int b = 0; b < n; b++) {
                auto *bc = new BayCard;
                bc->setObjectName(QStringLiteral("filBay:%1%2").arg(name).arg(QChar('a' + b)));
                connect(bc, &QAbstractButton::clicked, this, [this, name, b] { openBay(name, b); });
                c.bays << bc;
                grid->addWidget(bc, 0, b);
            }
            // (an AMS HT's one bay, beside its dryer: the rest of the row is the dryer's)
            c.dryRow = new QWidget;
            auto *dl = new QVBoxLayout(c.dryRow);
            dl->setContentsMargins(4, 0, 0, 0);
            dl->setSpacing(8);
            c.dryText = hwk::words(QString(), l.text);
            dl->addWidget(c.dryText);
            c.curve = new RhCurve;
            dl->addWidget(c.curve);
            dl->addStretch(1);
            if (n == 1) {
                grid->addWidget(c.dryRow, 0, 1, 1, 3);
                grid->setColumnStretch(0, 1);
                grid->setColumnStretch(1, 3);
            } else {
                for (int b = 0; b < n; b++)
                    grid->setColumnStretch(b, 1);
            }
            cl->addLayout(grid);
            if (n != 1)
                cl->addWidget(c.dryRow);
            c.dryRow->hide();
            units->addWidget(c.frame);
            cards << c;
        }
        reflow();
    }

    // In a narrow view: the loaded filament's words under the path, and the bays two to a row (or one)
    void reflow()
    {
        const int w = width() - 50;
        ph->setDirection(w < 640 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        for (Card &c : cards) {
            if (c.bays.size() < 2)
                continue;
            const int cols = qBound(1, w / 160, int(c.bays.size()));
            if (cols == c.cols)
                continue;
            c.cols = cols;
            for (BayCard *b : std::as_const(c.bays))
                c.grid->removeWidget(b);
            for (int i = 0; i < 4; i++)
                c.grid->setColumnStretch(i, 0);
            for (int i = 0; i < c.bays.size(); i++)
                c.grid->addWidget(c.bays[i], i / cols, i % cols);
            for (int i = 0; i < cols; i++)
                c.grid->setColumnStretch(i, 1);
        }
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        reflow();
    }

private:

    static QString dryerState(int s)
    {
        switch (s) {
        case 1: return tr("heating up");
        case 2: return tr("holding");
        case 3: return tr("drying");
        case 4: return tr("cooling down, sealed");
        case 5: return tr("stopped by a fault");
        default: return tr("dryer off");
        }
    }

    void syncUnit(int i, const QJsonObject &u, const QJsonObject &x, int loadedBay)
    {
        const shell::Look l = shell::look();
        Card &c = cards[i];
        const QJsonObject d = x["dryer"].toObject();
        const int ds = d["state"].toInt();
        const bool drying = on && !x.isEmpty() && ds >= 1 && ds <= 4;
        // the line at the right: the air, the dryer
        QString right;
        QColor rc = l.soft;
        if (!on) {
            right = tr("the printer is off");
        } else if (x.isEmpty()) {
            right = tr("not plugged in yet");
        } else if (!x["powered"].toBool()) {
            right = tr("cable unplugged");
            rc = l.waitText;
        } else if (!live["power"].toBool()) {
            right = tr("no 24 V");
            rc = l.waitText;
        } else if (ds == 5) {
            right = tr("%1 °C · %2 % RH · the dryer stopped on a fault").arg(x["temp"].toDouble(), 0, 'f', 1).arg(qRound(x["rh"].toDouble()));
            rc = l.badText;
        } else if (drying && ds != 4) {
            right = tr("%1 at %2 °C · %3 left · %4 % RH")
                        .arg(dryerState(ds), QString::number(qRound(d["target"].toDouble())), duration(d["left_s"].toInteger()))
                        .arg(qRound(x["rh"].toDouble()));
            rc = l.waitText;
        } else {
            right = tr("%1 °C · %2 % RH%3").arg(x["temp"].toDouble(), 0, 'f', 1).arg(qRound(x["rh"].toDouble()))
                        .arg(d["has"].toBool() ? QStringLiteral(" · ") + dryerState(ds) : QString());
        }
        if (on && !x.isEmpty() && x["shutdown"].toBool())
            right = tr("shut down: %1").arg(x["error"].toString()), rc = l.badText;
        c.right->setText(right);
        c.right->setColor(rc);
        c.dryButton->setEnabled(on && !x.isEmpty() && x["online"].toBool());
        c.dryButton->setVisible(d["has"].toBool(u["model"].toString() != QLatin1String("AMS")) && !drying);
        c.stopButton->setVisible(drying);
        c.more->setEnabled(on && !x.isEmpty());
        // the dryer's details and its humidity since it began
        const QString name = u["name"].toString();
        if (drying) {
            QList<double> &rh = rhSince[name];
            if (rh.isEmpty() || rh.last() != x["rh"].toDouble())
                rh << x["rh"].toDouble();
            if (rh.size() > 400)
                rh.removeFirst();
            c.curve->rh = rh;
            c.curve->update();
            c.dryText->setText(tr("Heater %1 °C   Chamber %2 °C   Fan %3\nVents %4   Door %5\nAbsolute humidity %6 g/m³")
                                   .arg(d["heater"].toDouble(), 0, 'f', 0)
                                   .arg(x["temp"].toDouble(), 0, 'f', 1)
                                   .arg(d["fan_rpm"].toInt() ? tr("%1 rpm").arg(d["fan_rpm"].toInt()) : tr("stopped"))
                                   .arg(d["vent"].toInt() == 2 ? tr("open (purging)") : tr("closed"))
                                   .arg(d["door_closed"].toBool() ? tr("closed") : tr("open"))
                                   .arg(x["ah"].toDouble(), 0, 'f', 1));
        } else {
            rhSince.remove(name);
        }
        c.dryRow->setVisible(drying);
        // the bays
        const QJsonArray words = u["bays"].toArray(), lb = x["bays"].toArray();
        for (int b = 0; b < c.bays.size(); b++) {
            BayCard *bc = c.bays[b];
            const Spool s = Spool::of(words.at(b).toString());
            const QJsonObject y = lb.at(b).toObject();
            bc->letter = QString(QChar('A' + b));
            bc->live = on && !y.isEmpty();
            bc->empty = s.none;
            bc->colour = s.colour;
            bc->percent = bc->live ? y["percent"].toInt() : s.percent;
            bc->present = bc->live ? y["present"].toBool() || x["out"].toInt(-1) == b : !s.none;
            bc->loaded = b == loadedBay;
            bc->title = s.tagged ? productName(s.code, s.material) : s.material;
            bc->colourLine = colourName(s.colour);
            bc->tagLine = !s.tagged ? tr("No tag") : bc->live && y["tag"].toInt() == 2 ? tr("Tag can't be read") : tr("Bambu tag · %1").arg(s.code);
            bc->stateColour = QColor();
            QString st;
            if (!bc->live) {
                st = on ? QString() : tr("in the bay");
            } else if (y["jam"].toBool()) {
                st = tr("stuck in the AMS");
                bc->stateColour = l.badText;
            } else if (y["clog"].toBool()) {
                st = tr("blocked before the head");
                bc->stateColour = l.badText;
            } else if (y["reading"].toBool()) {
                st = tr("reading the tag");
            } else if (y["percent"].toInt() == 0 && !y["present"].toBool()) {
                bool loose = false;
                for (const auto &p : live["loose"].toArray())
                    loose = loose || (p.toObject()["unit"].toInt() == i && p.toObject()["bay"].toInt() == b);
                st = loose || (x["out"].toInt(-1) == b && x["ended"].toBool()) ? tr("run out · its end is in the tube") : tr("run out");
                bc->stateColour = l.waitText;
            } else if (b == loadedBay) {
                st = tr("loaded to the head");
                bc->stateColour = l.okText;
            } else if (x["out"].toInt(-1) == b && x["ended"].toBool()) {
                st = tr("run out · its tail is in the tube");
                bc->stateColour = l.waitText;
            } else if (x["out"].toInt(-1) == b) {
                st = x["motor"].toDouble() < 0 ? tr("going back to the bay") : x["motor"].toDouble() > 0 ? tr("on its way to the head") : tr("out of the bay");
            } else if (y["percent"].toInt() == 0 && !y["present"].toBool()) {
                st = tr("run out");
                bc->stateColour = l.waitText;
            } else if (!y["present"].toBool()) {
                st = tr("taken out of the bay");
                bc->stateColour = l.waitText;
            } else {
                st = tr("in the bay");
                if (drying && d["rotate"].toBool())
                    st += tr(" · turning while it dries");
            }
            bc->state = st;
            bc->setToolTip(s.none ? tr("Bay %1: empty. Click to put in a spool.").arg(bc->letter)
                                  : tr("%1%2: %3, %4 (%5). Click to change the spool or make something go wrong.")
                                        .arg(name, QString(QChar('a' + b)), bc->title, bc->colourLine, s.colour.name().toUpper()));
            bc->update();
        }
    }

    void openBay(const QString &unit, int b)
    {
        QJsonObject u;
        for (const auto &x : data["units"].toArray())
            if (x.toObject()["name"].toString() == unit)
                u = x.toObject();
        if (u.isEmpty() || b < 0 || b >= u["bays"].toArray().size())
            return;
        const QString key = unit + QChar('a' + b);
        BayDialog d(this, key, tr("Bay %1 of %2 (%3)").arg(QChar('A' + b)).arg(u["model"].toString(), key), u["bays"].toArray().at(b).toString(),
                    unitLive(unit)["bays"].toArray().at(b).toObject(), on && !unitLive(unit).isEmpty(), [this](const QString &w) { send(w); });
        d.setObjectName(QStringLiteral("filBayDialog"));
        d.exec();
    }

    int indexOf(const QString &unit) const
    {
        const QJsonArray us = data["units"].toArray();
        for (int i = 0; i < us.size(); i++)
            if (us[i].toObject()["name"].toString() == unit)
                return i;
        return -1;
    }

    void dry(const QString &unit)
    {
        const int i = indexOf(unit);
        if (i < 0)
            return;
        const QJsonObject u = data["units"].toArray().at(i).toObject();
        const QJsonObject theirs = oamsName(u["uid"].toString());
        DryDialog d(this, unit, u["model"].toString(), theirs.isEmpty() ? i + 1 : theirs["idx"].toInt(i + 1), u["model"].toString() == QLatin1String("AMS HT"),
                    !theirs.isEmpty(), theirs["name"].toString());
        d.setObjectName(QStringLiteral("filDryDialog"));
        if (d.exec() == QDialog::Accepted && gcode)
            gcode(d.command, [this](const QJsonObject &r) {
                if (!r["ok"].toBool())
                    QMessageBox::warning(this, tr("Dry"), r["error"].toString());
            });
    }

    // what OpenAMS's oams.cfg calls the AMS of that uid on the running printer: {name, idx} (empty: not known)
    QJsonObject oamsName(const QString &uid) const
    {
        if (printer.isEmpty())
            return {};
        const QByteArray i = printer.toUtf8();
        return take(nvm_hw_do_json(i.constData(), "{\"op\":\"openams-klipper\"}"))["units"].toObject()[uid].toObject();
    }

    void stopDry(const QString &unit)
    {
        const int i = indexOf(unit);
        if (i < 0 || !gcode)
            return;
        const QJsonObject theirs = oamsName(data["units"].toArray().at(i).toObject()["uid"].toString());
        gcode(QStringLiteral("OAMS_DRYER_STOP OAMS=%1").arg(theirs["idx"].toInt(i + 1)), [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                QMessageBox::warning(this, tr("Stop drying"), r["error"].toString());
        });
    }

    // the unit's other faults: its cable, its door, its heater and fan, the room's air
    void moreMenu(const QString &unit)
    {
        const QJsonObject x = unitLive(unit);
        QMenu m(this);
        m.setToolTipsVisible(true);
        const bool cable = x["powered"].toBool();
        QAction *a = m.addAction(cable ? tr("Unplug its cable") : tr("Plug its cable back in"));
        a->setToolTip(tr("Its 6-pin cable: unplugged, it and the AMS units behind it go offline"));
        connect(a, &QAction::triggered, this, [this, unit, cable] { send(unit + (cable ? QStringLiteral("=off") : QStringLiteral("=on"))); });
        const QJsonObject d = x["dryer"].toObject();
        if (d["has"].toBool()) {
            m.addSeparator();
            const bool door = d["door_closed"].toBool();
            connect(m.addAction(door ? tr("Open the door") : tr("Close the door")), &QAction::triggered, this,
                    [this, unit, door] { send(unit + (door ? QStringLiteral("_door=open") : QStringLiteral("_door=closed"))); });
            QAction *h = m.addAction(tr("Heater overheats"));
            h->setCheckable(true);
            h->setChecked(d["fault"].toInt() == 3);
            connect(h, &QAction::triggered, this, [this, unit](bool yes) { send(unit + (yes ? QStringLiteral("_heater=overheat") : QStringLiteral("_heater=ok"))); });
            QAction *f = m.addAction(tr("Fan stalls"));
            f->setCheckable(true);
            f->setChecked(d["fault"].toInt() == 7);
            connect(f, &QAction::triggered, this, [this, unit](bool yes) { send(unit + (yes ? QStringLiteral("_fan=stalled") : QStringLiteral("_fan=ok"))); });
        }
        m.addSeparator();
        connect(m.addAction(tr("The room's air…")), &QAction::triggered, this, [this, unit, x] {
            bool ok = false;
            const int rh = QInputDialog::getInt(this, tr("The room's air"), tr("Relative humidity around %1 (%)").arg(unit), qRound(x["room_rh"].toDouble(45)), 0, 100, 5, &ok);
            if (!ok)
                return;
            const double t = QInputDialog::getDouble(this, tr("The room's air"), tr("Temperature around %1 (°C)").arg(unit), x["room_c"].toDouble(24), -20, 60, 1, &ok);
            if (ok)
                send(QStringLiteral("%1_rh=%2 %1_temp=%3").arg(unit).arg(rh).arg(qRound(t)));
        });
        m.exec(QCursor::pos());
    }
};

} // namespace fil
