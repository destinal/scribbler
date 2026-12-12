// The Hardware page's sheets (hardware.h): Add (What > Where > Check, kits included), Move, Replace,
// Swap a board, Config lines, Rename. Each runs one command of the core on the printer's hardware
// file (nvm_hw_do_json); a refusal is said in the sheet, which stays open, and nothing is changed.
// Nothing here writes the printer's printer.cfg: Config lines gives the lines for the user to put in.
#pragma once
#include "hwbits.h"

namespace hwk {

// A sheet: a title (and a word at its right), a body, a foot with the step and the buttons
class Sheet : public QDialog
{
public:
    QVBoxLayout *body;
    QHBoxLayout *foot;
    QLabel *left, *wrong;
    QScrollArea *area;

    Sheet(QWidget *parent, const QString &title, int width, const QString &right = QString()) : QDialog(parent)
    {
        const shell::Look l = shell::look();
        setWindowTitle(title);
        setStyleSheet(shell::sheet(l));
        setMinimumWidth(width);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(0);
        auto *head = new QHBoxLayout;
        head->setContentsMargins(18, 12, 18, 12);
        heading = words(title, l.text, QFont::DemiBold, 1.1);
        head->addWidget(heading, 1);
        side = words(right, l.soft);
        side->setVisible(!right.isEmpty());
        head->addWidget(side);
        v->addLayout(head);
        v->addWidget(rule());
        auto *scroll = area = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        inner = new QWidget;
        auto *iv = new QVBoxLayout(inner);
        iv->setContentsMargins(18, 14, 18, 14);
        iv->setSpacing(10);
        body = new QVBoxLayout;
        body->setSpacing(10);
        iv->addLayout(body);
        wrong = words(QString(), l.badText);
        wrong->setObjectName(QStringLiteral("hwSheetWrong"));
        wrong->setTextInteractionFlags(Qt::TextSelectableByMouse);
        wrong->hide();
        iv->addWidget(wrong);
        iv->addStretch(1);
        scroll->setWidget(inner);
        v->addWidget(scroll, 1);
        v->addWidget(rule());
        foot = new QHBoxLayout;
        foot->setContentsMargins(18, 10, 18, 12);
        foot->setSpacing(8);
        left = words(QString(), l.soft);
        foot->addWidget(left, 1);
        v->addLayout(foot);
    }
    void setTitle(const QString &t)
    {
        heading->setText(t);
        setWindowTitle(t);
    }
    void setRight(const QString &t)
    {
        side->setText(t);
        side->setVisible(!t.isEmpty());
    }
    QPushButton *addButton(const QString &text, const char *kind)
    {
        auto *b = button(text, kind);
        b->setAutoDefault(false);
        foot->addWidget(b);
        return b;
    }
    // the body emptied, for the next step
    void clearBody() { clearLayout(body); }
    // (a card that answers a choice is scrolled into sight once it is laid out)
    void bringIntoView(QWidget *w)
    {
        QTimer::singleShot(60, w, [this, w] { area->ensureWidgetVisible(w, 0, 12); });
    }
    void clearFoot()
    {
        while (foot->count() > 1) {
            QLayoutItem *it = foot->takeAt(1);
            if (QWidget *w = it->widget()) {
                w->hide();      // (gone from the screen now, not only at the next turn of the event loop)
                w->deleteLater();
            }
            delete it;
        }
    }
    static void clearLayout(QLayout *l)
    {
        while (QLayoutItem *it = l->takeAt(0)) {
            if (QWidget *w = it->widget()) {
                w->hide();      // (gone from the screen now, not only at the next turn of the event loop)
                w->deleteLater();
            }
            if (it->layout())
                clearLayout(it->layout());
            delete it;
        }
    }
    void refuse(const QString &why)
    {
        wrong->setText(why);
        wrong->setVisible(!why.isEmpty());
    }
    // as tall as its body wants, within the screen
    void fit(int width = 0)
    {
        if (width <= 0)
            width = qMax(minimumWidth(), this->width());
        inner->adjustSize();
        const int w = width - 36;
        const int h = (inner->layout()->hasHeightForWidth() ? inner->layout()->totalHeightForWidth(w) : inner->sizeHint().height()) + 130;
        const QRect screen = parentWidget() && parentWidget()->screen() ? parentWidget()->screen()->availableGeometry() : QRect(0, 0, 1400, 900);
        resize(width, qMin(h, screen.height() * 85 / 100));
    }
    // (after a choice adds to the body: taller if it needs to be, never shorter, once the new rows are laid out)
    void grow()
    {
        QTimer::singleShot(0, this, [this] {
            const int was = height();
            fit(width());
            int h = qMax(height(), was);
            // (and within the window it belongs to, its foot in sight)
            if (QWidget *p = parentWidget() ? parentWidget()->window() : nullptr) {
                const QRect in = p->geometry();
                h = qMin(h, in.height() * 90 / 100);
                resize(width(), h);
                QRect at = geometry();
                if (at.bottom() > in.bottom() - 10)
                    at.moveBottom(in.bottom() - 10);
                if (at.top() < in.top() + 10)
                    at.moveTop(in.top() + 10);
                move(at.topLeft());
            } else {
                resize(width(), h);
            }
        });
    }

    // For pictures and tests (the page's play word "sheet"): "press TEXT" (a button of the sheet), "pick NAME" (a choice
    // whose object name ends so), "type NAME TEXT" (a field), "choose NAME TEXT" (a list's entry)
    virtual void play(const QString &what, const QString &arg)
    {
        if (what == "size") {       // "size WxH": the sheet that size (for pictures)
            resize(arg.section('x', 0, 0).toInt(), arg.section('x', 1, 1).toInt());
        } else if (what == "press") {
            for (QAbstractButton *b : findChildren<QAbstractButton *>())
                if (b->isVisible() && b->isEnabled() && QString(b->text()).remove('&') == arg) {
                    b->click();
                    return;
                }
        } else if (what == "pick") {
            for (QAbstractButton *b : findChildren<QAbstractButton *>())
                if (b->objectName().endsWith(arg) && b->isEnabled()) {
                    b->click();
                    return;
                }
        } else if (what == "type") {
            if (auto *e = findChild<QLineEdit *>(arg.section(' ', 0, 0))) {
                e->setText(arg.section(' ', 1));
                emit e->editingFinished();
            }
        } else if (what == "choose") {
            if (auto *c = findChild<QComboBox *>(arg.section(' ', 0, 0))) {
                const int i = c->findText(arg.section(' ', 1), Qt::MatchStartsWith);
                if (i >= 0) {
                    c->setCurrentIndex(i);
                    emit c->activated(i);
                }
            }
        }
    }

    // One command on the printer's hardware file from the sheet: its buttons wait meanwhile; a refusal is said in
    // the sheet; on success ok(answer)
    void send(const QString &id, const QJsonObject &op, std::function<void(const QJsonObject &)> ok)
    {
        for (QPushButton *b : findChildren<QPushButton *>())
            b->setEnabled(false);
        refuse(QString());
        const QByteArray i = id.toUtf8(), o = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [i, o] { return take(nvm_hw_do_json(i.constData(), o.constData())); }, [this, ok](const QJsonObject &r) {
            for (QPushButton *b : findChildren<QPushButton *>())
                b->setEnabled(true);
            if (!r["ok"].toBool()) {
                refuse(tr("Nothing was changed: %1").arg(r["error"].toString()));
                return;
            }
            ok(r);
        });
    }

private:
    QLabel *heading, *side;
    QWidget *inner;
};

// A choice in a sheet's list: a name, a quiet line, a word at its right; picked, or not to be picked (why)
class Option : public QAbstractButton
{
public:
    QString name, line, right, value;
    QColor rightColor;
    bool unavailable = false, mono = false;

    Option()
    {
        setCheckable(true);
        setAutoExclusive(true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return {400, fontMetrics().height() + 14}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        if (isChecked()) {
            p.setPen(QPen(l.mark, 1));
            p.setBrush(l.picked);
            p.drawRoundedRect(r, 6, 6);
        } else if (underMouse() && !unavailable) {
            p.setPen(Qt::NoPen);
            p.setBrush(l.over);
            p.drawRoundedRect(r, 6, 6);
        }
        QFont f = font();
        f.setWeight(QFont::Medium);
        p.setFont(f);
        const QFontMetrics fm(f);
        const int nameW = qMin(qMax(fm.horizontalAdvance(name) + 16, 230), width() / 2);
        p.setPen(unavailable ? l.softer : l.text);
        p.drawText(QRect(10, 0, nameW - 10, height()), Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(name, Qt::ElideRight, nameW - 14));
        QFont s = mono ? QFontDatabase::systemFont(QFontDatabase::FixedFont) : font();
        s.setPixelSize(l.small());
        p.setFont(s);
        const QFontMetrics sm(s);
        const int rw = right.isEmpty() ? 0 : sm.horizontalAdvance(right) + 16;
        p.setPen(unavailable ? l.softer : l.soft);
        p.drawText(QRect(nameW, 0, width() - nameW - rw - 8, height()), Qt::AlignLeft | Qt::AlignVCenter, sm.elidedText(line, Qt::ElideRight, width() - nameW - rw - 8));
        if (!right.isEmpty()) {
            QFont rf = font();
            rf.setPixelSize(l.small());
            p.setFont(rf);
            p.setPen(rightColor.isValid() ? rightColor : l.softer);
            p.drawText(QRect(width() - rw - 4, 0, rw - 6, height()), Qt::AlignRight | Qt::AlignVCenter, right);
        }
    }
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
};

inline QLabel *groupHead(const QString &title, const QString &note = QString())
{
    const shell::Look l = shell::look();
    QString html = QStringLiteral("<b>%1</b>").arg(title.toHtmlEscaped());
    if (!note.isEmpty())
        html += QStringLiteral(" <span style=\"color: %1;\">· %2</span>").arg(l.softer.name(), note.toHtmlEscaped());
    auto *w = rich(html, l.soft);
    QFont f = w->font();
    f.setPixelSize(l.small());
    w->setFont(f);
    w->setContentsMargins(0, 8, 0, 2);
    return w;
}

// ---- where a part can go

struct Place {
    QString on, label, means, usedBy;
    bool raw = false, here = false;
};

// The places a part of this type can go: the board's sockets of its kind, then - a part with one line - the chips'
// pins that are on no connector. `mine`: the part being moved (its own place is "here")
inline QList<Place> places(const View &v, const QJsonObject &type, const QString &mine, bool pins)
{
    QList<Place> out;
    const QString plugs = type["plugs"].toString();
    for (const auto &x : v.choices()["connectors"].toArray()) {
        const QJsonObject c = x.toObject();
        if (c["type"].toString() != plugs || v.boardOff(c["board"].toString()))
            continue;
        Place p;
        p.on = c["where"].toString();
        p.label = QStringLiteral("%1 · %2").arg(v.boardName(c["board"].toString()), c["name"].toString());
        QStringList ps;
        for (const auto &y : c["pins"].toArray())
            ps << y.toString();
        p.means = ps.join(QStringLiteral(" · "));
        const QString on = c["part"].toString();
        p.here = !mine.isEmpty() && on == mine;
        if (!on.isEmpty() && !p.here && c["part_enabled"].toBool() && plugs != "usb")
            p.usedBy = v.partName(on);
        out << p;
    }
    if (pins && type["signals"].toArray().size() == 1) {
        const QString myPin = v.part(mine).isEmpty() ? QString() : v.on(v.part(mine));
        for (const auto &x : v.choices()["pins"].toArray()) {
            const QJsonObject c = x.toObject();
            if (v.boardOff(c["board"].toString()))
                continue;
            for (const auto &y : c["free"].toArray()) {
                if (plugs == "analog" && !y.toObject()["analog"].toBool())
                    continue;
                Place p;
                p.raw = true;
                p.on = QStringLiteral("%1.%2.%3").arg(c["board"].toString(), c["chip"].toString(), y.toObject()["pin"].toString());
                p.label = tr("%1 · pin %2").arg(v.boardName(c["board"].toString()), y.toObject()["pin"].toString());
                p.means = tr("chip %1's pin, on no connector").arg(c["chip"].toString());
                p.here = p.on == myPin;
                out << p;
            }
        }
    }
    return out;
}

// a list of places as options; picked(on) as one is chosen. Raw pins behind "Show the chips' free pins" when there are many
inline QWidget *placeList(const QList<Place> &list, const QString &chosen, std::function<void(const QString &)> picked, bool mayUseTaken)
{
    const shell::Look l = shell::look();
    auto *box = new QWidget;
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(2);
    auto *group = new QButtonGroup(box);
    int raws = 0;
    for (const Place &p : list)
        raws += p.raw;
    bool rawHead = false;
    QWidget *rawBox = nullptr;
    QVBoxLayout *rv = nullptr;
    for (const Place &p : list) {
        auto *o = new Option;
        o->name = p.label;
        o->line = p.means;
        o->mono = true;
        o->value = p.on;
        o->setObjectName(QStringLiteral("hwPlace:") + p.on);
        o->setAccessibleName(p.label);
        if (p.here) {
            o->right = tr("here now");
            o->unavailable = true;
            o->setEnabled(false);
        } else if (!p.usedBy.isEmpty()) {
            o->right = tr("used by %1").arg(p.usedBy);
            o->rightColor = l.waitText;
            o->unavailable = !mayUseTaken;
            o->setEnabled(mayUseTaken);
        } else {
            o->right = tr("free");
            o->rightColor = l.okText;
        }
        o->setChecked(p.on == chosen);
        group->addButton(o);
        QObject::connect(o, &QAbstractButton::clicked, box, [picked, on = p.on] { picked(on); });
        if (p.raw && !rawHead) {
            rawHead = true;
            auto *more = button(raws > 6 ? tr("The chips' free pins, on no connector (%1)").arg(raws) : tr("The chips' free pins, on no connector"), "link");
            more->setObjectName(QStringLiteral("hwRawPins"));
            v->addWidget(more, 0, Qt::AlignLeft);
            rawBox = new QWidget;
            rv = new QVBoxLayout(rawBox);
            rv->setContentsMargins(0, 0, 0, 0);
            rv->setSpacing(2);
            v->addWidget(rawBox);
            bool open = false;
            for (const Place &q : list)
                open = open || (q.raw && q.on == chosen);
            rawBox->setVisible(open || raws <= 6);
            QObject::connect(more, &QPushButton::clicked, rawBox, [rawBox] { rawBox->setVisible(!rawBox->isVisible()); });
        }
        (p.raw && rv ? rv : v)->addWidget(o);
    }
    if (list.isEmpty())
        v->addWidget(words(tr("No place of its kind on this printer's boards."), l.soft));
    return box;
}

// ---- Add

struct AddItem {
    QString key, name, line, na;            // na: why it can't be added here
    QString type, kit, cfg, id, label;      // a part type, or a kit; an add-on's preset
    QJsonObject values;                     // an add-on's preset values
    QString group;
};

// "case_light = led/ws2812 on PIN count=8 cfg="neopixel case_light"" -> id, type, values
inline bool parseOneLine(const QString &form, AddItem &it)
{
    static const QRegularExpression re(QStringLiteral("^\\s*([a-z0-9_]+)\\s*=\\s*([a-z0-9/_-]+)\\s+on\\s+(\\S+)(.*)$"));
    const auto m = re.match(form);
    if (!m.hasMatch())
        return false;
    it.id = m.captured(1);
    it.type = m.captured(2);
    static const QRegularExpression kv(QStringLiteral("([a-z_]+)=(\"[^\"]*\"|\\S+)"));
    auto i = kv.globalMatch(m.captured(4));
    while (i.hasNext()) {
        const auto x = i.next();
        QString val = x.captured(2);
        if (val.startsWith('"'))
            val = val.mid(1, val.size() - 2);
        if (x.captured(1) == "cfg")
            it.cfg = val;
        else
            it.values[x.captured(1)] = val;
    }
    return true;
}

// a file name for a new part from its plain name: "Case light" -> "case_light" (another number where it is taken)
inline QString idFor(const View &v, const QString &label, const QString &fallback)
{
    QString s = label.toLower();
    s.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("_"));
    s.remove(QRegularExpression(QStringLiteral("^_+|_+$")));
    if (s.isEmpty() || !s.at(0).isLetter())
        s = fallback;
    s = s.left(32);
    QString out = s;
    for (int n = 2; !v.part(out).isEmpty(); n++)
        out = QStringLiteral("%1_%2").arg(s).arg(n);
    return out;
}

class AddSheet : public Sheet
{
public:
    QString added;          // the part (or a kit's first part) added: the page shows it
    std::function<void(const QJsonObject &)> onDone;    // a command went through (its answer)

    AddSheet(QWidget *parent, const View &view, const QString &printer, const QJsonArray &kits, const QJsonObject &mods)
        : Sheet(parent, tr("Add"), 780), v(view), id(printer)
    {
        resize(800, 640);
        makeCatalog(kits, mods);
        step1();
    }

    // for pictures and tests: the item of that key picked ("kit:creality/k1-cfs-kit", "type:fan/fan", "addon:case_light")
    void play(const QString &what, const QString &arg) override
    {
        if (what == "item") {
            for (const AddItem &it : std::as_const(items))
                if (it.key == arg && it.na.isEmpty())
                    item = it;
            step1();
        } else if (what == "place") {
            place = arg;
            step2();
        } else if (what == "kitset") {
            kitValues[arg.section(' ', 0, 0)] = arg.section(' ', 1);
            kitPreview();
        } else if (what == "next") {
            next();
        } else if (what == "find") {
            filter = arg;
            step1();
        } else {
            Sheet::play(what, arg);
        }
    }

private:
    View v;
    QString id;
    QList<AddItem> items;
    AddItem item;
    QString place, filter;
    int step = 1;
    QJsonObject kitValues;      // add-kit's words: boxes, PART.on, PART.KEY
    QJsonObject preview;        // kit-preview's answer
    QString previewError;
    QString refusedPart, refusedOn;     // the kit's place for a part that is taken (the refusal's)
    QHash<QString, std::function<QString()>> fields;     // step 3's values as typed
    QLineEdit *nameField = nullptr;

    static bool amsType(const QString &type) { return type.startsWith(QLatin1String("unit/bambu-ams")); }
    static bool bridgeType(const QString &type) { return type == QLatin1String("adapter/cortex-bridge"); }

    void makeCatalog(const QJsonArray &kits, const QJsonObject &mods)
    {
        // (OpenAMS's parts: offered where its kit fits; an AMS once there is a bridge with room behind it)
        bool openams = false;
        for (const auto &x : kits)
            if (x.toObject()["id"].toString() == QLatin1String("openams/cortex-bridge"))
                openams = x.toObject()["fits"].toBool();
        const QJsonObject bridge = v.data["openams"].toObject();
        for (const auto &x : kits) {
            const QJsonObject k = x.toObject();
            AddItem it;
            it.group = tr("Kits");
            it.key = QStringLiteral("kit:") + k["id"].toString();
            it.kit = k["id"].toString();
            it.name = k["name"].toString();
            it.line = k["about"].toString().section(QStringLiteral(". "), 0, 0);
            if (k["fitted"].toBool())
                it.na = tr("Already fitted");
            else if (!k["fits"].toBool())
                it.na = tr("Doesn't fit this printer");
            items << it;
        }
        // the add-ons that used to be under Mods: each a part in its one-line form
        for (const auto &x : mods["mods"].toArray()) {
            const QJsonObject m = x.toObject();
            AddItem it;
            it.group = tr("Add-ons");
            it.key = QStringLiteral("addon:") + m["id"].toString();
            it.name = m["name"].toString(m["label"].toString(human(m["id"].toString())));
            it.line = m["line"].toString(m["about"].toString(m["description"].toString())).section(QStringLiteral(". "), 0, 0);
            const QString form = m["part"].toString();
            if (form.isEmpty() || !parseOneLine(form, it) || v.typeOf(it.type).isEmpty())
                it.na = m["part_why"].toString().isEmpty() ? tr("Not available yet") : m["part_why"].toString();
            it.label = it.name;
            items << it;
        }
        // part types: the network ones, then the rest by kind
        QList<QJsonObject> types;
        for (const auto &x : v.choices()["types"].toArray())
            types << x.toObject();
        std::stable_sort(types.begin(), types.end(), [](const QJsonObject &a, const QJsonObject &b) { return a["kind"].toString() < b["kind"].toString(); });
        for (const QJsonObject &t : std::as_const(types)) {
            const QString plugs = t["plugs"].toString();
            if (plugs.isEmpty())
                continue;       // (mounted only, or on another part's port: they come with a kit)
            AddItem it;
            it.group = t["kind"].toString() == "net" ? tr("Network") : tr("Parts");
            it.key = QStringLiteral("type:") + t["id"].toString();
            it.type = t["id"].toString();
            it.name = t["name"].toString();
            it.line = t["about"].toString().section(QStringLiteral(". "), 0, 0);
            it.label = t["name"].toString().section(QStringLiteral(" ("), 0, 0);
            if (t["kind"].toString() == "net") {
                // one of each on the printer's computer
                for (const QJsonObject &p : v.parts())
                    if (p["is"].toString() == it.type)
                        it.na = tr("Already fitted");
            }
            if (bridgeType(it.type) || amsType(it.type) || it.type == QLatin1String("filament/ams-buffer")) {
                if (!openams)
                    it.na = tr("Not on this printer yet");
                else if (it.type == QLatin1String("filament/ams-buffer"))
                    it.na = tr("Comes with the bridge");
                else if (bridgeType(it.type) && !bridge.isEmpty())
                    it.na = tr("Already fitted");
                else if (amsType(it.type) && bridge.isEmpty())
                    it.na = tr("Needs a Cortex Bridge first");
                else if (amsType(it.type) && bridge["units"].toArray().size() >= bridge["max"].toInt(4))
                    it.na = tr("The bridge has %1 already").arg(bridge["max"].toInt(4));
                items << it;
                continue;
            }
            if (places(v, t, QString(), true).isEmpty() && it.na.isEmpty())
                it.na = tr("No free place for it");
            items << it;
        }
    }

    void step1()
    {
        step = 1;
        setTitle(tr("Add"));
        setRight(QString());
        clearBody();
        clearFoot();
        refuse(QString());
        auto *find = new QLineEdit(filter);
        find->setObjectName(QStringLiteral("hwAddFind"));
        find->setPlaceholderText(tr("Find a part, an add-on or a kit (thermistor, fan, CFS…)"));
        find->setProperty("shell", "find");
        body->addWidget(find);
        auto *list = new QWidget;
        auto *lv = new QVBoxLayout(list);
        lv->setContentsMargins(0, 0, 0, 0);
        lv->setSpacing(1);
        body->addWidget(list);
        auto fill = [this, lv] {
            clearLayout(lv);
            auto *g = new QButtonGroup(lv->parentWidget());
            QString group;
            const QString f = filter.trimmed().toLower();
            for (const AddItem &it : std::as_const(items)) {
                if (!f.isEmpty() && !(it.name + ' ' + it.line + ' ' + it.type + ' ' + it.group).toLower().contains(f))
                    continue;
                if (it.group != group) {
                    group = it.group;
                    lv->addWidget(groupHead(group, group == tr("Add-ons") ? tr("what used to be under Mods") : QString()));
                }
                auto *o = new Option;
                o->name = it.name;
                o->line = it.line;
                o->right = it.na;
                o->unavailable = !it.na.isEmpty();
                o->setEnabled(it.na.isEmpty());
                o->setObjectName(QStringLiteral("hwAdd:") + it.key);
                o->setAccessibleName(it.name);
                o->setChecked(it.key == item.key);
                g->addButton(o);
                connect(o, &QAbstractButton::clicked, this, [this, it] {
                    item = it;
                    if (QPushButton *n = findChild<QPushButton *>(QStringLiteral("hwNext")))
                        n->setEnabled(true);
                });
                connect(o, &Option::pressed, this, [] {});
                lv->addWidget(o);
            }
            lv->addStretch(1);
        };
        fill();
        connect(find, &QLineEdit::textChanged, this, [this, fill](const QString &t) {
            filter = t;
            fill();
        });
        left->setText(steps(1));
        addButton(tr("Cancel"), "plain")->connect(findChildren<QPushButton *>().last(), &QPushButton::clicked, this, &QDialog::reject);
        auto *n = addButton(tr("Next"), "main");
        n->setObjectName(QStringLiteral("hwNext"));
        n->setEnabled(!item.key.isEmpty());
        connect(n, &QPushButton::clicked, this, [this] { next(); });
        find->setFocus();
    }

    QString steps(int n) const
    {
        const QStringList names{tr("What"), tr("Where"), tr("Check")};
        QStringList out;
        for (int i = 0; i < 3; i++)
            out << (i + 1 == n ? QStringLiteral("<b style=\"color: %1;\">%2 %3</b>").arg(shell::look().text.name()).arg(i + 1).arg(names[i])
                               : QStringLiteral("%1 %2").arg(i + 1).arg(names[i]));
        left->setTextFormat(Qt::RichText);
        return out.join(QStringLiteral(" &nbsp;›&nbsp; "));
    }

    void next()
    {
        if (step == 1 && item.key.isEmpty())
            return;
        if (step == 1 && !item.kit.isEmpty()) {
            kitValues = QJsonObject();
            kitPreview(2);
            return;
        }
        if (step == 1 && (bridgeType(item.type) || amsType(item.type)))
            return oamsPart();
        if (step == 1)
            return step2();
        if (step == 2 && !item.kit.isEmpty())
            return kitPreview(3);
        if (step == 2 && !place.isEmpty())
            return step3();
    }

    void back()
    {
        if (step == 3 && !item.kit.isEmpty())
            return kitPreview(2);
        if (step == 3 && (bridgeType(item.type) || amsType(item.type)))
            return step1();
        if (step == 3)
            return step2();
        step1();
    }

    void footButtons(bool canGo, const QString &goText, std::function<void()> go)
    {
        clearFoot();
        auto *b = addButton(tr("Back"), "plain");
        b->setObjectName(QStringLiteral("hwBack"));
        connect(b, &QPushButton::clicked, this, [this] { back(); });
        auto *c = addButton(tr("Cancel"), "plain");
        connect(c, &QPushButton::clicked, this, &QDialog::reject);
        auto *n = addButton(goText, "main");
        n->setObjectName(QStringLiteral("hwNext"));
        n->setEnabled(canGo);
        connect(n, &QPushButton::clicked, this, go);
    }

    // ---- a part: where it goes
    void step2()
    {
        step = 2;
        const QJsonObject t = v.typeOf(item.type);
        setTitle(tr("Add: %1").arg(item.name));
        setRight(QString());
        clearBody();
        refuse(QString());
        body->addWidget(words(tr("Where does it go? Sockets of the right kind first, then the chips' pins that are on no connector."), shell::look().soft));
        const QList<Place> list = places(v, t, QString(), true);
        if (place.isEmpty() || std::none_of(list.begin(), list.end(), [this](const Place &p) { return p.on == place && p.usedBy.isEmpty(); }))
            for (const Place &p : list)
                if (p.usedBy.isEmpty() && !p.here && place.isEmpty())
                    place = p.on;
        body->addWidget(placeList(list, place, [this](const QString &on) {
            place = on;
            if (QPushButton *n = findChild<QPushButton *>(QStringLiteral("hwNext")))
                n->setEnabled(true);
        }, false));
        left->setText(steps(2));
        footButtons(!place.isEmpty(), tr("Next"), [this] { next(); });
    }

    // ---- a part: check, name and values, Add
    void step3()
    {
        step = 3;
        const shell::Look l = shell::look();
        const QJsonObject t = v.typeOf(item.type);
        setTitle(tr("Add: %1").arg(item.name));
        clearBody();
        refuse(QString());
        fields.clear();
        body->addWidget(words(tr("Adds 1 part. It's an ordinary part afterwards: you can change, move or remove it."), l.text));
        auto *form = new QFormLayout;
        form->setHorizontalSpacing(16);
        form->setVerticalSpacing(8);
        nameField = new QLineEdit(item.label.isEmpty() ? item.name : item.label);
        nameField->setObjectName(QStringLiteral("hwAddName"));
        nameField->setMaxLength(60);
        nameField->setMinimumWidth(240);
        form->addRow(tr("Name"), nameField);
        form->addRow(tr("What"), words(t["name"].toString(), l.text));
        const QString where = [&] {
            for (const Place &p : places(v, t, QString(), true))
                if (p.on == place)
                    return QStringLiteral("%1 <span style=\"color: %2; font-family: monospace;\">%3</span>").arg(p.label.toHtmlEscaped(), l.softer.name(), p.means.toHtmlEscaped());
            return place.toHtmlEscaped();
        }();
        form->addRow(tr("Goes on"), rich(where));
        const QJsonObject params = t["params"].toObject();
        for (auto it = params.begin(); it != params.end(); ++it) {
            const QJsonObject d = it.value().toObject();
            const QString key = it.key();
            const QJsonValue preset = item.values.contains(key) ? item.values[key] : d["default"];
            const QString was = valueText(preset), unit = d["unit"].toString();
            QWidget *editor;
            if (!d["values"].toArray().isEmpty()) {
                auto *c = new QComboBox;
                for (const auto &x : d["values"].toArray())
                    c->addItem(valueText(x));
                c->setCurrentIndex(qMax(0, c->findText(was)));
                fields.insert(key, [c, def = valueText(d["default"])] { return c->currentText() == def ? QString() : c->currentText(); });
                editor = c;
            } else {
                auto *e = new QLineEdit(preset.isNull() ? QString() : was);
                e->setMaximumWidth(160);
                fields.insert(key, [e, def = valueText(d["default"]), had = d["default"].isNull()] {
                    const QString t = e->text().trimmed();
                    return (t == def && !had) || t.isEmpty() ? QString() : t;
                });
                editor = e;
            }
            editor->setObjectName(QStringLiteral("hwAddValue:") + key);
            editor->setToolTip(d["about"].toString());
            auto *row = new QHBoxLayout;
            row->addWidget(editor);
            if (!unit.isEmpty())
                row->addWidget(words(unit, l.soft));
            row->addStretch(1);
            form->addRow(human(key), row);
        }
        body->addLayout(form);
        auto *fileName = words(QString(), l.softer);
        auto follow = [this, fileName] { fileName->setText(tr("In the file as %1").arg(idFor(v, nameField->text(), item.type.section('/', -1).replace('-', '_')))); };
        follow();
        connect(nameField, &QLineEdit::textChanged, this, follow);
        body->addWidget(fileName);
        body->addWidget(words(tr("printer.cfg has no section for it yet. After adding, Config lines… gives the lines for you to paste in."), l.soft));
        body->addWidget(words(v.running() ? tr("It takes effect when the printer is restarted.") : tr("It takes effect at the printer's next start."), l.soft));
        left->setText(steps(3));
        footButtons(true, tr("Add"), [this] { addPart(); });
    }

    void addPart()
    {
        const QString pid = idFor(v, nameField->text(), item.type.section('/', -1).replace('-', '_'));
        QJsonObject vals;
        const QString label = nameField->text().trimmed();
        if (!label.isEmpty())
            vals["label"] = label;
        if (!item.cfg.isEmpty())
            vals["cfg"] = item.cfg;
        for (auto it = item.values.begin(); it != item.values.end(); ++it)
            vals[it.key()] = it.value();
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            const QString val = it.value()();
            if (!val.isEmpty())
                vals[it.key()] = val;
        }
        send(id, QJsonObject{{"op", "add"}, {"name", pid}, {"type", item.type}, {"on", place}, {"values", vals}}, [this, pid](const QJsonObject &r) {
            added = pid;
            if (onDone)
                onDone(r);
            accept();
        });
    }

    // ---- a kit: what it needs (2 of 3), then its parts (3 of 3), from what adding it would do
    void kitPreview(int toStep = 0)
    {
        if (toStep)
            step = toStep;
        QJsonObject vals;
        for (auto it = kitValues.begin(); it != kitValues.end(); ++it)
            if (!it.key().startsWith('_'))      // (the sheet's own: "_positions")
                vals[it.key()] = it.value();
        const QByteArray i = id.toUtf8(), o = QJsonDocument(QJsonObject{{"op", "kit-preview"}, {"kit", item.kit}, {"values", vals}}).toJson(QJsonDocument::Compact);
        const QJsonObject r = take(nvm_hw_do_json(i.constData(), o.constData()));
        previewError = r["ok"].toBool() ? QString() : r["error"].toString();
        refusedPart.clear();
        refusedOn.clear();
        if (r["ok"].toBool()) {
            preview = r["preview"].toObject();
        } else {
            // a place the kit chose is taken: what the kit would be with the way out the refusal names, to show it
            static const QRegularExpression used(QStringLiteral("parts\\.([a-z0-9_]+)\\.on: (\\S+) is already used"));
            static const QRegularExpression way(QStringLiteral("\\(([a-z0-9_]+\\.on)=(\\S+)\\)"));
            const auto u = used.match(previewError);
            const auto w = way.match(previewError);
            if (u.hasMatch()) {
                refusedPart = u.captured(1);
                refusedOn = u.captured(2);
            }
            if (u.hasMatch() && w.hasMatch()) {
                vals[w.captured(1)] = w.captured(2);
                const QByteArray o2 = QJsonDocument(QJsonObject{{"op", "kit-preview"}, {"kit", item.kit}, {"values", vals}}).toJson(QJsonDocument::Compact);
                const QJsonObject r2 = take(nvm_hw_do_json(i.constData(), o2.constData()));
                if (r2["ok"].toBool())
                    preview = r2["preview"].toObject();
            }
        }
        step == 2 ? kitNeeds() : kitParts();
    }

    QJsonObject previewPart(const QString &endsWith) const
    {
        for (const auto &x : preview["parts"].toArray())
            if (x.toObject()["name"].toString().endsWith(endsWith))
                return x.toObject();
        return {};
    }

    void kitNeeds()
    {
        const shell::Look l = shell::look();
        setTitle(tr("Add: %1").arg(item.name));
        setRight(tr("2 of 3"));
        clearBody();
        refuse(QString());
        // the boards its parts go on, found by their type
        QStringList boards;
        for (const auto &x : preview["parts"].toArray()) {
            const QString on = x.toObject()["on"].toString();
            const QString b = on.section('.', 0, 0);
            if (!on.isEmpty() && !v.board(b).isEmpty() && !boards.contains(b))
                boards << b;
        }
        if (!previewError.isEmpty() && boards.isEmpty()) {
            body->addWidget(words(tr("This kit can't be added here:"), l.text));
            refuse(previewError);
        } else {
            body->addWidget(words(boards.size() == 2 ? tr("The kit plugs into two boards of this printer. They were found by their type:")
                                                     : tr("The kit plugs into these boards of this printer, found by their type:"), l.text));
            auto *grid = new QGridLayout;
            grid->setHorizontalSpacing(18);
            grid->setVerticalSpacing(6);
            grid->addWidget(words(tr("Board"), l.soft), 0, 0);
            grid->addWidget(words(tr("What it is"), l.soft), 0, 1);
            int row = 1;
            for (const QString &b : std::as_const(boards)) {
                grid->addWidget(words(v.boardName(b), l.text, QFont::Medium), row, 0);
                grid->addWidget(words(v.boardWhat(b), l.soft), row, 1);
                grid->addWidget(words(tr("fits"), l.okText), row, 2);
                row++;
            }
            grid->setColumnStretch(1, 1);
            body->addLayout(grid);
            const QString note = preview["note"].toString();
            if (note.startsWith(QStringLiteral("ASSUMED")))
                body->addWidget(words(tr("The kit has its own figures for some models. For this one it uses another model's, so they are marked \"assumed for %1\" on the next page.")
                                          .arg(modelWord()), l.soft));
        }
        left->setText(steps(2));
        footButtons(previewError.isEmpty() || !refusedPart.isEmpty(), tr("Next"), [this] { next(); });
    }

    QString modelWord() const
    {
        const QString from = v.file()["template"].toString().section('/', -1).toUpper().replace('-', ' ');
        return from.isEmpty() ? tr("this printer") : from;
    }

    void kitParts()
    {
        if (item.kit == QLatin1String("openams/cortex-bridge"))
            return oamsKit();
        const shell::Look l = shell::look();
        setTitle(tr("Add: %1").arg(item.name));
        setRight(tr("3 of 3"));
        clearBody();
        refuse(QString());
        const QJsonArray parts = preview["parts"].toArray();
        int own = 0;
        bool takes = false;
        for (const auto &x : parts) {
            if (x.toObject()["takes"].toBool())
                takes = true;
            else
                own++;
        }
        // (the preview is the last good one while a refusal is shown)
        body->addWidget(words(takes ? tr("Adds %1 parts and takes over the head's own filament sensor. Each stays an ordinary part you can change or remove.").arg(own)
                                    : tr("Adds %1 parts. Each stays an ordinary part you can change or remove.").arg(own), l.text));
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(14);
        grid->setVerticalSpacing(8);
        grid->addWidget(words(tr("Part"), l.soft), 0, 0);
        grid->addWidget(words(tr("Goes on"), l.soft), 0, 1);
        grid->addWidget(words(tr("Values"), l.soft), 0, 2);
        int row = 1;
        bool regions = false;
        QStringList regionLines;
        int boxes = 0;
        QString run;
        for (const auto &x : parts) {
            const QJsonObject p = x.toObject();
            const QString is = p["is"].toString(), name = p["name"].toString();
            if (is == "frame/region") {
                regions = true;
                const QJsonObject s = p["set"].toObject();
                regionLines << tr("%1: X %2, from Y %3%4").arg(p["label"].toString(), valueText(s["x"]), valueText(s["y_from"]),
                                                              s.contains("min_z") ? tr(", above Z %1").arg(valueText(s["min_z"])) : QString());
                continue;
            }
            if (is.startsWith(QStringLiteral("unit/"))) {
                boxes++;
                run = p["run"].toString();
                if (boxes > 1)
                    continue;
            }
            grid->addWidget(words(is.startsWith(QStringLiteral("unit/")) ? tr("CFS box") : p["label"].toString(human(name)), l.text, QFont::Medium), row, 0);
            grid->addLayout(kitWhere(p), row, 1);
            grid->addLayout(kitValuesOf(p), row, 2);
            row++;
        }
        if (regions) {
            grid->addWidget(words(tr("Cutter pin, chute, wiper"), l.text, QFont::Medium), row, 0);
            grid->addWidget(words(tr("(on the frame)"), l.soft), row, 1);
            auto *pos = new QVBoxLayout;
            auto *b = button(tr("Positions…"), "small");
            b->setObjectName(QStringLiteral("hwKitPositions"));
            auto *lines = words(regionLines.join('\n'), l.soft);
            lines->setVisible(kitValues["_positions"].toBool());
            connect(b, &QPushButton::clicked, this, [this, lines] {
                kitValues["_positions"] = !kitValues["_positions"].toBool();
                lines->setVisible(kitValues["_positions"].toBool());
            });
            auto *bl = new QHBoxLayout;
            bl->addWidget(b);
            bl->addStretch(1);
            pos->addLayout(bl);
            pos->addWidget(lines);
            grid->addLayout(pos, row, 2);
            row++;
        }
        // the boxes and how they run (also with none: the row says 0)
        if (preview["params"].toObject().contains("boxes")) {
            if (boxes == 0) {
                grid->addWidget(words(tr("CFS box"), l.text, QFont::Medium), row, 0);
                grid->addWidget(words(tr("on the cable's RS-485"), l.soft), row, 1);
            }
            auto *bx = new QVBoxLayout;
            auto *line = new QHBoxLayout;
            line->addWidget(words(tr("Boxes"), l.soft));
            auto *count = new QComboBox;
            count->setObjectName(QStringLiteral("hwKitBoxes"));
            for (int n = 0; n <= 4; n++)
                count->addItem(QString::number(n));
            count->setCurrentIndex(boxes);
            connect(count, &QComboBox::activated, this, [this, count] {
                kitValues["boxes"] = count->currentText();
                kitPreview();
            });
            line->addWidget(count);
            line->addSpacing(10);
            line->addWidget(words(tr("Run"), l.soft));
            auto *how = new QComboBox;
            how->setObjectName(QStringLiteral("hwKitRun"));
            how->addItem(tr("Model"), QStringLiteral("model"));
            how->addItem(tr("Emulated firmware"), QStringLiteral("emulated"));
            how->setCurrentIndex(run == "emulated" ? 1 : 0);
            how->setEnabled(boxes > 0);
            connect(how, &QComboBox::activated, this, [this, how] {
                kitValues["cfs1.run"] = how->currentData().toString();
                kitPreview();
            });
            line->addWidget(how);
            line->addStretch(1);
            bx->addLayout(line);
            // (the accepted exception to "faithful by default": said where it is chosen)
            bx->addWidget(words(run == "emulated" ? tr("Emulated firmware: each box runs its real firmware, emulated. Most faithful; heavier.")
                                                  : tr("Model: scribbler's own model of the box - lighter, less faithful than its firmware. "
                                                       "The kit starts with it; choose Emulated firmware for the box's real firmware."),
                                run == "emulated" ? l.soft : l.waitText));
            // (under the box's own row: its values stay readable)
            grid->addLayout(bx, row++, 2);
        }
        grid->setColumnStretch(2, 1);
        body->addLayout(grid);
        if (!previewError.isEmpty())
            body->addWidget(kitRefusal());
        body->addWidget(words(tr("printer.cfg has no sections for these parts. After adding, Config lines… shows them; SimpleAF's AFC add-on writes its own."), l.soft));
        left->setText(steps(3));
        footButtons(previewError.isEmpty(), tr("Add the kit"), [this] { addKit(); });
    }

    // ---- OpenAMS: the kit's last step (its parts, the AMS chain, the tubes), and a bridge or an AMS alone

    static QString modelName(const QString &type)
    {
        return type.endsWith(QLatin1String("ams-2-pro")) ? tr("AMS 2 Pro") : type.endsWith(QLatin1String("ams-ht")) ? tr("AMS HT") : tr("AMS");
    }

    QJsonObject kitSet(const QString &endsWith) const { return previewPart(endsWith)["set"].toObject(); }

    // a length in mm, kept as the kit's word PART.tube (the kit's figure until it is changed)
    QSpinBox *tubeBox(const QString &key, double now, const QString &name)
    {
        auto *b = new QSpinBox;
        b->setObjectName(name);
        b->setRange(10, 10000);
        b->setSingleStep(50);
        b->setSuffix(tr(" mm"));
        b->setValue(qRound(now));
        b->setKeyboardTracking(false);
        connect(b, &QSpinBox::valueChanged, this, [this, key](int mm) {
            kitValues[key] = QString::number(mm);
            QTimer::singleShot(0, this, [this] { kitPreview(); });
        });
        return b;
    }

    void oamsKit()
    {
        const shell::Look l = shell::look();
        setTitle(tr("Add: %1").arg(item.name));
        setRight(tr("3 of 3"));
        clearBody();
        refuse(QString());
        // the chain as the preview has it
        QStringList chain;
        for (const auto &x : preview["parts"].toArray())
            if (amsType(x.toObject()["is"].toString()))
                chain << x.toObject()["is"].toString();
        body->addWidget(words(chain.isEmpty() ? tr("Adds the bridge, the buffer, the splitter and the cutter lever, with no AMS yet. Each stays an ordinary part you can change or remove.")
                              : chain.size() == 1 ? tr("Adds the bridge, the buffer, the splitter, the cutter lever and 1 AMS. Each stays an ordinary part you can change or remove.")
                                                  : tr("Adds the bridge, the buffer, the splitter, the cutter lever and %1 AMS units. Each stays an ordinary part you can change or remove.").arg(chain.size()),
                              l.text));
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(14);
        grid->setVerticalSpacing(8);
        grid->addWidget(words(tr("Part"), l.soft), 0, 0);
        grid->addWidget(words(tr("Goes on"), l.soft), 0, 1);
        grid->addWidget(words(tr("Values"), l.soft), 0, 2);
        int row = 1;
        const QJsonObject bridge = previewPart(QStringLiteral("cortex_bridge"));
        grid->addWidget(words(tr("Cortex Bridge"), l.text, QFont::Medium), row, 0);
        auto nowrap = [](QLabel *w) {
            w->setWordWrap(false);
            return w;
        };
        grid->addWidget(nowrap(words(tr("a free USB socket of the printer's computer"), l.soft)), row, 1);
        grid->addWidget(words(tr("serial %1 (made from this printer's ID)").arg(preview["bridge_serial"].toString()), l.soft), row++, 2);
        grid->addWidget(words(tr("Filament buffer"), l.text, QFont::Medium), row, 0);
        grid->addWidget(nowrap(words(tr("the bridge's BUFFER port"), l.soft)), row, 1);
        grid->addWidget(words(tr("OpenAMS's arrival at 65 %"), l.soft), row++, 2);
        grid->addWidget(words(tr("Filament splitter"), l.text, QFont::Medium), row, 0);
        grid->addWidget(words(tr("(on the frame)"), l.soft), row, 1);
        grid->addWidget(words(tr("one inlet for each AMS"), l.soft), row++, 2);
        // the cutter lever: where the head strikes it (Positions…)
        const QJsonObject lever = kitSet(QStringLiteral("cutter_lever"));
        grid->addWidget(words(tr("Cutter lever"), l.text, QFont::Medium), row, 0);
        grid->addWidget(words(tr("(on the head)"), l.soft), row, 1);
        auto *pos = new QVBoxLayout;
        pos->setSpacing(4);
        auto *ph = new QHBoxLayout;
        const QJsonArray y = lever["y"].toArray();
        ph->addWidget(words(tr("struck along %1 at Y %2 to %3").arg(lever["struck_along"].toString().replace('-', QChar(0x2212)).toUpper(), valueText(y.at(0)), valueText(y.at(1))), l.soft), 1);
        auto *b = button(tr("Positions…"), "small");
        b->setObjectName(QStringLiteral("hwKitPositions"));
        ph->addWidget(b);
        pos->addLayout(ph);
        auto *fields = new QWidget;
        auto *fh = new QHBoxLayout(fields);
        fh->setContentsMargins(0, 0, 0, 0);
        fh->setSpacing(5);
        auto field = [this, fh](const QString &label, const QString &key, const QString &value, const QString &tip) {
            fh->addWidget(words(label, shell::look().soft));
            auto *e = new QLineEdit(value);
            e->setObjectName(QStringLiteral("hwKitValue:cutter_lever.") + key);
            e->setFixedWidth(56);
            e->setToolTip(tip);
            connect(e, &QLineEdit::editingFinished, this, [this, e, key, value] {
                const QString t = e->text().trimmed();
                if (t == value || t.isEmpty())
                    return;
                if (key == "y0" || key == "y1") {
                    const QString a = findChild<QLineEdit *>(QStringLiteral("hwKitValue:cutter_lever.y0"))->text().trimmed();
                    const QString z = findChild<QLineEdit *>(QStringLiteral("hwKitValue:cutter_lever.y1"))->text().trimmed();
                    kitValues[QStringLiteral("cutter_lever.y")] = a + ',' + z;
                } else {
                    kitValues[QStringLiteral("cutter_lever.") + key] = t;
                }
                kitPreview();
            });
            fh->addWidget(e);
        };
        field(tr("Y"), QStringLiteral("y0"), valueText(y.at(0)), tr("Where along Y the lever meets the frame's pin: from"));
        field(tr("to"), QStringLiteral("y1"), valueText(y.at(1)), tr("... to"));
        field(tr("touch X"), QStringLiteral("touch"), valueText(lever["touch"]), tr("Where along X the lever meets the frame's pin"));
        field(tr("cut X"), QStringLiteral("home"), valueText(lever["home"]), tr("From where along X the lever is pushed far enough to cut"));
        fh->addStretch(1);
        fields->setVisible(kitValues.value(QStringLiteral("_positions")).toBool());
        connect(b, &QPushButton::clicked, this, [this, fields] {
            kitValues["_positions"] = !kitValues["_positions"].toBool();
            fields->setVisible(kitValues.value(QStringLiteral("_positions")).toBool());
        });
        pos->addWidget(fields);
        pos->addWidget(words(tr("A guess for this printer: put the same place in OpenAMS's oams.cfg."), l.softer));
        grid->addLayout(pos, row++, 2);
        grid->setColumnStretch(2, 1);
        body->addLayout(grid);
        // the AMS chain: four places, each a model or none
        auto *ch = rich(QStringLiteral("<b>%1</b>&nbsp;&nbsp;<span style=\"color: %2;\">%3</span>")
                            .arg(tr("AMS units").toHtmlEscaped(), l.soft.name(), tr("chained one behind the other, as on a Bambu Lab printer · up to 4").toHtmlEscaped()), l.text);
        ch->setContentsMargins(0, 6, 0, 0);
        body->addWidget(ch);
        const QJsonObject spools = preview["spools"].toObject();
        QStringList words4 = kitValues.value(QStringLiteral("ams")).toString(QStringLiteral("ams-2-pro")).split(',', Qt::SkipEmptyParts);
        words4.removeAll(QStringLiteral("none"));
        for (int i = 0; i < 4; i++) {
            auto *frame = new QFrame;
            frame->setObjectName(QStringLiteral("shellCard"));
            auto *h = new QHBoxLayout(frame);
            h->setContentsMargins(10, 6, 8, 6);
            h->setSpacing(10);
            auto *n = words(QString::number(i + 1), l.text, QFont::DemiBold);
            n->setFixedWidth(16);
            n->setAlignment(Qt::AlignCenter);
            h->addWidget(n);
            auto *c = new QComboBox;
            c->setObjectName(QStringLiteral("hwKitAms%1").arg(i + 1));
            c->addItem(tr("None"), QString());
            c->addItem(tr("AMS 2 Pro"), QStringLiteral("ams-2-pro"));
            c->addItem(tr("AMS HT"), QStringLiteral("ams-ht"));
            c->addItem(tr("AMS (first generation)"), QStringLiteral("ams-1"));
            const QString now = words4.value(i);
            c->setCurrentIndex(qMax(0, c->findData(now)));
            c->setEnabled(i <= words4.size());
            c->setMinimumWidth(170);
            connect(c, &QComboBox::activated, this, [this, c, i] {
                QStringList w = kitValues.value(QStringLiteral("ams")).toString(QStringLiteral("ams-2-pro")).split(',', Qt::SkipEmptyParts);
                w.removeAll(QStringLiteral("none"));
                const QString pick = c->currentData().toString();
                if (pick.isEmpty())
                    w = w.mid(0, i);        // (none here: the units behind it go too, as their cable would)
                else if (i < w.size())
                    w[i] = pick;
                else
                    w << pick;
                kitValues["ams"] = w.isEmpty() ? QStringLiteral("none") : w.join(',');
                QTimer::singleShot(0, this, [this] { kitPreview(); });
            });
            h->addWidget(c);
            if (now.isEmpty()) {
                h->addWidget(words(i == words4.size() ? tr("Nothing here yet. Choose a model to add one.") : QString(), l.softer), 1);
            } else {
                auto *on = words(i == 0 ? tr("on the buffer's 6-pin port") : tr("on AMS %1's free 6-pin port").arg(i), l.soft);
                on->setWordWrap(false);
                h->addWidget(on);
                const QString fam = now == "ams-ht" ? QStringLiteral("ams_ht") : now == "ams-1" ? QStringLiteral("ams1") : QStringLiteral("ams2");
                auto *sp = words(spools[fam].toString(), l.soft);
                h->addWidget(sp, 1);
            }
            body->addWidget(frame);
        }
        body->addWidget(words(tr("Bays are named by unit and letter: ams1a to ams1d, ams2a. You can change the spools at any time, even while printing."), l.softer));
        // the tubes
        auto *th = rich(QStringLiteral("<b>%1</b>").arg(tr("Tubes").toHtmlEscaped()), l.text);
        th->setContentsMargins(0, 6, 0, 0);
        body->addWidget(th);
        auto *tg = new QHBoxLayout;
        tg->setSpacing(8);
        double amsTube = 1000;
        for (const auto &x : preview["parts"].toArray())
            if (amsType(x.toObject()["is"].toString()) && x.toObject()["set"].toObject().contains("tube"))
                amsTube = x.toObject()["set"].toObject()["tube"].toDouble();
        const QJsonObject buf = kitSet(QStringLiteral("ams_buffer")), split = kitSet(QStringLiteral("ams_splitter"));
        tg->addWidget(words(tr("Each AMS to the splitter"), l.soft));
        tg->addWidget(tubeBox(QStringLiteral("ams1.tube"), kitValues.value(QStringLiteral("ams1.tube")).toString().isEmpty() ? amsTube : kitValues.value(QStringLiteral("ams1.tube")).toString().toDouble(), QStringLiteral("hwKitTubeAms")));
        tg->addSpacing(8);
        tg->addWidget(words(tr("Splitter to buffer"), l.soft));
        tg->addWidget(tubeBox(QStringLiteral("ams_splitter.tube"), split.contains("tube") ? split["tube"].toDouble() : 150, QStringLiteral("hwKitTubeSplit")));
        tg->addSpacing(8);
        tg->addWidget(words(tr("Buffer to head"), l.soft));
        tg->addWidget(tubeBox(QStringLiteral("ams_buffer.tube"), buf.contains("tube") ? buf["tube"].toDouble() : 450, QStringLiteral("hwKitTubeBuffer")));
        tg->addStretch(1);
        body->addLayout(tg);
        body->addWidget(words(tr("Chosen lengths, not measured: OpenAMS measures the path itself when you run OAMS_CALIBRATE_PTFE_LENGTH."), l.softer));
        // how it runs: simulated only, and why
        auto *rh = new QHBoxLayout;
        rh->setSpacing(8);
        rh->addWidget(rich(QStringLiteral("<b>%1</b>").arg(tr("Run").toHtmlEscaped()), l.text));
        auto *sim = button(tr("Simulated"), "pick", "hw");
        sim->setCheckable(true);
        sim->setChecked(true);
        sim->setEnabled(false);
        auto *emu = button(tr("Emulated"), "pick", "hw");
        emu->setEnabled(false);
        rh->addWidget(sim);
        rh->addWidget(emu);
        rh->addStretch(1);
        body->addLayout(rh);
        body->addWidget(words(tr("Simulated: scribbler answers as the bridge and its AMS units do, following OpenAMS's published protocol. "
                                 "There's no emulated choice: the bridge's own firmware is encrypted, and the AMS units' firmware is Bambu Lab's."), l.soft));
        if (!previewError.isEmpty())
            refuse(previewError);
        auto *n = new QFrame;
        n->setObjectName(QStringLiteral("shellNote"));
        auto *nh = new QHBoxLayout(n);
        nh->setContentsMargins(12, 8, 12, 8);
        nh->addWidget(words(tr("printer.cfg isn't changed. Install OpenAMS on the printer as you would on a real one: its installer finds the bridge, "
                               "asks each AMS what it is and writes oams.cfg. Then set the cutter's place in oams.cfg."), l.noteText), 1);
        body->addWidget(n);
        left->setText(v.running() ? tr("The bridge and its AMS units are plugged in at once; the filament reaches the head after the next restart.")
                                  : tr("It takes effect at the printer's next start."));
        left->setTextFormat(Qt::PlainText);
        left->setWordWrap(true);
        footButtons(previewError.isEmpty(), tr("Add the kit"), [this] { addKit(); });
    }

    // a Cortex Bridge alone (with its buffer and the splitter), or an AMS at the end of the chain
    void oamsPart()
    {
        step = 3;
        const shell::Look l = shell::look();
        setTitle(tr("Add: %1").arg(item.name));
        setRight(QString());
        clearBody();
        refuse(QString());
        const QJsonObject o = v.data["openams"].toObject();
        QString word;
        if (bridgeType(item.type)) {
            word = QStringLiteral("openams-bridge");
            body->addWidget(words(tr("Adds the Cortex Bridge in a free USB socket of the printer's computer, with Bambu's filament buffer on its BUFFER port "
                                     "and a filament splitter on the frame. Add AMS units behind it afterwards, and a cutter lever on the head: OpenAMS cuts at every tool change."),
                                  l.text));
        } else {
            word = item.type.section('/', -1).remove(QStringLiteral("bambu-"));
            const QJsonArray units = o["units"].toArray();
            const int n = int(units.size());
            const QString name = [&] {
                for (int i = 1;; i++)
                    if (v.part(QStringLiteral("ams%1").arg(i)).isEmpty())
                        return QStringLiteral("ams%1").arg(i);
            }();
            body->addWidget(words(tr("Adds the %1 at the end of the chain, as %2.").arg(modelName(item.type), name), l.text));
            auto *form = new QFormLayout;
            form->setHorizontalSpacing(16);
            form->addRow(tr("Goes on"), words(n == 0 ? tr("the buffer's 6-pin AMS port") : tr("the free 6-pin port of %1 (%2)").arg(units.last().toObject()["name"].toString(), units.last().toObject()["model"].toString()), l.text));
            form->addRow(tr("Its bays"), words(item.type.endsWith(QLatin1String("ams-ht")) ? tr("1 spool of Bambu PETG Basic, with its tag") : tr("4 spools of Bambu PLA Basic with tags (red, black, white, grey)"), l.text));
            form->addRow(tr("Tube"), words(tr("1000 mm to the splitter (you can change it afterwards)"), l.text));
            body->addLayout(form);
            body->addWidget(words(tr("Its control words begin with its name: %1a=… for its first bay.").arg(name), l.softer));
        }
        body->addWidget(words(tr("printer.cfg isn't changed: OpenAMS's installer writes oams.cfg."), l.soft));
        body->addWidget(words(v.running() ? tr("The running printer sees it at once, as when its cable goes in.") : tr("It takes effect at the printer's next start."), l.soft));
        left->setText(steps(3));
        footButtons(true, tr("Add"), [this, word] {
            send(id, QJsonObject{{"op", "add-words"}, {"words", QJsonArray{word}}}, [this](const QJsonObject &r) {
                if (onDone)
                    onDone(r);
                accept();
            });
        });
    }

    // where a kit's part goes: its place, or a choice between the kit's places
    QHBoxLayout *kitWhere(const QJsonObject &p)
    {
        const shell::Look l = shell::look();
        auto *h = new QHBoxLayout;
        const QJsonArray choices = p["choices"].toArray();
        const QString on = p["on"].toString();
        if (choices.size() > 1) {
            const QString b = on.section('.', 0, 0);
            h->addWidget(words(v.boardName(b) + QStringLiteral(" ·"), l.text));
            auto *c = new QComboBox;
            c->setObjectName(QStringLiteral("hwKitPlace:") + p["name"].toString());
            for (int i = 0; i < choices.size(); i++) {
                const QString w = choices[i].toString();
                QString used;
                for (const QJsonObject &q : v.parts())
                    if (v.on(q) == w && q["enabled"].toBool(true))
                        used = v.partName(q);
                c->addItem(tr("%1 (%2)").arg(w.section('.', -1), !used.isEmpty() ? tr("used by %1").arg(used) : i == 0 ? tr("the kit's cable") : tr("free")), w);
            }
            c->setCurrentIndex(qMax(0, c->findData(refusedPart == p["name"].toString() ? refusedOn : on)));
            connect(c, &QComboBox::activated, this, [this, c, name = p["name"].toString()] {
                kitValues[name + QStringLiteral(".on")] = c->currentData().toString();
                kitPreview();
            });
            h->addWidget(c);
        } else if (on.isEmpty()) {
            h->addWidget(words(p["is"].toString() == "filament/struck-lever" ? tr("(on the head)") : tr("(on the frame)"), l.soft));
        } else {
            QJsonObject q = p;
            const QString hp = on.section('.', 0, 0);
            QString text = v.board(hp).isEmpty() ? tr("on the cable's %1").arg(on.section('.', 1)) : v.whereWords(q);
            const QJsonObject c = v.connector(on);
            QString pins;
            for (const auto &x : c["pins"].toArray())
                pins += x.toString().section(' ', -1) + ' ';
            h->addWidget(rich(QStringLiteral("%1 %2").arg(text.toHtmlEscaped(), k(pins.trimmed()))));
        }
        h->addStretch(1);
        return h;
    }

    // a kit's part's values: the lever's window and heights (editable), the switch's level, the cable's line
    QVBoxLayout *kitValuesOf(const QJsonObject &p)
    {
        const shell::Look l = shell::look();
        auto *v2 = new QVBoxLayout;
        v2->setSpacing(3);
        const QString is = p["is"].toString(), name = p["name"].toString();
        const QJsonObject set = p["set"].toObject();
        if (p["takes"].toBool()) {
            v2->addWidget(words(tr("uses the head's own filament sensor · filament present when %1").arg(set["present"].toString(QStringLiteral("low"))), l.soft));
        } else if (is == "filament/struck-lever") {
            auto *h = new QHBoxLayout;
            h->setSpacing(5);
            auto field = [this, h, name](const QString &label, const QString &key, const QString &value) {
                if (!label.isEmpty())
                    h->addWidget(words(label, shell::look().soft));
                auto *e = new QLineEdit(value);
                e->setObjectName(QStringLiteral("hwKitValue:%1.%2").arg(name, key));
                e->setFixedWidth(62);
                connect(e, &QLineEdit::editingFinished, this, [this, e, name, key, value] {
                    if (e->text().trimmed() == value)
                        return;
                    QString t = e->text().trimmed();
                    if (key == "x") {
                        // the window's two ends, from the two fields
                        const QString other = findChild<QLineEdit *>(QStringLiteral("hwKitValue:%1.x1").arg(name))->text().trimmed();
                        t = t + ',' + other;
                    } else if (key == "x1") {
                        const QString first = findChild<QLineEdit *>(QStringLiteral("hwKitValue:%1.x").arg(name))->text().trimmed();
                        kitValues[name + QStringLiteral(".x")] = first + ',' + t;
                        return kitPreview();
                    }
                    kitValues[name + '.' + key] = t;
                    kitPreview();
                });
                h->addWidget(e);
            };
            const QJsonArray x = set["x"].toArray();
            field(QStringLiteral("X"), QStringLiteral("x"), valueText(x.at(0)));
            h->addWidget(words(QStringLiteral("–"), l.soft));
            field(QString(), QStringLiteral("x1"), valueText(x.at(1)));
            field(tr("touch Y"), QStringLiteral("touch"), valueText(set["touch"]));
            field(tr("home Y"), QStringLiteral("home"), valueText(set["home"]));
            h->addStretch(1);
            v2->addLayout(h);
            if (!p["guessed"].toArray().isEmpty()) {
                auto *t = new Tags({{Tag::Draft, tr("assumed for %1").arg(modelWord())}});
                t->setToolTip(preview["note"].toString());
                v2->addWidget(t);
            }
        } else if (is == "filament/cutter-switch") {
            const QJsonArray choices = p["choices"].toArray();
            v2->addWidget(words(tr("closed at home, %1").arg(set["rest"].toString() == "low" ? tr("high") : tr("low")), l.soft));
            if (choices.size() > 1) {
                const QString on = p["on"].toString();
                QStringList others;
                for (const auto &c : choices)
                    if (c.toString() != on)
                        others << c.toString().section('.', -1);
                v2->addWidget(words(on == choices[0].toString() ? tr("or %1: the kit's other choice").arg(others.join(QStringLiteral(", ")))
                                                                : tr("%1 is where the kit's cable goes").arg(choices[0].toString().section('.', -1)), l.softer));
            }
        } else if (is.startsWith(QStringLiteral("adapter/"))) {
            v2->addWidget(words(tr("USB to RS-485, %1 baud").arg(valueText(set["baud"])), l.soft));
        } else {
            QStringList vals;
            for (auto it = set.begin(); it != set.end(); ++it)
                vals << QStringLiteral("%1 %2").arg(human(it.key()).toLower(), valueText(it.value()));
            v2->addWidget(words(vals.join(QStringLiteral(" · ")), l.soft));
        }
        return v2;
    }

    // a refusal of the kit's choices, with the ways out: the kit's other place, or the part in the way taken out
    QWidget *kitRefusal()
    {
        const shell::Look l = shell::look();
        auto *band = new QFrame;
        band->setObjectName(QStringLiteral("shellBad"));
        auto *h = new QHBoxLayout(band);
        h->setContentsMargins(12, 9, 12, 9);
        h->setSpacing(10);
        // the part in the way: one of the printer's own on a place the kit's choices name
        const QJsonObject sw = previewPart(QStringLiteral("cutter_switch"));
        QString chosen = !refusedOn.isEmpty() ? refusedOn : kitValues[sw["name"].toString() + QStringLiteral(".on")].toString(sw["on"].toString());
        if (chosen.isEmpty() && !sw["choices"].toArray().isEmpty())
            chosen = sw["choices"].toArray()[0].toString();
        QJsonObject inWay;
        for (const QJsonObject &q : v.parts())
            if (v.on(q) == chosen && q["kit"].toString().isEmpty())
                inWay = q;
        QString other;
        for (const auto &c : sw["choices"].toArray())
            if (c.toString() != chosen && other.isEmpty())
                other = c.toString();
        QString said = previewError;
        if (!inWay.isEmpty())
            said = tr("%1 · %2 is used by your %3. Choose %4, or remove the %3.").arg(v.boardName(chosen.section('.', 0, 0)), chosen.section('.', -1), v.partName(inWay),
                                                                                       other.section('.', -1));
        auto *t = words(QStringLiteral("! ") + said, l.badText);
        t->setToolTip(previewError);
        t->setObjectName(QStringLiteral("hwKitRefusal"));
        h->addWidget(t, 1);
        if (!other.isEmpty()) {
            auto *b = button(tr("Choose %1").arg(other.section('.', -1)), "small");
            connect(b, &QPushButton::clicked, this, [this, sw, other] {
                kitValues[sw["name"].toString(QStringLiteral("cutter_switch")) + QStringLiteral(".on")] = other;
                kitPreview();
            });
            h->addWidget(b);
        }
        if (!inWay.isEmpty()) {
            auto *b = button(tr("Remove the %1").arg(v.partName(inWay)), "bad");
            const QString pid = inWay["id"].toString();
            connect(b, &QPushButton::clicked, this, [this, pid] {
                send(id, QJsonObject{{"op", "remove"}, {"part", pid}}, [this](const QJsonObject &r) {
                    if (onDone)
                        onDone(r);
                    // (the page's view of the file is read again with the kit's preview)
                    const QByteArray i = id.toUtf8();
                    v.data = take(nvm_hw_file_json(i.constData()));
                    kitPreview();
                });
            });
            h->addWidget(b);
        }
        return band;
    }

    void addKit()
    {
        QJsonObject vals;
        for (auto it = kitValues.begin(); it != kitValues.end(); ++it)
            if (!it.key().startsWith('_'))
                vals[it.key()] = it.value();
        send(id, QJsonObject{{"op", "add-kit"}, {"kit", item.kit}, {"values", vals}}, [this](const QJsonObject &r) {
            const QJsonObject sw = previewPart(QStringLiteral("cutter_switch"));
            added = sw.isEmpty() ? QString() : sw["name"].toString();
            // (said in the sheet's own words, not the library's)
            int own = 0;
            bool takes = false;
            for (const auto &x : preview["parts"].toArray())
                x.toObject()["takes"].toBool() ? (void)(takes = true) : (void)own++;
            QJsonObject said = r;
            said["lines"] = QJsonArray{takes ? tr("Added the %1: %2 parts, and it took over the head's own filament sensor.").arg(item.name).arg(own)
                                       : item.kit == QLatin1String("openams/cortex-bridge") ? tr("Added %1: %2 parts.").arg(item.name).arg(own)
                                                                                            : tr("Added the %1: %2 parts.").arg(item.name).arg(own)};
            if (onDone)
                onDone(said);
            accept();
        });
    }
};

} // namespace hwk
