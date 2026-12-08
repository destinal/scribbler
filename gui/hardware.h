// The manager's Hardware page.
//
// A printer on its own hardware file (hw-netlist-design.md, format 3: `scribbler hw ID ...`) gets
// HardwarePage's editable view: the config check's findings at the top in plain sentences, the
// controller chips' run mode (emulated or simulated), a tree on the left (boards > chips > parts,
// plain names first) and the chosen thing's detail on the right - what it is, where it is
// plugged, its values with unit and range, its note - with Move, "Disable, but keep it here" and
// Take it out; Add a part, Undo and a short history above. Every change is one command of the
// core (nvm_hw_do_json) written into the file in place; it takes effect at the printer's next
// start, which the page says. Nothing here writes the printer's printer.cfg.
//
// A printer with no hardware file - one made by an earlier version and not started since - gets one
// at its next start (hw::netlist::adopt: its model's template, or a file drafted from its
// printer.cfg). Until then the page says so, with "Make the hardware file…": what would differ
// first (`hw ID adopt --dry-run`), then the file. The page that showed such a printer's hardware
// read-only (Legacy) is gone.
#pragma once
#include "widgets.h"
#include "shell.h"
#include "settings.h"
#include "holdertable.h"
#include "klipperrestart.h"

// A splitter of the Hardware page: its handles a little wider, and shown as a line under the mouse
inline void hwSplitterLook(QSplitter *s)
{
    const shell::Look l = shell::look();
    s->setHandleWidth(9);
    s->setStyleSheet(QStringLiteral("QSplitter::handle:vertical { background: transparent; margin: 3px 40%; border-radius: 1px; }"
                                    "QSplitter::handle:vertical:hover, QSplitter::handle:vertical:pressed { background: %1; }")
                         .arg(shell::blend(l.line, l.text, 0.35).name()));
}

// ---------------------------------------------------------------------------------------------
// The editable page

namespace hwui {

// "model_fan" -> "Model fan"
inline QString human(const QString &id)
{
    QString s = id;
    s.replace('_', ' ');
    return s.isEmpty() ? s : s.left(1).toUpper() + s.mid(1);
}

// "Nebula Pad (Ingenic X2000E)" -> "Nebula Pad"
inline QString bare(const QString &name)
{
    const int at = name.indexOf(QStringLiteral(" ("));
    return at > 0 ? name.left(at) : name;
}

// The two words, as everywhere
inline QString emulatedMeans() { return QObject::tr("Emulated: runs the device's actual firmware in an emulated processor. Most accurate, heavier."); }
inline QString simulatedMeans() { return QObject::tr("Simulated: scribbler's own translation of the firmware's code into its engine. Fast; only as accurate as our translation."); }

inline void explainRunModes(QWidget *parent)
{
    QMessageBox::information(parent, QObject::tr("Emulated or simulated"),
        QObject::tr("<p><b>Emulated</b>: the chip runs the device's actual firmware in an emulated processor. The most accurate; "
                    "heavier - about one CPU core of this computer per chip.</p>"
                    "<p><b>Simulated</b>: scribbler's own translation of the firmware's code into its engine. Fast; only as "
                    "accurate as our translation.</p>"
                    "<p>The printer's own computer (Linux, Klipper, the screen) is always emulated. New printers start with "
                    "their controller chips simulated where that has been tested through a full print; any chip can be switched. "
                    "While the printer runs you can switch a chip right away (Klipper then loses it until you restart Klipper, "
                    "as with a real chip that is reset) or at the printer's next start.</p>"));
}

// A row of the tree: a name, a quiet word at its right, indented by its depth
class Row : public QAbstractButton
{
public:
    QString key, name, tag;
    int depth = 0;
    bool head = false, off = false, warn = false, amberTag = false;

    Row()
    {
        setCheckable(true);
        setAutoExclusive(false);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return {200, qMax(28, fontMetrics().height() + 10)}; }
    QSize minimumSizeHint() const override { return {120, sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0, 1, 0, -1);
        if (isChecked() || underMouse()) {
            p.setPen(Qt::NoPen);
            p.setBrush(isChecked() ? l.picked : l.over);
            p.drawRoundedRect(r, 6, 6);
        }
        if (hasFocus()) {
            p.setPen(QPen(l.mark, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        }
        QFont small = font();
        small.setPixelSize(l.small());
        const int tagW = tag.isEmpty() ? 0 : QFontMetrics(small).horizontalAdvance(tag) + 10;
        int x = 10 + depth * 20;
        if (warn) {
            p.setPen(Qt::NoPen);
            p.setBrush(l.dotWait);
            p.drawEllipse(QPointF(x + 4, r.center().y()), 4, 4);
            x += 14;
        }
        QFont f = font();
        f.setWeight(head ? QFont::DemiBold : QFont::Normal);
        p.setFont(f);
        p.setPen(off ? l.softer : l.text);
        const int w = width() - x - tagW - 10;
        p.drawText(QRect(x, 0, w, height()), Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(f).elidedText(name, Qt::ElideRight, w));
        if (!tag.isEmpty()) {
            p.setFont(small);
            p.setPen(amberTag ? l.waitText : l.softer);
            p.drawText(QRect(width() - tagW - 10, 0, tagW, height()), Qt::AlignRight | Qt::AlignVCenter, tag);
        }
    }
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
};

// what the page's own buttons look like (beside shell::sheet's)
inline QString sheet(const shell::Look &l)
{
    return QStringLiteral(
        "QPushButton[hw=\"pick\"] { background: transparent; color: %1; border: 1px solid %2; border-radius: 6px; padding: 0 12px; min-height: 30px; font-weight: 500; }"
        "QPushButton[hw=\"pick\"]:hover, QPushButton[hw=\"pick\"]:focus { border-color: %3; }"
        "QPushButton[hw=\"pick\"]:checked { background: %4; color: %5; border-color: %3; }"
        "QPushButton[hw=\"pick\"]:disabled { color: %6; border-color: %7; }"
        "QPushButton[hw=\"danger\"] { background: transparent; color: %8; border: 1px solid %9; border-radius: 6px; padding: 0 14px; min-height: 34px; }"
        "QPushButton[hw=\"danger\"]:hover, QPushButton[hw=\"danger\"]:focus { border-color: %8; }"
        "QPushButton[hw=\"danger\"]:disabled { color: %6; border-color: %7; }"
        "QFrame#hwOk { background: %10; border: 1px solid %11; border-radius: 8px; }")
        .arg(l.soft.name(), shell::blend(l.line, l.text, 0.25).name(), l.mark.name(), l.picked.name(), l.text.name(), l.softer.name(), l.line.name(),
             (l.dark ? QColor(0xff, 0xb4, 0xa8) : QColor(0xa3, 0x2a, 0x1c)).name(), (l.dark ? QColor(0x6b, 0x3a, 0x34) : QColor(0xd9, 0xa0, 0x98)).name(),
             l.okBack.name(), shell::blend(l.okBack, l.okText, 0.3).name());
}

} // namespace hwui

#include "hwedit.h"

class HardwarePage : public QWidget
{
public:
    std::function<void()> onChanged;        // something of the printer was changed (the list and the status follow)
    std::function<void()> onRestart;        // "Restart now": the printer switched off and on again (set by the window)
    // (the window says when that restart begins and how it ended: what waited is in the printer now)
    void restarting() { say(tr("Restarting the printer…")); }
    void restarted(bool ok)
    {
        if (!ok) {
            say(QString());
            return;
        }
        waiting = 0;
        waitingParts.clear();
        changedWhileRunning = false;
        say(tr("Restarted: the printer runs with its hardware file as it is now."));
        build();
    }
    std::function<void(const QString &)> onChipDetails;     // a chip's "Details": the printer's Chips view on it (set by the window)
    // the printer runs from its own hardware file (the window hides the Mods pane for it: its add-ons are parts here)
    bool onHardwareFile() const { return adopted(); }

    explicit HardwarePage(QWidget *parent = nullptr) : QWidget(parent)
    {
        const shell::Look l = shell::look();
        setStyleSheet(shell::sheet(l) + hwui::sheet(l));
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(6, 6, 6, 4);
        v->setSpacing(10);
        // the config check's card above, everything else below, in a splitter the user can drag: a long list of
        // findings scrolls in its share (at most about half the page at first; what the user drags it to is kept)
        // and the tree below keeps several rows
        pageSplit = new QSplitter(Qt::Vertical);
        pageSplit->setChildrenCollapsible(false);
        hwSplitterLook(pageSplit);
        checkArea = bareScroll();
        auto *checkBox = new QWidget;
        checkLay = new QVBoxLayout(checkBox);
        checkLay->setContentsMargins(0, 0, 0, 0);
        checkLay->setSpacing(10);
        checkArea->setWidget(checkBox);
        checkArea->hide();
        pageSplit->addWidget(checkArea);
        auto *lower = new QWidget;
        auto *lv = new QVBoxLayout(lower);
        lv->setContentsMargins(0, 0, 0, 0);
        lv->setSpacing(10);
        top = new QVBoxLayout;
        top->setSpacing(10);
        lv->addLayout(top);
        body = new QStackedWidget;
        lv->addWidget(body, 1);
        pageSplit->addWidget(lower);
        pageSplit->setStretchFactor(0, 0);
        pageSplit->setStretchFactor(1, 1);
        connect(pageSplit, &QSplitter::splitterMoved, this, [this] {
            QSettings().setValue(QStringLiteral("hardware/editable/findings-height"), pageSplit->sizes().value(0));
        });
        v->addWidget(pageSplit, 1);
        // the editable view (hwedit.h): the strip, the toolbar, the tree beside the detail, the lower tabs
        editor = new hwk::Editor;
        editor->hooks.run = [this](const QJsonObject &op, std::function<void(const QJsonObject &)> then, const QString &field, const QString &typed) { run(op, then, field, typed); };
        editor->hooks.setRun = [this](const QString &chip, const QString &kind) { setRun(chip, kind); };
        editor->hooks.chipDetail = [this](QVBoxLayout *v, const QString &b, const QString &c) { chipDetail(v, b, c); };
        editor->hooks.explain = [this] { hwui::explainRunModes(this); };
        editor->hooks.restart = [this] { restartNow(); };
        editor->hooks.changed = [this] {
            if (onChanged)
                onChanged();
        };
        editor->hooks.refetch = [this] { fetch(true); };
        // (a change made in one of the editor's sheets while the printer runs: it waits for a restart)
        editor->hooks.pending = [this](const QString &part) {
            if (!running())
                return;
            changedWhileRunning = true;
            waiting++;
            if (!part.isEmpty())
                waitingParts.insert(part);
        };
        body->addWidget(editor);
        body->addWidget(new QWidget);      // (a printer with no hardware file yet: the top says so, nothing below)
        said = new shell::OneLine;      // (what the last command said: one line, the whole of it as its tip)
        said->setFixed(true);
        said->hide();
        v->addWidget(said);
        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { fetch(false); });
        timer->start(4000);
    }

    // The printer's hardware, fetched anew
    void load(const QString &printer)
    {
        if (printer != id) {
            id = printer;
            data = chips = QJsonObject();
            picked.clear();
            openMore.clear();
            changedWhileRunning = false;
            waiting = 0;
            waitingParts.clear();
            editor->reset(printer);
            say(QString());
            build();
        }
        fetch(true);
    }

    // For pictures and tests (the manager's play word "hw"): "select KEY" (a row: board:ID, chip:BOARD.ID,
    // part:ID, mech), "click TEXT" (the page's button of that text), "field KEY VALUE" (a value of the chosen part,
    // as typed and left), "more KEY" (a "More" opened or closed), "reload", "adopt" (Make the hardware
    // file…); on a printer on its hardware file also the editor's words (hwedit.h Editor::play: lower, filter,
    // view, fold, open, add, move, replace, swap, lines, rename, remove, disable, removekit, changes, correction,
    // handdiff, fixall, showfile, menu, closemenu, sheet, shot)
    void play(const QString &what, const QString &arg)
    {
        if (adopted() && editor->play(what, arg))
            return;
        if (what == "select") {
            pick(arg);
        } else if (what == "click") {
            for (QAbstractButton *b : findChildren<QAbstractButton *>())
                if (b->isVisible() && b->isEnabled() && QString(b->text()).remove('&') == arg) {
                    b->click();
                    break;
                }
        } else if (what == "field") {
            const QString key = arg.section(' ', 0, 0), value = arg.section(' ', 1);
            if (QWidget *w = findChild<QWidget *>(QStringLiteral("hwField:") + key)) {
                if (auto *s = qobject_cast<QDoubleSpinBox *>(w)) {
                    s->setFocus();
                    s->setValue(value.toDouble());
                    emit s->editingFinished();
                } else if (auto *c = qobject_cast<QComboBox *>(w)) {
                    c->setCurrentIndex(c->findText(value));
                    emit c->activated(c->currentIndex());
                } else if (auto *e = qobject_cast<QLineEdit *>(w)) {
                    e->setText(value);
                    emit e->editingFinished();
                }
            }
        } else if (what == "more") {
            openMore.contains(arg) ? (void)openMore.remove(arg) : (void)openMore.insert(arg);
            build();
        } else if (what == "reload") {
            fetch(true);
        } else if (what == "adopt") {
            makeFile();
        } else if (what == "shot") {
            if (QScreen *s = QGuiApplication::primaryScreen())
                s->grabWindow(0).save(arg);
        }
    }

protected:
    void showEvent(QShowEvent *e) override
    {
        QWidget::showEvent(e);
        fetch(false);
    }

private:
    // ---- small things

    // the config check's share of the page: all of it when it fits, at most what the user dragged it to (else
    // about half the page), and never so much that the tree has fewer than its rows
    void fitCheck()
    {
        if (checkArea->isHidden())
            return;
        QWidget *inner = checkArea->widget();
        const int w = checkArea->viewport()->width();
        const int want = (inner->hasHeightForWidth() ? inner->heightForWidth(w) : inner->sizeHint().height()) + 2;
        const int total = pageSplit->height();
        if (total <= 0)
            return;
        const int lowMin = pageSplit->widget(1)->minimumSizeHint().height();
        const int dragged = QSettings().value(QStringLiteral("hardware/editable/findings-height"), 0).toInt();
        int h = qMin(want, dragged > 0 ? dragged : total * 45 / 100);
        h = qMax(qMin(h, total - lowMin - pageSplit->handleWidth()), qMin(want, 48));
        if (pageSplit->sizes().value(0) != h)
            pageSplit->setSizes({h, total - h - pageSplit->handleWidth()});
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        QTimer::singleShot(0, this, [this] { fitCheck(); });
    }

private:
    static QScrollArea *bareScroll()
    {
        auto *a = new QScrollArea;
        a->setWidgetResizable(true);
        a->setFrameShape(QFrame::NoFrame);
        a->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        a->viewport()->setAutoFillBackground(false);
        const shell::Look l = shell::look();
        a->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; }"
            "QScrollBar:vertical { background: transparent; width: 8px; margin: 0; border: 0; }"
            "QScrollBar::handle:vertical { background: %1; border-radius: 4px; min-height: 28px; }"
            "QScrollBar::handle:vertical:hover { background: %2; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }")
            .arg(shell::blend(l.card, l.text, 0.22).name(), shell::blend(l.card, l.text, 0.38).name()));
        return a;
    }

    static QLabel *words(const QString &text, const QColor &color, int weight = QFont::Normal, double scale = 1)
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

    static QPushButton *button(const QString &text, const char *kind, const char *prop = "shell")
    {
        auto *b = new QPushButton(text);
        b->setProperty(prop, kind);
        b->setCursor(Qt::PointingHandCursor);
        return b;
    }

    static void clear(QLayout *l)
    {
        while (QLayoutItem *it = l->takeAt(0)) {
            if (it->widget())
                it->widget()->deleteLater();
            if (it->layout())
                clear(it->layout());
            delete it;
        }
    }

    // What a command said, as one line: its first line without the command-line hints (the whole as the tip);
    // a refusal is shown whole, in amber
    void say(const QString &text, bool bad = false)
    {
        QString line = text.section('\n', 0, 0);
        if (!bad) {
            static const QRegularExpression hint(QStringLiteral("\\s*([;(]\\s*[^;(`]*)?`scribbler [^`]*`.*$"));
            line.remove(hint);
            line = line.trimmed();
            if (!line.isEmpty())
                line = line.left(1).toUpper() + line.mid(1);
        } else {
            line = text.simplified();
        }
        said->setColor(bad ? shell::look().waitText : shell::look().soft);
        said->setText(line);
        said->setToolTip(text);
        said->setVisible(!line.isEmpty() && !adopted());
        editor->say(line, bad);
    }

    // ---- what there is

    bool adopted() const { return data["adopted"].toBool(); }
    QJsonObject file() const { return data["hardware_file"].toObject(); }
    bool running() const { return data["running"].toBool(); }

    QJsonObject part(const QString &pid) const
    {
        for (const char *list : {"parts", "disabled"})
            for (const auto &v : file()[QLatin1String(list)].toArray())
                if (v.toObject()["id"].toString() == pid)
                    return v.toObject();
        return {};
    }

    // every part, those in the machine first
    QList<QJsonObject> parts() const
    {
        QList<QJsonObject> out;
        for (const char *list : {"parts", "disabled"})
            for (const auto &v : file()[QLatin1String(list)].toArray())
                out << v.toObject();
        return out;
    }

    // the board or chip that is disabled and took this with it (a part's id, "board", or "board.chip"): its name, or nothing
    QString wentWith(const QString &what, bool isPart) const
    {
        for (const auto &v : file()["off"].toArray()) {
            const QJsonObject o = v.toObject();
            if (isPart) {
                for (const auto &p : o["parts"].toArray())
                    if (p.toString() == what)
                        return o["chip"].isString() ? chipName(o["board"].toString(), o["chip"].toString()) : boardName(o["board"].toString());
            } else if (o["chip"].isNull() && what.startsWith(o["board"].toString() + '.')) {
                return boardName(o["board"].toString());
            }
        }
        return {};
    }
    bool boardOff(const QString &b) const { return file()["boards"].toObject()[b].toObject()["enabled"].isBool() && !file()["boards"].toObject()[b].toObject()["enabled"].toBool(); }
    bool chipOff(const QString &b, const QString &c) const
    {
        for (const auto &v : file()["off"].toArray())
            if (v.toObject()["board"].toString() == b && v.toObject()["chip"].toString() == c)
                return true;
        return false;
    }

    QString boardName(const QString &b) const
    {
        const QJsonObject o = file()["boards"].toObject()[b].toObject();
        return o["name"].isString() ? hwui::bare(o["name"].toString()) : hwui::human(b);
    }
    QString chipName(const QString &, const QString &c) const { return tr("Controller chip %1").arg(c); }

    // A part's plain name: the core's "label" - the file's own where it gives one, else made there from
    // what the part is and does ("X motor", "Hot end heater", "Bed thermistor")
    QString partName(const QJsonObject &p) const
    {
        const QString label = p["label"].toString().trimmed();
        return label.isEmpty() ? hwui::human(p["id"].toString()) : label;
    }

    // the connectors and free pins, as the core lists them
    QJsonObject connector(const QString &where) const
    {
        for (const auto &v : data["choices"].toObject()["connectors"].toArray())
            if (v.toObject()["where"].toString() == where)
                return v.toObject();
        return {};
    }

    // "main.X_MOTOR" -> ("main", "mcu"); "main.mcu.PA8" -> the same; a part on no one chip: ("main", "")
    QPair<QString, QString> placeOf(const QJsonObject &p) const
    {
        QString on = p["on"].toString();
        if (p["on"].isObject() && !p["on"].toObject().isEmpty())
            on = p["on"].toObject().begin().value().toString();
        const QStringList w = on.split('.');
        if (w.size() == 3)
            return {w[0], w[1]};
        return {w.value(0), connector(on)["chip"].toString()};
    }

    // where a part is plugged, in words
    QString whereWords(const QJsonValue &on) const
    {
        if (on.isObject()) {
            QStringList all;
            const QJsonObject o = on.toObject();
            for (auto it = o.begin(); it != o.end(); ++it)
                all << QStringLiteral("%1: %2").arg(it.key(), whereWords(it.value()));
            return all.join(QStringLiteral(" · "));
        }
        const QStringList w = on.toString().split('.');
        if (w.size() == 3)
            return tr("%1 · pin %2 of chip %3").arg(boardName(w[0]), w[2], w[1]);
        if (w.size() == 2)
            return tr("%1 · socket %2").arg(boardName(w[0]), w[1]);
        return on.toString();
    }

    QJsonObject tweakChip(const QString &name) const
    {
        for (const auto &v : chips["chips"].toArray())
            if (v.toObject()["name"].toString() == name)
                return v.toObject();
        return {};
    }

    // each controller chip: (board, chip, family, run mode or "" while disabled)
    struct Chip {
        QString board, name, family, run;
    };
    QList<Chip> chipList() const
    {
        QList<Chip> out;
        if (adopted()) {
            for (const auto &v : data["choices"].toObject()["pins"].toArray()) {
                const QJsonObject c = v.toObject();
                Chip chip{c["board"].toString(), c["chip"].toString(), c["family"].toString(), QString()};
                for (const auto &r : file()["chips"].toArray())
                    if (r.toObject()["board"].toString() == chip.board && r.toObject()["name"].toString() == chip.name)
                        chip.run = r.toObject()["run"].toString();
                out << chip;
            }
        } else {
            for (const auto &v : chips["chips"].toArray())
                out << Chip{QString(), v.toObject()["name"].toString(), v.toObject()["family"].toString(), v.toObject()["kind"].toString()};
        }
        return out;
    }

    QJsonArray findings() const { return file()["config_check"].toObject()["findings"].toArray(); }

    // ---- reading

    void fetch(bool now)
    {
        if (id.isEmpty() || (!now && (busy || !isVisible() || !window()->isVisible())))
            return;
        if (asking) {
            again = again || now;       // (asked for while one is on its way: once more after it)
            return;
        }
        asking = true;
        const QByteArray i = id.toUtf8();
        const QString asked = id;
        const int from = changes;
        async(this, [i] { return QJsonObject{{"hw", take(nvm_hw_file_json(i.constData()))}, {"tweaks", take(nvm_tweaks_json(i.constData()))}}; },
              [this, asked, now, from](const QJsonObject &r) {
            asking = false;
            // (read while the file was being changed, or before a change that is asked to be shown: read again)
            if (asked != id || from != changes || again) {
                again = false;
                return fetch(true);
            }
            const QJsonObject hw = r["hw"].toObject(), tw = r["tweaks"].toObject();
            if (hw == data && tw["chips"] == chips["chips"])
                return;
            // (a look by the clock does not take a value being typed from under the fingers)
            if (!now && editor->editing() && !data.isEmpty() && hw["adopted"] == data["adopted"])
                return;
            data = hw;
            chips = tw;
            if (!running()) {
                changedWhileRunning = false;
                waiting = 0;
                waitingParts.clear();
            }
            build();
        });
    }

    // ---- changing

    // One command on the hardware file; what it says is shown under the page
    // (field, typed: the command sets that one value of the part shown - a refusal is then said under its
    // field, which keeps what was typed, and no box comes up)
    void run(const QJsonObject &op, std::function<void(const QJsonObject &)> then = nullptr, const QString &field = QString(), const QString &typed = QString())
    {
        if (busy)
            return;
        busy = true;
        changes++;
        const QByteArray i = id.toUtf8(), o = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [i, o] { return take(nvm_hw_do_json(i.constData(), o.constData())); }, [this, then, field, typed, op](const QJsonObject &r) {
            busy = false;
            changes++;
            if (!r["ok"].toBool() && !field.isEmpty()) {
                say(r["error"].toString(), true);
                editor->refused(field, typed, r["error"].toString());
            } else if (!r["ok"].toBool()) {
                // a refusal: nothing was changed, and why is said whole
                say(r["error"].toString(), true);
                QMessageBox::warning(this, tr("Hardware"), tr("Nothing was changed.\n\n%1").arg(r["error"].toString()));
            } else {
                QStringList lines;
                for (const auto &l : r["lines"].toArray())
                    if (!l.toString().startsWith("from the printer's next start") && !l.toString().startsWith("config check:"))
                        lines << l.toString().trimmed();
                say(lines.join(QStringLiteral("\n")));
                if (running())
                    changedWhileRunning = true;
                // (what waits for a restart: the changes of the machine made while it runs)
                static const QStringList now{"lint", "ack", "unack", "history", "kits", "kit-preview", "export"};
                if (running() && op["op"].toString() == "undo" && waiting > 0) {
                    waiting--;      // (it took back one that waited)
                } else if (running() && !now.contains(op["op"].toString())) {
                    waiting++;
                    const QString what = op["part"].toString(op["what"].toString());
                    if (!what.isEmpty())
                        waitingParts.insert(what);
                }
            }
            if (then)
                then(r);
            fetch(true);
            if (onChanged)
                onChanged();
        });
    }

    // "All simulated" on a printer where some chips have no simulated model: the ones that have are set in one go
    void setRunSome(const QStringList &chips, const QStringList &stay)
    {
        whenToSwitch(QStringLiteral("all"), QStringLiteral("simulated"), [this, chips, stay](bool now, bool duringPrint) { applyRunSome(chips, stay, now, duringPrint); });
    }

    void applyRunSome(const QStringList &chips, const QStringList &stay, bool now, bool duringPrint)
    {
        const bool was = changedWhileRunning;
        QJsonObject o;
        for (const QString &c : chips)
            o["chip." + c] = QStringLiteral("simulated");
        const QByteArray i = id.toUtf8(), v = QJsonDocument(o).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, chips, stay, now, duringPrint, was](const QJsonObject &r) {
            say(r["ok"].toBool() ? tr("%1: simulated from the printer's next start. %2 stays emulated: it has no simulated model yet.").arg(chips.join(QStringLiteral(", ")), stay.join(QStringLiteral(", ")))
                                 : r["error"].toString(), !r["ok"].toBool());
            if (r["ok"].toBool() && running())
                changedWhileRunning = true;
            fetch(true);
            if (onChanged)
                onChanged();
            if (r["ok"].toBool() && now)
                switchNow(QStringLiteral("all"), duringPrint, was);
        });
    }

    void setRun(const QString &chip, const QString &kind)
    {
        whenToSwitch(chip, kind, [this, chip, kind](bool now, bool duringPrint) { applyRun(chip, kind, now, duringPrint); });
    }

    void applyRun(const QString &chip, const QString &kind, bool now, bool duringPrint)
    {
        const bool was = changedWhileRunning;
        if (adopted())
            return run(QJsonObject{{"op", "run"}, {"chip", chip}, {"kind", kind}}, [this, chip, now, duringPrint, was](const QJsonObject &r) {
                if (r["ok"].toBool() && now)
                    switchNow(chip, duringPrint, was);
            });
        // a printer that follows its printer.cfg: a setting of the printer
        const QByteArray i = id.toUtf8(), v = QJsonDocument(QJsonObject{{chip == "all" ? QStringLiteral("chips") : "chip." + chip, kind}}).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, chip, kind, now, duringPrint, was](const QJsonObject &r) {
            say(r["ok"].toBool() ? (chip == "all" ? tr("All chips: %1 from the printer's next start.").arg(kind) : tr("Chip %1: %2 from the printer's next start.").arg(chip, kind)) : r["error"].toString(), !r["ok"].toBool());
            if (r["ok"].toBool() && running())
                changedWhileRunning = true;
            fetch(true);
            if (onChanged)
                onChanged();
            if (r["ok"].toBool() && now)
                switchNow(chip, duringPrint, was);
        });
    }

    // While the printer runs, a change of how a chip runs is made now - the chip is stopped and started again as the
    // other kind on the running printer, and Klipper loses it as when a real chip is reset - or at the next start.
    // `apply(now, duringPrint)` makes the change; Cancel: nothing is done. (chip: a chip's name, or "all")
    void whenToSwitch(const QString &chip, const QString &kind, std::function<void(bool, bool)> apply)
    {
        if (!running())
            return apply(false, false);
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_chips_json(i.constData(), "{\"op\":\"can-switch\"}")); }, [this, chip, kind, apply](const QJsonObject &r) {
            if (!r["running"].toBool(true))
                return apply(false, false);
            const bool all = chip == "all";
            QStringList why;
            int asked = 0;
            for (const QJsonValue &c : r["chips"].toArray()) {
                if (!all && c["name"].toString() != chip)
                    continue;
                asked++;
                if (!c["why_not"].toString().isEmpty())
                    why << c["why_not"].toString();
            }
            const bool live = asked > why.size();
            const bool printing = r["printing"].toBool();
            QMessageBox box(printing ? QMessageBox::Warning : QMessageBox::Question,
                            all ? tr("Switch all chips to %1?").arg(kind) : tr("Switch chip \"%1\" to %2?").arg(chip, kind), QString(), QMessageBox::Cancel, this);
            box.setText(all ? tr("The printer is running. Switch the chips to %1 now, or at its next start?").arg(kind)
                            : tr("The printer is running. Switch chip \"%1\" to %2 now, or at its next start?").arg(chip, kind));
            QString more = all ? tr("Switch now: the chips restart as %1 while the printer keeps running, with their flash and wiring unchanged. "
                                    "Klipper loses them, just as when real chips are reset, and shows an error until you restart Klipper.").arg(kind)
                               : tr("Switch now: the chip restarts as %1 while the printer keeps running, with its flash and wiring unchanged. "
                                    "Klipper loses the chip, just as when a real one is reset, and shows an error until you restart Klipper.").arg(kind);
            if (printing)
                more = tr("A print is running. Switching now stops it.") + "\n\n" + more;
            more += "\n\n" + tr("At next start: nothing changes until the printer is switched off and on again.");
            if (!why.isEmpty())
                more += "\n\n" + why.join(QStringLiteral("\n")) + " " + (live ? tr("Those change at the next start.") : tr("You can only switch at the next start."));
            box.setInformativeText(more);
            auto *now = box.addButton(tr("Switch now"), printing ? QMessageBox::DestructiveRole : QMessageBox::AcceptRole);
            auto *later = box.addButton(tr("At next start"), QMessageBox::ActionRole);
            now->setEnabled(live);
            box.setDefaultButton(live && !printing ? now : later);
            box.exec();
            if (box.clickedButton() == later)
                return apply(false, false);
            if (box.clickedButton() != now)
                return;
            if (printing) {
                // as the Chips view's actions ask (chips.h sure())
                QMessageBox sure(QMessageBox::Warning, tr("A print is running"), tr("Switch now and stop the print?"), QMessageBox::Cancel, this);
                sure.setInformativeText(all ? tr("A print is running. Klipper will lose the chips and stop the print.") : tr("A print is running. Klipper will lose this chip and stop the print."));
                auto *go = sure.addButton(tr("Continue"), QMessageBox::DestructiveRole);
                sure.setDefaultButton(QMessageBox::Cancel);
                sure.exec();
                if (sure.clickedButton() != go)
                    return;
            }
            apply(true, printing);
        });
    }

    // the chips switched while the printer runs (after the change was made); then Restart Klipper offered
    void switchNow(const QString &chip, bool duringPrint, bool wasChanged)
    {
        say(tr("Switching…"));
        const QByteArray i = id.toUtf8(),
                         o = QJsonDocument(QJsonObject{{"op", "switch"}, {"chip", chip}, {"during_print", duringPrint}}).toJson(QJsonDocument::Compact);
        async(this, [i, o] { return take(nvm_chips_json(i.constData(), o.constData())); }, [this, wasChanged, duringPrint](const QJsonObject &r) {
            if (!r["ok"].toBool(true)) {
                say(r["error"].toString(), true);
                QMessageBox::warning(this, tr("Hardware"), tr("The chip was not switched; the change applies at the next start.\n\n%1").arg(r["error"].toString()));
                return;
            }
            QStringList lines;
            for (const QJsonValue &l : r["lines"].toArray())
                lines << l.toString();
            say(lines.join(QStringLiteral("\n")));
            fetch(true);
            if (!r["switched"].toBool())
                return;
            // (the change is in effect: only what was changed before it waits for the next start)
            changedWhileRunning = wasChanged;
            QMessageBox box(QMessageBox::Information, tr("Chip switched"), lines.value(0).left(1).toUpper() + lines.value(0).mid(1) + ".", QMessageBox::NoButton, this);
            box.setInformativeText(tr("Klipper has lost the chip and will report an error until it is restarted. Restart Klipper now?"));
            auto *go = box.addButton(klipperrestart::label(), QMessageBox::AcceptRole);
            go->setToolTip(klipperrestart::tip());
            box.addButton(tr("Later"), QMessageBox::RejectRole);
            box.setDefaultButton(go);
            box.exec();
            if (box.clickedButton() == go)
                restartKlipper(duringPrint);
        });
    }

    // Restart Klipper (klipperrestart.h); `asked`: the person chose to switch during a print already
    void restartKlipper(bool asked)
    {
        klipperrestart::run(this, id, [this](const QString &line, bool ok) {
            say(line, !ok);
            fetch(true);
        }, asked);
    }

    void pick(const QString &key)
    {
        picked = key;
        editor->select(key);
    }

    // "Restart now": the changes that wait go into the running printer
    void restartNow()
    {
        if (onRestart)
            onRestart();
    }

    // ---- the page

    void build()
    {
        clear(top);
        clear(checkLay);
        checkArea->setVisible(adopted() && data["ok"].toBool());
        if (data.isEmpty()) {
            body->setVisible(false);
            if (!id.isEmpty())
                top->addWidget(words(tr("Reading the printer's hardware…"), shell::look().soft));
            return;
        }
        body->setVisible(true);
        if (!data["ok"].toBool()) {
            body->setVisible(false);
            top->addWidget(words(data["error"].toString(), shell::look().waitText));
            return;
        }
        if (adopted()) {
            body->setCurrentIndex(0);
            checkArea->setVisible(false);
            said->hide();
            editor->show(data, chips, waiting, waitingParts);
        } else {
            body->setCurrentIndex(1);
            buildTopNoFile();
        }
    }

    QString runningAs(const QJsonObject &t) const
    {
        const QString as = t["running_as"].toString();
        if (!running() || as.isEmpty())
            return QString();
        QString st = tr("running %1 now").arg(as);
        if (as == "simulated" && t["late"].toInteger() > 0)
            st += tr(" · %1 late").arg(t["late"].toInteger());
        if (!t["error"].toString().isEmpty())
            st += tr(" · stopped: %1").arg(t["error"].toString());
        return st;
    }

    // Simulated | Emulated for one chip
    QHBoxLayout *runButtons(const Chip &c, const QJsonObject &t)
    {
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        auto *s = button(tr("Simulated"), "pick", "hw");
        auto *e = button(tr("Emulated"), "pick", "hw");
        s->setCheckable(true);
        e->setCheckable(true);
        const QString dictFrom = t["dictionary_from"].toString();
        s->setChecked(c.run == "simulated" && dictFrom.isEmpty());
        e->setChecked(c.run == "emulated");
        s->setAccessibleName(tr("%1: simulated").arg(c.name));
        e->setAccessibleName(tr("%1: emulated").arg(c.name));
        s->setToolTip(hwui::simulatedMeans());
        e->setToolTip(hwui::emulatedMeans());
        // (a chip set to simulated by hand can always be set back)
        s->setEnabled(c.run == "simulated" || t.isEmpty() || t["can_simulate"].toBool());
        if (!s->isEnabled())
            s->setToolTip(tr("Cannot be simulated here: %1").arg(t["why_not"].toString()));
        else if (t["unproven"].isString())
            s->setToolTip(t["unproven"].toString());
        const QString name = c.name;
        connect(s, &QPushButton::clicked, this, [this, name] { setRun(name, QStringLiteral("simulated")); });
        connect(e, &QPushButton::clicked, this, [this, name] { setRun(name, QStringLiteral("emulated")); });
        // simulated, speaking by the dictionary of a firmware file the user chooses (dict=FILE)
        auto *d = button(dictFrom.isEmpty() ? tr("Simulated, from a file…") : tr("Simulated, from %1").arg(dictFrom), "pick", "hw");
        d->setCheckable(true);
        d->setChecked(!dictFrom.isEmpty());
        d->setAccessibleName(tr("%1: simulated with the dictionary of a firmware file").arg(c.name));
        d->setToolTip(tr("Simulated, using the Klipper dictionary of a firmware file you choose (.bin, .hex, .uf2: a program for the same chip) "
                         "instead of its own program's. The file is checked right away and a copy saved in the printer's folder; the printer's disk and the chip's flash are not changed."));
        d->setEnabled(t.isEmpty() || t["can_choose_dictionary"].toBool());
        connect(d, &QPushButton::clicked, this, [this, name, d, dictFrom] {
            d->setChecked(!dictFrom.isEmpty());
            const QString file = QFileDialog::getOpenFileName(this, tr("Choose a firmware file whose dictionary chip %1 will use").arg(name), QString(),
                                                              tr("Chip programs (*.bin *.hex *.uf2);;All files (*)"));
            if (!file.isEmpty())
                setRunDict(name, file);
        });
        h->addWidget(s);
        h->addWidget(d);
        h->addWidget(e);
        // (a chip scribbler can only simulate is not offered Emulated; one set so by hand can still be set back)
        e->setVisible(!t["simulated_only"].toBool() || c.run == "emulated");
        return h;
    }

    void setRunDict(const QString &chip, const QString &file)
    {
        whenToSwitch(chip, QStringLiteral("simulated"), [this, chip, file](bool now, bool duringPrint) { applyRunDict(chip, file, now, duringPrint); });
    }

    void applyRunDict(const QString &chip, const QString &file, bool now, bool duringPrint)
    {
        const bool was = changedWhileRunning;
        if (adopted())
            return run(QJsonObject{{"op", "run"}, {"chip", chip}, {"kind", QStringLiteral("simulated")}, {"dict", file}}, [this, chip, now, duringPrint, was](const QJsonObject &r) {
                if (r["ok"].toBool() && now)
                    switchNow(chip, duringPrint, was);
            });
        // a printer that follows its printer.cfg: a setting of the printer
        const QByteArray i = id.toUtf8(), v = QJsonDocument(QJsonObject{{"chip." + chip, QJsonObject{{"run", QStringLiteral("simulated")}, {"dict", file}}}}).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, chip, file, now, duringPrint, was](const QJsonObject &r) {
            say(r["ok"].toBool() ? tr("Chip %1: simulated with the dictionary from %2 from the printer's next start.").arg(chip, QFileInfo(file).fileName()) : r["error"].toString(), !r["ok"].toBool());
            if (r["ok"].toBool() && running())
                changedWhileRunning = true;
            fetch(true);
            if (onChanged)
                onChanged();
            if (r["ok"].toBool() && now)
                switchNow(chip, duringPrint, was);
        });
    }

    // "Changes take effect at the next start", amber once something was changed while it runs
    QLabel *whenLine()
    {
        const shell::Look l = shell::look();
        return words(changedWhileRunning ? tr("Changed while running: switch the printer off and on again for the change to take effect.")
                     : running() ? tr("The printer is running: changes take effect after it is switched off and on again. A chip's Emulated or Simulated can also be switched right away.")
                                 : tr("Changes take effect at the printer's next start."),
                     changedWhileRunning ? l.waitText : l.softer);
    }

    // ---- a printer with no hardware file yet (made by an earlier version, not started since)

    void buildTopNoFile()
    {
        const shell::Look l = shell::look();
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("shellCard"));
        auto *v = new QVBoxLayout(card);
        v->setContentsMargins(14, 10, 12, 10);
        v->setSpacing(6);
        auto *h = new QHBoxLayout;
        h->setSpacing(10);
        auto *text = new QVBoxLayout;
        text->setSpacing(4);
        text->addWidget(words(tr("This printer has no hardware file yet"), l.text, QFont::Medium));
        text->addWidget(words(tr("It was made by an earlier version of scribbler, which read its hardware from printer.cfg at every start. "
                                 "Starting it now gives it a hardware file of its own - its model's template where that is the same machine, otherwise a draft from its printer.cfg - "
                                 "and its parts can then be seen and changed here. You can also make the file now. printer.cfg is only read, never written."),
                              l.soft));
        h->addLayout(text, 1);
        auto *make = button(tr("Make the hardware file…"), "main");
        make->setToolTip(tr("Shows what the file would change, if anything, before it is made"));
        connect(make, &QPushButton::clicked, this, [this] { makeFile(); });
        h->addWidget(make, 0, Qt::AlignTop);
        v->addLayout(h);
        top->addWidget(card);
    }

    // "Make the hardware file…": what would differ first (a dry run: nothing written), then the file
    void makeFile()
    {
        say(tr("Working out this printer's hardware file…"));
        run(QJsonObject{{"op", "adopt"}, {"dry_run", true}}, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                return;
            say(QString());
            const bool same = r["identical"].toBool();
            const QJsonArray differ = r["differences"].toArray();
            const QString from = r["template"].toString();
            const shell::Look l = shell::look();
            QDialog d(this);
            d.setWindowTitle(tr("Make the hardware file"));
            d.resize(680, same ? 220 : 420);
            auto *v = new QVBoxLayout(&d);
            v->setSpacing(10);
            v->addWidget(words(same ? tr("The hardware file describes exactly the machine this printer's printer.cfg gives now.")
                                    : differ.size() == 1 ? tr("The hardware file would differ in 1 place from the machine printer.cfg gives now:")
                                                         : tr("The hardware file would differ in %1 places from the machine printer.cfg gives now:").arg(differ.size()),
                               l.text, QFont::Medium));
            if (!from.isEmpty())
                v->addWidget(words(from.startsWith(QStringLiteral("a draft")) ? tr("It is drafted from this printer's printer.cfg.") : tr("It is made from the template %1.").arg(from), l.soft));
            if (!same) {
                auto *list = new QTreeWidget;
                list->setObjectName(QStringLiteral("hwMoveDifferences"));
                list->setHeaderLabels({tr("What"), tr("Now (printer.cfg)"), tr("In the hardware file")});
                list->setRootIsDecorated(false);
                list->setAlternatingRowColors(true);
                // "height: 243.0 now, 246.0 on the template" / "assumption: \"...\" now only"
                static const QRegularExpression both(QStringLiteral("^(.*?): (.*) now, (.*) on the template$")), only(QStringLiteral("^(.*?): (.*) (now|on the template) only$"));
                for (const auto &x : differ) {
                    const QString t = x.toString();
                    QStringList cells{t, QString(), QString()};
                    if (const auto m = both.match(t); m.hasMatch())
                        cells = {m.captured(1), m.captured(2), m.captured(3)};
                    else if (const auto m = only.match(t); m.hasMatch())
                        cells = m.captured(3) == "now" ? QStringList{m.captured(1), m.captured(2), tr("none")} : QStringList{m.captured(1), tr("none"), m.captured(2)};
                    auto *it = new QTreeWidgetItem(cells);
                    for (int c = 0; c < 3; c++)
                        it->setToolTip(c, cells[c]);
                    list->addTopLevelItem(it);
                }
                list->resizeColumnToContents(0);
                list->resizeColumnToContents(1);
                v->addWidget(list, 1);
            }
            v->addWidget(words(same ? tr("From its next start the printer runs from this file, as the same machine as now. Starting the printer would make the same file.")
                                    : tr("The file is made as a draft with these differences listed in it, for you to review on this page. Starting the printer would make the same file."),
                               l.soft));
            v->addWidget(words(tr("printer.cfg is never written."), l.softer));
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
            auto *go = buttons->addButton(tr("Make the file"), QDialogButtonBox::AcceptRole);
            buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
            go->setAutoDefault(false);
            connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
            v->addWidget(buttons);
            if (d.exec() != QDialog::Accepted)
                return;
            say(tr("Making the hardware file…"));
            run(QJsonObject{{"op", "adopt"}}, [this](const QJsonObject &r) {
                if (!r["ok"].toBool())
                    return;
                if (r["switched"].toBool()) {
                    say(tr("This printer now has its own hardware file, used from its next start. Nothing was written to its printer.cfg."));
                    picked.clear();
                } else {
                    QStringList lines;
                    for (const auto &x : r["lines"].toArray())
                        lines << x.toString();
                    say(tr("No hardware file was made. Nothing was changed."), true);
                    QMessageBox box(QMessageBox::Information, tr("Hardware"), tr("No hardware file was made."), QMessageBox::Close, this);
                    box.setDetailedText(lines.join('\n'));
                    box.exec();
                }
            });
        });
    }

    // ---- the detail

    QLabel *smallWords(const QString &text, const QColor &c) { return words(text, c, QFont::Medium, 0.87); }

    void title(QVBoxLayout *v, const QString &name, const QString &what)
    {
        const shell::Look l = shell::look();
        auto *t = new QVBoxLayout;
        t->setSpacing(4);
        t->addWidget(words(name, l.text, QFont::DemiBold, 1.4));
        if (!what.isEmpty())
            t->addWidget(words(what, l.soft));
        v->addLayout(t);
    }

    // the honest line about a thing that is disabled
    static QString disabledMeans() { return tr("Disabled: it stays in the hardware file with all its settings, but is left out of the simulated machine. The printer's firmware is not told and may not notice."); }

    void noteBox(QVBoxLayout *v, const QString &text)
    {
        auto *note = new QFrame;
        note->setObjectName(QStringLiteral("shellNote"));
        auto *nl = new QVBoxLayout(note);
        nl->setContentsMargins(12, 8, 12, 8);
        nl->addWidget(words(text, shell::look().noteText));
        v->addWidget(note);
    }

    // "its chip mcu and 15 parts: X motor, Y motor ..."
    static QString goes(const QStringList &chipsOn, const QStringList &partsOn)
    {
        QStringList out;
        if (!chipsOn.isEmpty())
            out << (chipsOn.size() == 1 ? tr("the chip %1").arg(chipsOn[0]) : tr("the chips %1").arg(chipsOn.join(QStringLiteral(", "))));
        if (!partsOn.isEmpty())
            out << (partsOn.size() == 1 ? tr("1 part: %1").arg(partsOn[0]) : tr("%1 parts: %2").arg(partsOn.size()).arg(partsOn.join(QStringLiteral(", "))));
        return out.isEmpty() ? tr("nothing") : out.join(tr(" and "));
    }

    // asks before a board or chip is disabled, with what goes with it
    void disableWith(const QString &what, const QString &name, const QStringList &chipsOn, const QStringList &partsOn, const QString &firmware)
    {
        QMessageBox box(QMessageBox::Question, tr("Disable, but keep it here"),
                        tr("Disable %1?").arg(name), QMessageBox::Cancel, this);
        box.setInformativeText(tr("It stays in the hardware file with everything on it, and is left out of the simulated machine from the printer's next start, along with %1.\n\n"
                                  "The printer's firmware is not told: %2\n\nEnable again or Undo restores everything exactly.").arg(goes(chipsOn, partsOn), firmware));
        QPushButton *yes = box.addButton(tr("Disable"), QMessageBox::AcceptRole);
        box.exec();
        if (box.clickedButton() == yes)
            run(QJsonObject{{"op", "disable"}, {"what", what}});
    }

    void chipDetail(QVBoxLayout *v, const QString &b, const QString &c)
    {
        const shell::Look l = shell::look();
        Chip chip{b, c, QString(), QString()};
        for (const Chip &x : chipList())
            if (x.board == b && x.name == c)
                chip = x;
        const QJsonObject t = tweakChip(c);
        const bool off = chip.run.isEmpty();
        const QString under = wentWith(b + '.' + c, false);
        title(v, chipName(b, c), tr("%1 on %2. It runs the firmware that drives the parts on its pins; Klipper talks to it as [%3].")
                                     .arg(chip.family.toUpper(), boardName(b), t["klipper"].toString(c == "mcu" ? c : QStringLiteral("mcu ") + c)));
        QStringList partsOn;
        for (const QJsonObject &p : parts())
            if (placeOf(p) == qMakePair(b, c))
                partsOn << partName(p);
        if (off) {
            noteBox(v, under.isEmpty() ? disabledMeans() + QStringLiteral(" ") + tr("Also left out with it: %1.").arg(goes({}, partsOn))
                                       : tr("Left out of the machine because %1 is disabled.").arg(under));
        } else {
            auto *how = new QVBoxLayout;
            how->setSpacing(6);
            how->addWidget(smallWords(tr("How it runs"), l.softer));
            auto *h = runButtons(chip, t);
            h->addStretch(1);
            how->addLayout(h);
            how->addWidget(words(chip.run == "simulated" ? hwui::simulatedMeans() : hwui::emulatedMeans(), l.soft));
            if (t["simulated_only"].toBool())
                how->addWidget(words(tr("This chip can only be simulated: %1.").arg(t["simulated_only_why"].toString()), l.soft));
            if (chip.run == "simulated" && !t["dictionary_from"].toString().isEmpty())
                how->addWidget(words(tr("Simulated with the dictionary from %1 (a copy is kept in the printer's folder); the printer's disk and the chip's flash "
                                        "are not changed. Choosing Simulated or Emulated removes it.").arg(t["dictionary_from"].toString()), l.text));
            const QString now = runningAs(t);
            if (!now.isEmpty() && t["running_as"].toString() != chip.run)
                how->addWidget(words(tr("It is %1; %2 from the next start.").arg(now, chip.run), l.waitText));
            auto *help = button(tr("Emulated or simulated: what is the difference?"), "link");
            connect(help, &QPushButton::clicked, this, [this] { hwui::explainRunModes(this); });
            how->addWidget(help, 0, Qt::AlignLeft);
            v->addLayout(how);
        }
        QString serial;
        for (const auto &r : file()["chips"].toArray())
            if (r.toObject()["board"].toString() == b && r.toObject()["name"].toString() == c)
                serial = r.toObject()["serial"].toString();
        foot(v, tr("Firmware"), t["firmware"].toString(tr("as shipped with this printer")), serial.isEmpty() ? QString() : tr("Line to the printer's computer"), serial);
        flashLine(v, c);
        if (!under.isEmpty())
            return;
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(8);
        if (off) {
            auto *e = button(tr("Enable again"), "main");
            connect(e, &QPushButton::clicked, this, [this, b, c] { run(QJsonObject{{"op", "enable"}, {"what", b + '.' + c}}); });
            buttons->addWidget(e);
        } else {
            auto *d = button(tr("Disable, but keep it here"), "plain");
            connect(d, &QPushButton::clicked, this, [this, b, c, partsOn] {
                disableWith(b + '.' + c, chipName(b, c), {}, partsOn, tr("Klipper will look for the chip on its serial line, find nothing and report an error."));
            });
            buttons->addWidget(d);
        }
        buttons->addStretch(1);
        v->addLayout(buttons);
    }

    // the quiet footnote: two pairs of a word and a value in the fixed font
    void foot(QVBoxLayout *v, const QString &k1, const QString &v1, const QString &k2, const QString &v2)
    {
        const shell::Look l = shell::look();
        auto *rule = new QFrame;
        rule->setFixedHeight(1);
        rule->setStyleSheet(QStringLiteral("background: %1;").arg(l.line.name()));
        v->addWidget(rule);
        QString html;
        auto pair = [&](const QString &k, const QString &val) {
            if (val.isEmpty())
                return;
            if (!html.isEmpty())
                html += QStringLiteral(" &nbsp;·&nbsp; ");
            html += QStringLiteral("%1 <span style=\"font-family: monospace; color: %3;\">%2</span>").arg(k.toHtmlEscaped(), val.toHtmlEscaped(), l.text.name());
        };
        pair(k1, v1);
        pair(k2, v2);
        auto *w = new QLabel(html);
        w->setTextFormat(Qt::RichText);
        w->setWordWrap(true);
        w->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPalette p = w->palette();
        p.setColor(QPalette::WindowText, l.softer);
        w->setPalette(p);
        v->addWidget(w);
    }

    // the programs flashed into the chip by software on the printer (flashhist.rs, `scribbler chips ID history`): one line, a small dialog
    void flashLine(QVBoxLayout *v, const QString &c)
    {
        const QByteArray i = id.toUtf8();
        const QJsonObject r = take(nvm_chip_flash_json(i.constData(), "{\"op\":\"history\"}"));
        for (const auto &x : r["chips"].toArray()) {
            const QJsonObject h = x.toObject();
            if (h["chip"].toString() != c)
                continue;
            auto *row = new QHBoxLayout;
            const QString when = QLocale().toString(QDateTime::fromSecsSinceEpoch(qint64(h["time"].toDouble())), QLocale::ShortFormat);
            row->addWidget(words(tr("Program: %1, %2 %3 (%4 versions)").arg(h["program"].toString(), h["how"].toString(), when).arg(h["versions"].toInt()), shell::look().soft), 1);
            auto *more = button(tr("History"), "link");
            connect(more, &QPushButton::clicked, this, [this, c, list = h["entries"].toArray(), running = r["running"].toBool()] { flashHistory(c, list, running); });
            row->addWidget(more);
            v->addLayout(row);
        }
        // the chip itself, in the printer's window: its program and where it came from, its state, reset and power (chips.h)
        if (onChipDetails) {
            auto *details = button(tr("Details"), "link");
            details->setToolTip(tr("Open this chip in the printer's Chips view: the program it runs and where it came from, its state, Reset, Power cycle, another program"));
            connect(details, &QPushButton::clicked, this, [this, c] { onChipDetails(c); });
            v->addWidget(details, 0, Qt::AlignLeft);
        }
    }

    void flashHistory(const QString &c, const QJsonArray &entries, bool running)
    {
        QDialog d(this);
        d.setWindowTitle(tr("Programs of chip %1").arg(c));
        d.resize(720, 340);
        auto *l = new QVBoxLayout(&d);
        l->addWidget(words(tr("Each distinct program flashed into the chip by software on the printer, newest first; the last one is the factory program. "
                              "The chip runs the newest one. Stored in the printer's folder: chip-flash/history/%1.").arg(c), shell::look().soft));
        auto *list = new QTreeWidget;
        list->setHeaderLabels({tr("When"), tr("Program"), tr("How"), tr("Size"), tr("SHA-256")});
        list->setRootIsDecorated(false);
        for (const auto &x : entries) {
            const QJsonObject e = x.toObject();
            auto *it = new QTreeWidgetItem({QLocale().toString(QDateTime::fromSecsSinceEpoch(qint64(e["time"].toDouble())), QLocale::ShortFormat),
                                            e["current"].toBool() ? tr("%1   (running now)").arg(e["label"].toString()) : e["label"].toString(),
                                            e["how"].toString(), QLocale().formattedDataSize(e["size"].toInteger()), e["sha256"].toString().left(12)});
            it->setData(0, Qt::UserRole, e["stamp"].toString());
            it->setData(0, Qt::UserRole + 1, e["current"].toBool() || e["gone"].toBool());
            it->setToolTip(1, e["reports"].toString());
            list->addTopLevelItem(it);
        }
        for (int i = 0; i < 4; i++)
            list->resizeColumnToContents(i);
        l->addWidget(list, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        auto *use = buttons->addButton(tr("Use this one"), QDialogButtonBox::ActionRole);
        use->setEnabled(false);
        use->setToolTip(running ? tr("Switch the printer off first: the chip runs it from the next start") : tr("The chip runs it from the next start"));
        connect(list, &QTreeWidget::currentItemChanged, &d, [use, running](QTreeWidgetItem *it) { use->setEnabled(!running && it && !it->data(0, Qt::UserRole + 1).toBool()); });
        connect(use, &QPushButton::clicked, &d, [this, &d, list, c] {
            const QByteArray i = id.toUtf8(), o = QJsonDocument(QJsonObject{{"op", "use"}, {"chip", c}, {"which", list->currentItem()->data(0, Qt::UserRole).toString()}}).toJson(QJsonDocument::Compact);
            d.accept();
            async(this, [i, o] { return take(nvm_chip_flash_json(i.constData(), o.constData())); }, [this](const QJsonObject &r) {
                say(r["ok"].toBool() ? r["lines"].toArray().first().toString() : r["error"].toString(), !r["ok"].toBool());
                fetch(true);
            });
        });
        connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        l->addWidget(buttons);
        d.exec();
    }

    QString id, picked;
    int waiting = 0;                // the changes made while it runs, which wait for a restart (and the parts they are of)
    QSet<QString> waitingParts;
    QJsonObject data, chips;        // nvm_hw_file_json's and nvm_tweaks_json's answers
    QSet<QString> openMore;
    bool asking = false, again = false, busy = false, changedWhileRunning = false;
    int changes = 0;                // counts up when a command starts and when it ends: what was read across one is read again
    QVBoxLayout *top, *checkLay;
    QSplitter *pageSplit;
    QScrollArea *checkArea;
    QStackedWidget *body;
    hwk::Editor *editor;
    shell::OneLine *said;
    QTimer *timer;
};
