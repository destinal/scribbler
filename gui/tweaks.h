// The printer window's Tweaks view (the tweaks engine, host/core tweaks.rs): what is changed
// while the printer runs. The controller chips, each as it runs now (emulated or simulated: the
// choice is on the manager's Hardware page, which a button here opens); where the printer has an
// accelerometer, its two settings (the resonance profile, noiseless; from the next start); the tweaks Klipper is given live (SimpleAF's heat soak), each with its
// state as read from the printer; a staged Klipper restart with "Apply changes (restarts Klipper)" (not while
// printing), and whether Klipper came back ready. Everything else that is set for a printer is
// on the manager's Settings page (settings.h), which a link here opens. Every value is a saved
// per-printer setting. Also the create dialog's two preset dials (PresetDials), with an Advanced
// box that shows each setting.
#pragma once
#include "widgets.h"

// The resonance profile (tweak "resonance", kind "profile": host/core resonance.rs), shared by the
// Tweaks tab's Accelerometers group and the launcher's Settings page: what is in use in one line,
// the modes behind More, and the buttons that choose a file or go back to the model's. A file is
// read and checked by the host (nvm_tweak_set_json with its path); a refused one changes nothing.
namespace resonance {

// a vector of the printer's axes, in words: "X", "X, 0.2 Y"
inline QString axes(const QJsonArray &v)
{
    QStringList out;
    const char *names[3] = {"X", "Y", "Z"};
    double top = 0;
    for (const auto &x : v)
        top = qMax(top, qAbs(x.toDouble()));
    for (int i = 0; i < 3 && i < v.size(); i++) {
        const double x = v[i].toDouble();
        if (qAbs(x) < 1e-9)
            continue;
        out << (qAbs(qAbs(x) - top) < 1e-9 && x > 0 ? QString(names[i]) : QStringLiteral("%1 %2").arg(QString::number(x, 'g', 2), names[i]));
    }
    return out.isEmpty() ? QObject::tr("nothing") : out.join(", ");
}

inline QString modeName(const QJsonObject &m)
{
    const QString drive = axes(m["drive"].toArray());
    return m["base"].toString() == "head" ? QObject::tr("%1 → head").arg(drive) : drive;
}

// "47.9 Hz X, 43.0 Hz Y, 119.7 Hz on the head"
inline QString modesShort(const QJsonObject &p)
{
    QStringList out;
    for (const auto &v : p["modes"].toArray()) {
        const QJsonObject m = v.toObject();
        out << (m["base"].toString() == "head" ? QObject::tr("%1 Hz on the head") : QObject::tr("%1 Hz %2").arg("%1", axes(m["drive"].toArray())))
                   .arg(QString::number(m["hz"].toDouble(), 'f', 1));
    }
    return out.join(", ");
}

inline int modeCount(const QJsonValue &p) { return int(p.toObject()["modes"].toArray().size()); }

inline QString modes(int n) { return n == 1 ? QObject::tr("1 mode") : QObject::tr("%1 modes").arg(n); }

// the one line: which profile is in use (and, while a change waits for the next start, so)
inline QString line(const QJsonObject &t)
{
    const QJsonValue saved = t["saved"];
    const QString file = t["file"].toString().toHtmlEscaped();
    QString out;
    if (saved.isObject()) {
        out = QObject::tr("Your own: %1%2: %3.").arg(file.isEmpty() ? QString() : "<b>" + file + "</b> · ", modes(modeCount(saved)), modesShort(saved.toObject()).toHtmlEscaped());
        // (planted disturbances and the sensor's own timing, for phase work: docs/accelerometers.md)
        const int planted = int(saved.toObject()["disturbances"].toArray().size());
        if (planted > 0)
            out += planted == 1 ? QObject::tr(" Plus a planted disturbance.") : QObject::tr(" Plus %1 planted disturbances.").arg(planted);
        if (!saved.toObject()["sensor"].toObject().isEmpty())
            out += QObject::tr(" Its own sensor timing.");
    }
    else if (saved.isArray())
        out = QObject::tr("Your own, one for each accelerometer%1: %2.").arg(file.isEmpty() ? QString() : " (<b>" + file + "</b>)", t["saved_text"].toString().toHtmlEscaped());
    else if (t["model_profile"].isObject())
        out = QObject::tr("Model default: %1, measured: %2.").arg(modes(modeCount(t["model_profile"])), modesShort(t["model_profile"].toObject()).toHtmlEscaped());
    else {
        const QJsonArray hz = t["model_hz"].toArray();
        out = QObject::tr("Model default: one mode per axis, %1 Hz in X and %2 Hz in Y (estimates, not measured on any printer).")
                  .arg(hz.isEmpty() ? 52 : hz[0].toDouble()).arg(hz.size() < 2 ? 43 : hz[1].toDouble());
    }
    // (the state: "takes effect at the next start (this run: X)")
    const QString st = t["state"].toString();
    const int at = st.indexOf(QStringLiteral("this run: "));
    if (t["pending"].toBool() && at >= 0 && st.endsWith(')'))
        out += QObject::tr(" · this run still uses %1").arg(st.mid(at + 10).chopped(1).toHtmlEscaped());
    return out;
}

// behind More: the modes, the file's sources, that a copy is kept; then what it is
inline QString detail(const QJsonObject &t)
{
    const QJsonValue saved = t["saved"];
    QString out;
    auto table = [](const QJsonObject &p) {
        QString h = QObject::tr("<table cellspacing=0 cellpadding=3><tr><th align=left>Mode</th><th align=right>Hz</th><th align=right>Damping</th>"
                                "<th align=left>Where it rings</th><th align=left>Shows on the sensor in</th><th align=left>Changes over the bed</th></tr>");
        for (const auto &v : p["modes"].toArray()) {
            const QJsonObject m = v.toObject(), g = m["grid"].toObject();
            QString grid = QObject::tr("no");
            if (!g.isEmpty()) {
                const int nx = int(g["x"].toArray().size()), ny = int(g["y"].toArray().size());
                grid = nx && ny ? QObject::tr("yes (%1 × %2)").arg(nx).arg(ny) : nx ? QObject::tr("yes (%1 along X)").arg(nx) : QObject::tr("yes (%1 along Y)").arg(ny);
            }
            h += QStringLiteral("<tr><td>%1</td><td align=right>%2</td><td align=right>%3</td><td>%4</td><td>%5</td><td>%6</td></tr>")
                     .arg(modeName(m).toHtmlEscaped(), QString::number(m["hz"].toDouble(), 'f', 1), QString::number(m["damping"].toDouble(), 'f', 3),
                          m["base"].toString() == "head" ? QObject::tr("resonates on the head") : QObject::tr("on the belts"), axes(m["sense"].toArray()).toHtmlEscaped(), grid);
        }
        h += QStringLiteral("</table>");
        QStringList src;
        for (const auto &v : p["sources"].toArray())
            src << v.toString();
        if (!src.isEmpty())
            h += QObject::tr("Sources (from the file): %1<br>").arg(("\"" + src.join("\"; \"") + "\"").toHtmlEscaped());
        return h;
    };
    if (saved.isObject()) {
        out += table(saved.toObject());
        out += QObject::tr("scribbler keeps its own copy: editing the file later changes nothing until you choose it again.<br><br>");
    } else if (saved.isArray()) {
        int i = 0;
        for (const auto &p : saved.toArray()) {
            out += QObject::tr("<b>Accelerometer %1</b>: ").arg(++i) + (p.isObject() ? table(p.toObject()) : QObject::tr("model default<br>"));
        }
        out += QObject::tr("scribbler keeps its own copy: editing the file later changes nothing until you choose it again.<br><br>");
    } else if (t["model_profile"].isObject()) {
        out += table(t["model_profile"].toObject()) + "<br>";
    }
    out += t["description"].toString().toHtmlEscaped();
    if (!t["warning"].toString().isEmpty())
        out += "<br><br>" + t["warning"].toString().toHtmlEscaped();
    if (!t["state"].toString().isEmpty())
        out += "<br><br>" + QObject::tr("Now: %1.").arg(t["state"].toString().toHtmlEscaped());
    return out;
}

// The buttons: "Choose a profile file…", or "Choose another…" and "Use the model's" once one is set.
// onSet gets the value for nvm_tweak_set_json: the file's path or "model", as JSON.
class Choice : public QWidget
{
public:
    std::function<void(const QByteArray &)> onSet;

    explicit Choice(QWidget *parent = nullptr) : QWidget(parent)
    {
        auto *h = new QHBoxLayout(this);
        h->setContentsMargins(0, 0, 0, 0);
        pick = new QPushButton(tr("Choose a profile file…"));
        pick->setToolTip(tr("A resonance profile in JSON (tools/resonance-fit.py makes one from a real printer's Klipper recordings). "
                            "It is read and checked right away; a copy is saved with the printer's settings."));
        model = new QPushButton(tr("Use model default"));
        model->setToolTip(tr("Go back to the model's default profile (resonance=model)"));
        h->addWidget(pick);
        h->addWidget(model);
        connect(pick, &QPushButton::clicked, this, [this] {
            QSettings st;
            const QString dir = st.value("resonance/dir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
            const QString f = QFileDialog::getOpenFileName(this, tr("A resonance profile"), dir, tr("Resonance profiles (*.json);;All files (*)"));
            if (f.isEmpty())
                return;
            st.setValue("resonance/dir", QFileInfo(f).absolutePath());
            const QByteArray quoted = QJsonDocument(QJsonArray{QDir::toNativeSeparators(f)}).toJson(QJsonDocument::Compact);
            if (onSet)
                onSet(quoted.mid(1, quoted.size() - 2));        // (["path"] -> "path")
        });
        connect(model, &QPushButton::clicked, this, [this] { if (onSet) onSet("\"model\""); });
    }

    // the buttons for the tweak's state: enabled when the tweak can be set now
    void show(const QJsonObject &t, bool enabled)
    {
        const bool own = t["saved"].isObject() || t["saved"].isArray();
        pick->setText(own ? tr("Choose another…") : tr("Choose a profile file…"));
        model->setVisible(own);
        pick->setEnabled(enabled);
        model->setEnabled(enabled);
        pick->setAccessibleName(own ? tr("Choose another resonance profile") : tr("Choose a resonance profile file"));
    }

private:
    QPushButton *pick, *model;
};

}   // namespace resonance

class TweaksPage : public QWidget
{
public:
    std::function<void()> onSettings;       // the link to all of the printer's settings (the manager's page)
    std::function<void()> onHardware;       // where each chip's run mode is chosen (the manager's Hardware page)

    explicit TweaksPage(const QString &printer, QWidget *parent = nullptr) : QWidget(parent), id(printer)
    {
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(8, 8, 8, 8);
        auto *top = new QHBoxLayout;
        head = new QLabel;
        head->setWordWrap(true);
        top->addWidget(head, 1);
        auto *all = new QPushButton(tr("All settings…"));
        all->setToolTip(tr("Fast heating, disk writes, network and name: this printer's Settings page in the manager"));
        connect(all, &QPushButton::clicked, this, [this] { if (onSettings) onSettings(); });
        top->addWidget(all, 0, Qt::AlignTop);
        advanced = new QCheckBox(tr("Advanced"), this);       // (no live tweak is one for special cases today: not shown)
        advanced->setChecked(true);
        advanced->hide();
        outer->addLayout(top);
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *inner = new QWidget;
        auto *il = new QVBoxLayout(inner);
        il->setContentsMargins(0, 0, 0, 0);
        // the controller chips, each simulated or emulated (host/core simchips.rs)
        chipsBox = new QGroupBox(tr("Controller chips"));
        auto *cbl = new QVBoxLayout(chipsBox);
        auto *chipsTop = new QHBoxLayout;
        chipsHead = new QLabel;
        chipsHead->setWordWrap(true);
        chipsTop->addWidget(chipsHead, 1);
        auto *change = new QPushButton(tr("Change on the Hardware page…"));
        change->setToolTip(tr("Whether each chip is emulated or simulated is set with the rest of the printer's hardware: this printer's Hardware page in the manager"));
        connect(change, &QPushButton::clicked, this, [this] { if (onHardware) onHardware(); });
        chipsTop->addWidget(change, 0, Qt::AlignTop);
        cbl->addLayout(chipsTop);
        chipGrid = new QGridLayout;
        chipGrid->setColumnStretch(3, 1);
        chipGrid->setVerticalSpacing(2);
        cbl->addLayout(chipGrid);
        il->addWidget(chipsBox);
        chipsBox->setVisible(false);
        // the accelerometers' two settings (emulator layer, from the next start), where the printer has one
        accelBox = new QGroupBox(tr("Accelerometers"));
        accelGrid = new QGridLayout(accelBox);
        accelGrid->setColumnStretch(0, 1);
        accelGrid->setVerticalSpacing(4);
        auto *accelLead = new QLabel(tr("How the emulated accelerometers measure. These take effect at the printer's next start."));
        accelLead->setWordWrap(true);
        accelLead->setEnabled(false);
        accelGrid->addWidget(accelLead, 0, 0, 1, 4);
        resRow = accelRow(1, "resonance");
        auto *choice = new resonance::Choice;
        resRow.control = choice;
        choice->onSet = [this](const QByteArray &v) { setTweak("resonance", v); };
        accelGrid->addWidget(choice, 1, 3, Qt::AlignTop);
        idealRow = accelRow(4, "accel_ideal");
        auto *ideal = new QCheckBox(tr("On"));
        idealRow.control = ideal;
        connect(ideal, &QCheckBox::toggled, this, [this](bool on) { setTweak("accel_ideal", on ? "\"on\"" : "\"off\""); });
        accelGrid->addWidget(ideal, 4, 3, Qt::AlignTop);
        exactRow = accelRow(7, "accel_exact");
        auto *exact = new QCheckBox(tr("On"));
        exactRow.control = exact;
        connect(exact, &QCheckBox::toggled, this, [this](bool on) { setTweak("accel_exact", on ? "\"on\"" : "\"off\""); });
        accelGrid->addWidget(exact, 7, 3, Qt::AlignTop);
        il->addWidget(accelBox);
        accelBox->setVisible(false);
        // the simulated plastic: scribbler's own, at once (plastic.h draws it); every printer
        plasticBox = new QGroupBox(tr("Simulated plastic"));
        auto *pg = new QGridLayout(plasticBox);
        pg->setColumnStretch(0, 1);
        pg->setVerticalSpacing(4);
        auto *plasticLead = new QLabel(tr("How the printed part looks in the 3D view and in exports. Off: the plastic follows the commanded path, as now."));
        plasticLead->setWordWrap(true);
        plasticLead->setEnabled(false);
        pg->addWidget(plasticLead, 0, 0, 1, 4);
        auto *ptexts = new QVBoxLayout;
        ptexts->setSpacing(1);
        auto *pname = new QLabel("<b>" + tr("Show the head's true path").toHtmlEscaped() + "</b>");
        plasticLine = new QLabel;
        plasticLine->setWordWrap(true);
        ptexts->addWidget(pname);
        ptexts->addWidget(plasticLine);
        pg->addLayout(ptexts, 1, 0);
        plasticTag = new QLabel;
        pg->addWidget(plasticTag, 1, 1, Qt::AlignTop);
        plasticMore = new QPushButton(tr("More"));
        plasticMore->setFlat(true);
        plasticMore->setCursor(Qt::PointingHandCursor);
        pg->addWidget(plasticMore, 1, 2, Qt::AlignTop);
        plasticOn = new QCheckBox(tr("On"));
        plasticOn->setAccessibleName(tr("Show the head's true path"));
        connect(plasticOn, &QCheckBox::toggled, this, [this](bool on) { setTweak("plastic", on ? "\"on\"" : "\"off\""); });
        pg->addWidget(plasticOn, 1, 3, Qt::AlignTop);
        plasticDetail = new QLabel;
        plasticDetail->setWordWrap(true);
        plasticDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        plasticDetail->hide();
        pg->addWidget(plasticDetail, 2, 0, 1, 4);
        connect(plasticMore, &QPushButton::clicked, this, [this] {
            plasticDetail->setVisible(!plasticDetail->isVisible());
            plasticMore->setText(plasticDetail->isVisible() ? tr("Less") : tr("More"));
        });
        auto *keepRow = new QHBoxLayout;
        keepRow->addWidget(new QLabel(tr("Recordings kept")));
        plasticKeep = new QSpinBox;
        plasticKeep->setRange(0, 1000);
        plasticKeep->setSpecialValueText(tr("All"));
        plasticKeep->setAccessibleName(tr("Recordings kept"));
        plasticKeep->setToolTip(tr("How many recordings of prints are kept; the oldest are deleted when a new one starts. 0: all"));
        connect(plasticKeep, &QSpinBox::editingFinished, this, [this] { setKeep(plasticKeep->value()); });
        keepRow->addWidget(plasticKeep);
        auto *keepNote = new QLabel(tr("the oldest are deleted when a print starts"));
        keepNote->setEnabled(false);
        keepRow->addWidget(keepNote, 1);
        pg->addLayout(keepRow, 3, 0, 1, 4);
        il->addWidget(plasticBox);
        plasticBox->setVisible(false);
        grid = new QGridLayout;
        il->addLayout(grid, 1);
        grid->setColumnStretch(2, 1);
        grid->setVerticalSpacing(4);
        scroll->setWidget(inner);
        outer->addWidget(scroll, 1);

        restartBox = new QGroupBox(tr("Restart"));
        auto *rl = new QHBoxLayout(restartBox);
        restartText = new QLabel;
        restartText->setWordWrap(true);
        rl->addWidget(restartText, 1);
        restartButton = new QPushButton(themed("view-refresh", QStyle::SP_BrowserReload), tr("Apply changes (restarts Klipper)"));
        rl->addWidget(restartButton);
        outer->addWidget(restartBox);
        note = new QLabel;
        note->setWordWrap(true);
        outer->addWidget(note);

        connect(advanced, &QCheckBox::toggled, this, [this](bool on) {
            QSettings().setValue("tweaks/advanced", on);
            shownIds.clear();       // built anew
            display(last);
        });
        connect(restartButton, &QPushButton::clicked, this, [this] { restartNow(); });
        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { fetch(); });
        timer->start(3000);
        fetch();
    }

    // For the selftest (PrinterWindow::play): "tweak ID VALUE" (VALUE as JSON or a word), "prepare ID",
    // "restart", "advanced on|off", "chip NAME simulated|emulated", "more resonance|accel_ideal|accel_exact"
    bool play(const QString &what, const QString &arg)
    {
        if (what == "tweak") {
            const QString t = arg.section(' ', 0, 0), v = arg.section(' ', 1);
            setTweak(t, v.toUtf8());
        } else if (what == "prepare") {
            prepare(arg);
        } else if (what == "restart") {
            restartNow();
        } else if (what == "advanced") {
            advanced->setChecked(arg == "on");
        } else if (what == "chip") {
            setChip(arg.section(' ', 0, 0), arg.section(' ', 1, 1));
        } else if (what == "more" && (arg == "resonance" || arg == "accel_ideal" || arg == "accel_exact")) {     // an Accelerometers row's More
            accelRowOf(arg)->more->click();
        } else if (what == "more" && arg == "plastic") {
            plasticMore->click();
        } else if (what == "keep") {        // "keep N": the simulated plastic's recordings kept
            setKeep(arg.toInt());
        } else {
            return false;
        }
        return true;
    }

    void fetchSoon() { QTimer::singleShot(400, this, [this] { fetch(); }); }

private:
    void fetch()
    {
        if (asking || !window()->isVisible())
            return;
        asking = true;
        QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_tweaks_json(i.constData())); }, [this](const QJsonObject &r) {
            asking = false;
            if (!r["ok"].toBool()) {
                head->setText(r["error"].toString());
                return;
            }
            last = r;
            display(r);
        });
    }

    // one of the Accelerometers group's rows, from grid line `line`: its name and line, a tag,
    // More, its control (column 3, set by the caller); under them a refusal, and what More opens
    struct AccelRow {
        QLabel *name = nullptr, *line = nullptr, *tag = nullptr, *error = nullptr, *detail = nullptr;
        QPushButton *more = nullptr;
        QWidget *control = nullptr;
    };
    AccelRow accelRow(int line, const QString &tid)
    {
        AccelRow w;
        auto *texts = new QVBoxLayout;
        texts->setSpacing(1);
        w.name = new QLabel;
        w.line = new QLabel;
        w.line->setWordWrap(true);
        w.line->setTextFormat(Qt::RichText);
        texts->addWidget(w.name);
        texts->addWidget(w.line);
        accelGrid->addLayout(texts, line, 0);
        w.tag = new QLabel;
        accelGrid->addWidget(w.tag, line, 1, Qt::AlignTop);
        w.more = new QPushButton(tr("More"));
        w.more->setFlat(true);
        w.more->setCursor(Qt::PointingHandCursor);
        accelGrid->addWidget(w.more, line, 2, Qt::AlignTop);
        w.error = new QLabel;
        w.error->setWordWrap(true);
        w.error->setStyleSheet(QStringLiteral("color: #d9534f;"));
        w.error->hide();
        accelGrid->addWidget(w.error, line + 1, 0, 1, 4);
        w.detail = new QLabel;
        w.detail->setWordWrap(true);
        w.detail->setTextFormat(Qt::RichText);
        w.detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        w.detail->hide();
        accelGrid->addWidget(w.detail, line + 2, 0, 1, 4);
        connect(w.more, &QPushButton::clicked, this, [this, tid] {
            AccelRow &r = *accelRowOf(tid);
            r.detail->setVisible(!r.detail->isVisible());
            r.more->setText(r.detail->isVisible() ? tr("Less") : tr("More"));
        });
        return w;
    }

    // the Accelerometers group's values: shown where the printer has an accelerometer
    void showAccel(const QJsonObject &r)
    {
        const QJsonObject res = find("resonance");
        accelBox->setVisible(r["accelerometers"].toInt() > 0 && !res.isEmpty());
        if (!accelBox->isVisible())
            return;
        auto tagOf = [this](AccelRow &w, const QJsonObject &t) {
            const bool busy = pending.contains(t["id"].toString());
            const QString tag = busy ? tr("working…") : t["pending"].toBool() ? tr("from the next start") : t["differs"].toBool() ? tr("differs") : QString();
            w.tag->setText(tag);
            w.tag->setStyleSheet(busy || tag.isEmpty() ? QString() : QStringLiteral("color: %1; font-weight: 600;").arg(palette().color(QPalette::Window).lightness() < 128 ? "#e0a030" : "#8a5a00"));
            w.tag->setToolTip(t["state"].toString());
        };
        resRow.name->setText("<b>" + res["short"].toString(res["label"].toString()).toHtmlEscaped() + "</b>");
        resRow.line->setText(resonance::line(res));
        resRow.detail->setText(resonance::detail(res));
        tagOf(resRow, res);
        static_cast<resonance::Choice *>(resRow.control)->show(res, res["enabled"].toBool() && !pending.contains("resonance"));
        // the two switches (an older core without accel_exact: its row hidden)
        for (AccelRow *w : {&idealRow, &exactRow}) {
            const QString tid = w == &idealRow ? "accel_ideal" : "accel_exact";
            const QJsonObject t = find(tid);
            for (QWidget *x : {static_cast<QWidget *>(w->name), static_cast<QWidget *>(w->line), static_cast<QWidget *>(w->tag),
                               static_cast<QWidget *>(w->more), w->control})
                x->setVisible(!t.isEmpty());
            if (t.isEmpty()) {
                w->detail->hide();
                continue;
            }
            w->name->setText("<b>" + t["label"].toString().toHtmlEscaped() + "</b>");
            w->line->setText(t["line"].toString().toHtmlEscaped());
            w->detail->setText(t["description"].toString().toHtmlEscaped() + "<br><br>" + t["warning"].toString().toHtmlEscaped()
                               + "<br><br>" + tr("Now: %1.").arg(t["state"].toString().toHtmlEscaped()));
            tagOf(*w, t);
            auto *on = static_cast<QCheckBox *>(w->control);
            QSignalBlocker b(on);
            on->setChecked(t["saved"].toString() == "on");
            on->setEnabled(t["enabled"].toBool() && !pending.contains(tid));
            on->setAccessibleName(t["label"].toString());
        }
    }

    AccelRow *accelRowOf(const QString &tid) { return tid == "resonance" ? &resRow : tid == "accel_exact" ? &exactRow : &idealRow; }
    // the Simulated plastic group's values (the "plastic" tweak: tweaks.json, host/core plastic.rs)
    void showPlastic()
    {
        const QJsonObject t = find("plastic");
        plasticBox->setVisible(!t.isEmpty());
        if (t.isEmpty())
            return;
        plasticLine->setText(t["line"].toString());
        plasticDetail->setText(t["description"].toString().toHtmlEscaped() + "<br><br>" + t["warning"].toString().toHtmlEscaped() + "<br><br>"
                               + tr("Now: %1.").arg(t["state"].toString().toHtmlEscaped()));
        const bool busy = pending.contains("plastic"), rec = t["recording"].toBool();
        plasticTag->setText(busy ? tr("working…") : rec ? tr("recording") : QString());
        plasticTag->setStyleSheet(rec && !busy ? QStringLiteral("color: %1; font-weight: 600;").arg(palette().color(QPalette::Window).lightness() < 128 ? "#e0a030" : "#8a5a00") : QString());
        plasticTag->setToolTip(t["state"].toString());
        QSignalBlocker b(plasticOn);
        plasticOn->setChecked(t["saved"].toString() == "on");
        plasticOn->setEnabled(t["enabled"].toBool() && !busy);
        if (!plasticKeep->hasFocus()) {
            QSignalBlocker k(plasticKeep);
            plasticKeep->setValue(t["keep"].toInt(5));
        }
    }
    void setKeep(int n)
    {
        const QByteArray i = id.toUtf8(), a = QJsonDocument(QJsonArray{QStringLiteral("keep"), QString::number(n)}).toJson(QJsonDocument::Compact);
        async(this, [i, a] { return take(nvm_plastic_json(i.constData(), a.constData())); }, [this](const QJsonObject &r) {
            const QJsonArray gone = r["deleted"].toArray();
            note->setText(!r["ok"].toBool() ? r["error"].toString()
                          : gone.isEmpty()   ? tr("Simulated plastic: keeps %1").arg(r["keep"].toInt() ? tr("the last %1 recordings").arg(r["keep"].toInt()) : tr("all recordings"))
                                             : tr("Simulated plastic: keeps the last %1 recordings; deleted %2").arg(r["keep"].toInt()).arg(gone.size()));
            fetchSoon();
        });
    }

    static QString fw(const QString &f) { return f == "simpleaf" ? tr("SimpleAF (Kalico)") : f == "stock" ? tr("stock firmware") : f; }

    void display(const QJsonObject &r)
    {
        if (r.isEmpty())
            return;
        const bool running = r["running"].toBool();
        QString h = running ? (r["klippy"].isString() ? tr("Running, Klipper %1").arg(r["klippy"].toString())
                                                       : tr("Running; Moonraker is not responding (not up yet, or this firmware has none): live tweaks need it"))
                            : tr("Switched off");
        h += tr(" · %1 (found %2)").arg(fw(r["firmware"].toString()), r["firmware_how"].toString() == "klipper" ? tr("by asking Klipper") : tr("from its configuration files"));
        const QJsonObject presets = r["presets"].toObject();
        head->setText(h);
        head->setToolTip(presets["chips_note"].toString());
        showChips(r["chips"].toArray(), running);
        showAccel(r);
        showPlastic();

        // the rows: built anew when the tweaks shown change, else only their values
        // (only what Klipper is given while it runs: the rest is on the Settings page)
        QStringList ids;
        for (const auto &v : r["tweaks"].toArray())
            if (v.toObject()["layer"].toString() == "live")
                ids << v.toObject()["id"].toString();
        if (ids != shownIds) {
            while (QLayoutItem *it = grid->takeAt(0)) {
                if (it->widget())
                    it->widget()->deleteLater();
                delete it;
            }
            rows.clear();
            for (int i = 0; i < grid->rowCount(); i++)
                grid->setRowStretch(i, 0);
            int line = 0;
            for (const auto &v : r["tweaks"].toArray()) {
                const QJsonObject t = v.toObject();
                if (!ids.contains(t["id"].toString()))
                    continue;
                rows[t["id"].toString()] = makeRow(t, line);
                line += 3;
            }
            grid->setRowStretch(line, 1);
            shownIds = ids;
        }
        for (const auto &v : r["tweaks"].toArray()) {
            const QJsonObject t = v.toObject();
            if (rows.contains(t["id"].toString()))
                refreshRow(rows[t["id"].toString()], t);
        }
        if (ids.isEmpty() && note->text().isEmpty())
            note->setText(tr("This printer's firmware has nothing that can be changed while it runs. For everything else, see All settings."));

        // the staged restart
        const QJsonObject rs = r["restart"].toObject(), lastRestart = rs["last"].toObject();
        QStringList what;
        for (const auto &it : rs["items"].toArray())
            what << it.toObject()["what"].toString();
        QString text;
        if (restarting)
            text = tr("Restarting Klipper… (waiting for it to come back)");
        else if (rs["needed"].toBool())
            text = tr("<b>Needs restart (%1):</b> %2").arg(rs["service"].toString(), what.join("; ").toHtmlEscaped())
                   + (rs["allowed"].toBool() ? QString() : "<br><i>" + rs["why"].toString().toHtmlEscaped() + "</i>");
        else
            text = tr("No changes waiting for a restart.");
        if (!lastRestart.isEmpty() && !restarting)
            text += "<br>" + (lastRestart["ready"].toBool() ? tr("Last restart (%1): Klipper came back ready after %2 s.").arg(lastRestart["gcode"].toString()).arg(lastRestart["seconds"].toDouble())
                                                            : tr("Last restart (%1): <b>Klipper did not come back ready</b> (%2 %3).").arg(lastRestart["gcode"].toString(), lastRestart["state"].toString(), lastRestart["message"].toString().toHtmlEscaped()));
        restartText->setText(text);
        restartButton->setEnabled(!restarting && rs["needed"].toBool() && rs["allowed"].toBool());
        restartButton->setToolTip(rs["allowed"].toBool() ? tr("Apply the staged changes (%1): Klipper restarts for them").arg(what.join("; ")) : rs["why"].toString());
        restartBox->setVisible(running && r["klippy"].isString());
    }

    // One line for each controller chip: what it is set to and what it runs as now, and why it
    // cannot be simulated where it cannot (greyed). The choice itself is on the Hardware page.
    QLabel *chipsWhy = nullptr;     // the reason no chip can be simulated, where it is one for all
    struct ChipRow {
        QLabel *state = nullptr, *about = nullptr;
    };

    void showChips(const QJsonArray &list, bool running)
    {
        chipsBox->setVisible(!list.isEmpty());
        QStringList names;
        for (const auto &v : list)
            names << v.toObject()["name"].toString();
        if (names != chipNames) {
            while (QLayoutItem *it = chipGrid->takeAt(0)) {
                if (it->widget())
                    it->widget()->deleteLater();
                delete it;
            }
            chipRows.clear();
            int line = 0;
            for (const auto &v : list) {
                const QJsonObject c = v.toObject();
                const QString name = c["name"].toString();
                ChipRow w;
                auto *lab = new QLabel(tr("<b>%1</b> <small>(%2, Klipper's %3)</small>").arg(name.toHtmlEscaped(), c["family"].toString().toUpper(), c["klipper"].toString()));
                lab->setToolTip(tr("Firmware: %1").arg(c["firmware"].toString()));
                chipGrid->addWidget(lab, line, 0);
                w.state = new QLabel;
                w.state->setTextFormat(Qt::RichText);
                w.state->setWordWrap(true);
                chipGrid->addWidget(w.state, line, 3);
                w.about = new QLabel;
                w.about->setWordWrap(true);
                w.about->setEnabled(false);       // (greyed: the reason)
                chipGrid->addWidget(w.about, line + 1, 0, 1, 4);
                chipRows[name] = w;
                line += 2;
            }
            chipNames = names;
        }
        // one reason for all the chips (it differs by the chip's name in its example alone): said once
        // under them, not under each
        QString shared;
        bool oneReason = list.size() > 1;
        for (const auto &v : list) {
            const QJsonObject c = v.toObject();
            QString why = c["why_not"].toString();
            why.replace("chip." + c["name"].toString() + "=", QStringLiteral("chip.NAME="));
            if (why.isEmpty() || c["kind"].toString() == "simulated" || (!shared.isEmpty() && why != shared))
                oneReason = false;
            shared = why;
        }
        for (const auto &v : list) {
            const QJsonObject c = v.toObject();
            const QString name = c["name"].toString(), kind = c["kind"].toString();
            ChipRow &w = chipRows[name];
            const bool busy = chipPending.contains(name);
            QString st;
            const QString as = c["running_as"].toString();
            if (busy)
                st = tr("<i>working…</i>");
            else if (running && !as.isEmpty()) {
                st = as == kind ? tr("running %1").arg(as) : tr("running %1 · %2 from the next start").arg(as, kind);
                if (as == "simulated") {
                    st += tr(" · %1").arg(c["state"].toString());
                    if (c["commands"].isDouble())
                        st += tr(" · %1 commands").arg(c["commands"].toInteger());
                    if (c["late"].toInteger() > 0)
                        st += tr(" · %1 late").arg(c["late"].toInteger());
                }
                if (as == "simulated" && !c["dictionary_from"].toString().isEmpty())
                    st += tr(" · dictionary from %1").arg(c["dictionary_from"].toString().toHtmlEscaped());
                if (!c["note"].toString().isEmpty())
                    st += " · <b>" + c["note"].toString().toHtmlEscaped() + "</b>";
                if (!c["error"].toString().isEmpty())
                    st += "<br><b>" + tr("Stopped: %1").arg(c["error"].toString().toHtmlEscaped()) + "</b>";
            } else {
                st = tr("%1 at the next start").arg(c["said"].toString(kind).toHtmlEscaped());
            }
            w.state->setText(st);
            const QString why = c["why_not"].toString();
            w.about->setText(why.isEmpty() ? QString() : kind == "simulated" ? tr("Set to simulated manually; not offered here: %1").arg(why) : tr("Cannot be simulated here: %1").arg(why));
            w.about->setVisible(!why.isEmpty() && !oneReason);
        }
        if (oneReason) {
            if (!chipsWhy) {
                chipsWhy = new QLabel;
                chipsWhy->setWordWrap(true);
                chipsWhy->setEnabled(false);      // (greyed, as each chip's own)
                chipsBox->layout()->addWidget(chipsWhy);
            }
            chipsWhy->setText(tr("None of these chips can be simulated here: %1").arg(shared));
        }
        if (chipsWhy)
            chipsWhy->setVisible(oneReason);
        chipsHead->setText(tr("<b>Emulated</b>: runs the device's actual firmware in an emulated processor (most accurate). "
                              "<b>Simulated</b>: our own translation of the firmware's code into scribbler's engine (fast; only as accurate as our translation). "
                              "The choice for each chip is on the Hardware page; a change takes effect at the printer's next start%1.")
                               .arg(running ? tr(" (switch it off and on again)") : QString()));
        chipsHead->setToolTip(last["presets"].toObject()["chips_note"].toString());
    }

    void setChip(const QString &name, const QString &kind)
    {
        chipPending.insert(name);
        const QByteArray i = id.toUtf8(), v = QJsonDocument(QJsonObject{{"chip." + name, kind}}).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, name, kind](const QJsonObject &r) {
            chipPending.remove(name);
            note->setText(r["ok"].toBool() ? tr("Chip %1: %2 from the printer's next start.").arg(name, kind) : r["error"].toString());
            fetchSoon();
        });
        if (!last.isEmpty())
            display(last);
    }

    struct Row {
        QLabel *name = nullptr, *state = nullptr, *about = nullptr;
        QCheckBox *on = nullptr;
        QSpinBox *spin = nullptr;
        QPushButton *action = nullptr;
    };

    Row makeRow(const QJsonObject &t, int line)
    {
        Row w;
        const QString tid = t["id"].toString(), kind = t["value"].toObject()["kind"].toString();
        w.name = new QLabel("<b>" + t["label"].toString().toHtmlEscaped() + "</b>");
        w.name->setToolTip(t["description"].toString());
        grid->addWidget(w.name, line, 0);
        auto *controls = new QWidget;
        auto *cl = new QHBoxLayout(controls);
        cl->setContentsMargins(0, 0, 0, 0);
        const QJsonObject val = t["value"].toObject();
        if (kind == "switch" || kind == "factor") {
            w.on = new QCheckBox(tr("On"));
            cl->addWidget(w.on);
        }
        if (kind == "factor" || kind == "number") {
            w.spin = new QSpinBox;
            w.spin->setRange(val["min"].toInt(1), val["ui_max"].toInt(val["max"].toInt(10)));
            w.spin->setSuffix(kind == "factor" ? tr("x faster") : QString("x"));
            w.spin->setToolTip(kind == "factor" ? tr("How many times faster a heater at full power heats (on: %1x; here up to %2x)").arg(val["on"].toInt()).arg(val["ui_max"].toInt())
                                                : t["warning"].toString());
            cl->addWidget(w.spin);
        }
        cl->addStretch(1);
        grid->addWidget(controls, line, 1);
        w.state = new QLabel;
        w.state->setWordWrap(true);
        w.state->setTextFormat(Qt::RichText);
        grid->addWidget(w.state, line, 2);
        w.about = new QLabel;
        w.about->setWordWrap(true);
        w.about->setTextFormat(Qt::RichText);
        w.about->setEnabled(false);       // (greyed: the explanation)
        grid->addWidget(w.about, line + 1, 0, 1, 3);
        if (t["action"].isObject()) {
            w.action = new QPushButton(t["action"].toObject()["label"].toString());
            grid->addWidget(w.action, line + 2, 1);
            connect(w.action, &QPushButton::clicked, this, [this, tid] { prepare(tid); });
        }
        auto *sep = new QFrame;
        sep->setFrameShape(QFrame::HLine);
        sep->setFrameShadow(QFrame::Sunken);
        grid->addWidget(sep, line + 2, 2);
        if (w.on)
            connect(w.on, &QCheckBox::toggled, this, [this, tid, kind](bool on) {
                const QJsonObject t = find(tid);
                if (kind == "factor") {
                    const int n = rows[tid].spin->value(), deflt = t["value"].toObject()["on"].toInt(20);
                    setTweak(tid, !on ? QByteArray("\"off\"") : n == deflt ? QByteArray("\"on\"") : QByteArray::number(n));
                } else {
                    setTweak(tid, on ? "\"on\"" : "\"off\"");
                }
            });
        if (w.spin)
            connect(w.spin, &QSpinBox::editingFinished, this, [this, tid, kind] {
                const QJsonObject t = find(tid);
                const int n = rows[tid].spin->value();
                if (kind == "factor") {
                    if (rows[tid].on->isChecked())
                        setTweak(tid, n == t["value"].toObject()["on"].toInt(20) ? QByteArray("\"on\"") : QByteArray::number(n));
                } else {
                    setTweak(tid, QByteArray::number(n));
                }
            });
        return w;
    }

    QJsonObject find(const QString &tid) const
    {
        for (const auto &v : last["tweaks"].toArray())
            if (v.toObject()["id"].toString() == tid)
                return v.toObject();
        return {};
    }

    void refreshRow(Row &w, const QJsonObject &t)
    {
        const bool enabled = t["enabled"].toBool() && !pending.contains(t["id"].toString());
        const QJsonValue saved = t["saved"];
        const QString kind = t["value"].toObject()["kind"].toString();
        if (w.on) {
            QSignalBlocker b(w.on);
            w.on->setChecked(saved.isString() ? saved.toString() != "off" : saved.toDouble() > 1);
            w.on->setEnabled(enabled);
        }
        if (w.spin && !w.spin->hasFocus()) {
            QSignalBlocker b(w.spin);
            const int n = kind == "factor" ? (saved.isDouble() ? saved.toInt() : t["value"].toObject()["on"].toInt(20)) : int(saved.toDouble(1));
            if (n > w.spin->maximum())      // (set higher on the command line: shown as it is)
                w.spin->setMaximum(n);
            w.spin->setValue(n);
            w.spin->setEnabled(enabled && (kind != "factor" || (w.on && w.on->isChecked())));
        }
        QString state = t["state"].toString();
        if (t["pending"].toBool())
            state = "<b>" + state.toHtmlEscaped() + "</b>";
        else
            state = state.toHtmlEscaped();
        w.state->setText(pending.contains(t["id"].toString()) ? tr("<i>working…</i>") : state);
        QString about = t["description"].toString().toHtmlEscaped();
        if (!t["warning"].toString().isEmpty())
            about += "<br>" + tr("<b>Note:</b> %1").arg(t["warning"].toString().toHtmlEscaped());
        if (!t["enabled"].toBool() && !t["why_not"].toString().isEmpty())
            about += "<br>" + tr("<i>Not now: %1</i>").arg(t["why_not"].toString().toHtmlEscaped());
        w.about->setText(about);
        if (w.action) {
            const QJsonObject a = t["action"].toObject();
            w.action->setEnabled(a["enabled"].toBool() && !pending.contains(t["id"].toString()));
            w.action->setToolTip(a["enabled"].toBool() ? t["description"].toString() : a["why_not"].toString());
        }
    }

    void setTweak(const QString &tid, const QByteArray &value)
    {
        pending.insert(tid);
        QByteArray i = id.toUtf8(), t = tid.toUtf8();
        async(this, [i, t, value] { return take(nvm_tweak_set_json(i.constData(), t.constData(), value.constData())); }, [this, tid](const QJsonObject &r) {
            pending.remove(tid);
            QStringList notes;
            for (const auto &n : r["notes"].toArray())
                notes << n.toString();
            // (a refused profile: the host's reason under its row; nothing changed)
            AccelRow *ar = QStringList{"resonance", "accel_ideal", "accel_exact"}.contains(tid) ? accelRowOf(tid) : nullptr;
            if (ar) {
                ar->error->setText(r["ok"].toBool() ? QString() : tr("Not applied: %1. Nothing changed.").arg(r["error"].toString()));
                ar->error->setVisible(!r["ok"].toBool());
            }
            note->setText(r["ok"].toBool() ? tr("%1: %2").arg(find(tid)["label"].toString(), notes.join("; ")) : r["error"].toString());
            fetchSoon();
        });
        if (!last.isEmpty())
            display(last);
    }

    void prepare(const QString &tid)
    {
        pending.insert(tid);
        note->setText(tr("%1: working (Klipper probes the bed; this takes a few minutes)…").arg(find(tid)["label"].toString()));
        QByteArray i = id.toUtf8(), t = tid.toUtf8();
        async(this, [i, t] { return take(nvm_tweak_prepare_json(i.constData(), t.constData())); }, [this, tid](const QJsonObject &r) {
            pending.remove(tid);
            note->setText(r["ok"].toBool() ? tr("%1: done%2").arg(find(tid)["label"].toString(), r["staged"].toBool() ? tr("; a Klipper restart is needed to keep it") : QString())
                                           : r["error"].toString());
            fetchSoon();
        });
        if (!last.isEmpty())
            display(last);
    }

    void restartNow()
    {
        restarting = true;
        display(last);
        QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_tweaks_restart_json(i.constData())); }, [this](const QJsonObject &r) {
            restarting = false;
            note->setText(!r["ok"].toBool() ? r["error"].toString()
                          : r["ready"].toBool() ? tr("Klipper came back ready (%1 s).").arg(r["seconds"].toDouble())
                                                : tr("Klipper did not come back ready: %1 %2").arg(r["state"].toString(), r["message"].toString()));
            fetchSoon();
        });
    }

    QString id;
    QLabel *head, *note, *restartText;
    QCheckBox *advanced;
    QGridLayout *grid, *chipGrid;
    QGroupBox *restartBox, *chipsBox, *accelBox, *plasticBox;
    QLabel *plasticLine, *plasticTag, *plasticDetail;
    QPushButton *plasticMore;
    QCheckBox *plasticOn;
    QSpinBox *plasticKeep;
    QGridLayout *accelGrid;
    AccelRow resRow, idealRow, exactRow;
    QLabel *chipsHead;
    QMap<QString, ChipRow> chipRows;
    QStringList chipNames;
    QSet<QString> chipPending;
    QPushButton *restartButton;
    QTimer *timer;
    QJsonObject last;
    QStringList shownIds;
    QMap<QString, Row> rows;
    QSet<QString> pending;
    bool asking = false, restarting = false;
};

// The create dialog's two dials - print experience (Accurate / Balanced / Fast) and hardware
// (Emulated / Mixed / Simulated) - for the chosen model, and with "Advanced" every setting they
// set, editable; a dial then reads "Custom" when its settings match none of its presets.
class PresetDials : public QGroupBox
{
public:
    explicit PresetDials(QWidget *parent = nullptr) : QGroupBox(tr("Presets"), parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);     // (as tall as its rows: Advanced makes the dialog taller)
        auto *l = new QVBoxLayout(this);
        auto *form = new QFormLayout;
        print = new QComboBox;
        hardware = new QComboBox;
        form->addRow(tr("Print experience:"), print);
        // beside the choice: what it is a choice between (the owner's words: accuracy, not only speed)
        auto *hardwareRow = new QHBoxLayout;
        hardwareRow->addWidget(hardware);
        auto *difference = new QLabel(QStringLiteral("<a href=\"#\">%1</a>").arg(tr("What is the difference?")));
        difference->setToolTip(tr("Emulated or simulated controller chips"));
        connect(difference, &QLabel::linkActivated, this, [this] {
            QMessageBox::information(this, tr("Emulated or simulated"),
                tr("<p><b>Emulated</b>: the chip runs the device's actual firmware in an emulated processor. The most accurate; "
                   "it uses about one CPU core of this computer per chip.</p>"
                   "<p><b>Simulated</b>: our own translation of the firmware's code into scribbler's engine. Fast; only as "
                   "accurate as our translation.</p>"
                   "<p>The printer's own computer (Linux, Klipper, the screen) is always emulated. You can change the choice "
                   "later for each chip; it takes effect at the printer's next start.</p>"));
        });
        hardwareRow->addWidget(difference);
        held = new QLabel;
        held->setEnabled(false);
        held->hide();
        hardwareRow->addWidget(held);
        hardwareRow->addStretch(1);
        form->addRow(tr("Hardware:"), hardwareRow);
        l->addLayout(form);
        about = new QLabel;
        about->setWordWrap(true);
        about->setEnabled(false);
        l->addWidget(about);
        chips = new QLabel;
        chips->setWordWrap(true);
        l->addWidget(chips);
        advanced = new QCheckBox(tr("Advanced: every setting"));
        l->addWidget(advanced);
        settingsBox = new QWidget;
        // (two settings to a line: a dialog that fits a small screen)
        settingsForm = new QGridLayout(settingsBox);
        settingsForm->setContentsMargins(16, 0, 0, 0);
        settingsForm->setColumnStretch(1, 1);
        settingsForm->setColumnStretch(3, 1);
        l->addWidget(settingsBox);
        settingsBox->setVisible(false);
        connect(advanced, &QCheckBox::toggled, this, [this](bool on) {
            settingsBox->setVisible(on);
            QWidget *w = window();
            // (a form's rows squeeze below their size in a dialog that is shown already: held at the form's own height)
            settingsBox->setMinimumHeight(on ? settingsForm->sizeHint().height() : 0);
            // (not adjustSize: it keeps a window within two thirds of the screen)
            QTimer::singleShot(0, w, [w] {
                const int most = w->screen() ? w->screen()->availableGeometry().height() - 60 : 2000;
                w->resize(w->width(), qMin(most, qMax(w->minimumSizeHint().height(), w->sizeHint().height())));
            });
        });
        connect(print, &QComboBox::activated, this, [this] { dialTurned("print", print); });
        connect(hardware, &QComboBox::activated, this, [this] { dialTurned("hardware", hardware); });
    }

    // A model whose chips have one way to run (a generic printer's: simulated): the Hardware dial set to that
    // preset and held there, with why beside it; an empty preset lets it go again.
    void holdHardware(const QString &preset, const QString &why)
    {
        if (!preset.isEmpty())
            turn("hardware", preset);
        hardware->setEnabled(preset.isEmpty());
        held->setText(why);
        held->setVisible(!preset.isEmpty() && !why.isEmpty());
    }

    // The model chosen; the dials as the launcher's preferences have them.
    void setModel(const QString &model, const QString &printPreset, const QString &hardwarePreset)
    {
        modelId = model;
        values = QJsonObject();
        const QJsonObject r = view();
        if (!r["ok"].toBool()) {
            setEnabled(false);
            return;
        }
        setEnabled(true);
        presets = r["presets"].toObject();
        fill(print, "print");
        fill(hardware, "hardware");
        settings = r["settings"].toArray();
        // the editors for each setting
        while (QLayoutItem *it = settingsForm->takeAt(0)) {
            delete it->widget();
            delete it;
        }
        editors.clear();
        for (const auto &v : settings) {
            const QJsonObject s = v.toObject();
            const QString key = s["key"].toString(), kind = s["value"].toObject()["kind"].toString();
            QWidget *e;
            if (kind == "choice" || kind == "switch" || kind == "factor") {
                auto *c = new QComboBox;
                if (kind == "choice")
                    for (const auto &ch : s["value"].toObject()["choices"].toArray())
                        c->addItem(ch.toString(), ch.toString());
                else if (kind == "switch")
                    c->addItem(tr("on"), "on"), c->addItem(tr("off"), "off");
                else {
                    c->addItem(tr("off"), "off");
                    c->addItem(tr("on (%1x)").arg(s["value"].toObject()["on"].toInt()), "on");
                    for (int n : {10, 30})
                        c->addItem(tr("%1x").arg(n), n);
                }
                connect(c, &QComboBox::activated, this, [this, key, c] { edited(key, QJsonValue::fromVariant(c->currentData())); });
                e = c;
            } else {
                auto *sp = new QSpinBox;
                sp->setRange(s["value"].toObject()["min"].toInt(1), s["value"].toObject()["max"].toInt(10));
                connect(sp, &QSpinBox::valueChanged, this, [this, key](int n) { edited(key, n); });
                e = sp;
            }
            QString tip = s["description"].toString();
            if (!s["warning"].toString().isEmpty())
                tip += "\n" + s["warning"].toString();
            if (!s["needs_agent"].toString().isEmpty())
                tip += "\n" + s["needs_agent"].toString();
            if (s["firmware"].toArray().contains("simpleaf") && !s["firmware"].toArray().contains("any"))
                tip += "\n" + tr("SimpleAF only: saved for when it is installed.");
            e->setToolTip(tip);
            auto *lab = new QLabel(s["label"].toString() + (s["advanced"].toBool() ? tr(" (advanced)") : QString()) + ":");
            lab->setToolTip(tip);
            const int n = editors.size();
            lab->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            settingsForm->addWidget(lab, n / 2, (n % 2) * 2);
            settingsForm->addWidget(e, n / 2, (n % 2) * 2 + 1, Qt::AlignLeft);
            editors[key] = e;
        }
        turn("print", printPreset);
        turn("hardware", hardwarePreset);
    }

    // What was chosen: {"print", "hardware", "settings"} (the settings only when edited one by one).
    QJsonObject choice() const
    {
        QJsonObject c{{"print", print->currentData().toString()}, {"hardware", hardware->currentData().toString()}};
        QJsonObject s = values;
        s.remove("preset_print");
        s.remove("preset_hardware");
        c["settings"] = s;
        return c;
    }
    QString printPreset() const { return print->currentData().toString(); }
    QString hardwarePreset() const { return hardware->currentData().toString(); }

    // For the selftest: "dial print|hardware NAME", "advanced on|off", "set KEY VALUE"
    void play(const QString &what, const QString &arg)
    {
        if (what == "dial") {
            QComboBox *c = arg.section(' ', 0, 0) == "print" ? print : hardware;
            const int i = c->findData(arg.section(' ', 1, 1));
            if (i >= 0) {
                c->setCurrentIndex(i);
                dialTurned(arg.section(' ', 0, 0), c);
            }
        } else if (what == "advanced") {
            advanced->setChecked(arg == "on");
        } else if (what == "set") {
            const QString key = arg.section(' ', 0, 0), v = arg.section(' ', 1);
            if (auto *c = qobject_cast<QComboBox *>(editors.value(key))) {
                const int i = c->findText(v) >= 0 ? c->findText(v) : c->findData(v);
                if (i >= 0) {
                    c->setCurrentIndex(i);
                    edited(key, QJsonValue::fromVariant(c->currentData()));
                }
            } else if (auto *s = qobject_cast<QSpinBox *>(editors.value(key))) {
                s->setValue(v.toInt());
            }
        }
    }

private:
    QJsonObject view() const
    {
        return take(nvm_tweaks_model_json(modelId.toUtf8().constData(), QJsonDocument(values).toJson(QJsonDocument::Compact).constData()));
    }

    void fill(QComboBox *c, const QString &dial)
    {
        QSignalBlocker b(c);
        c->clear();
        const QJsonObject ps = presets[dial].toObject();
        for (const auto &k : presets[dial + "_order"].toArray())
            c->addItem(ps[k.toString()].toObject()["label"].toString(), k.toString());
        c->addItem(tr("Custom"), "custom");
        // (Custom is what the dial says; it is not chosen)
        auto *m = qobject_cast<QStandardItemModel *>(c->model());
        if (m)
            m->item(c->count() - 1)->setEnabled(false);
    }

    // A preset chosen: its settings into the editors
    void turn(const QString &dial, const QString &preset)
    {
        QComboBox *c = dial == "print" ? print : hardware;
        int i = c->findData(preset);
        if (i < 0 || preset == "custom")
            i = c->findData(dial == "print" ? "accurate" : "mixed");
        c->setCurrentIndex(i);
        const QJsonObject s = presets[dial].toObject()[c->currentData().toString()].toObject()["settings"].toObject();
        for (auto it = s.begin(); it != s.end(); ++it) {
            if (it.value().isNull())
                values.remove(it.key());
            else
                values[it.key()] = it.value();
        }
        values["preset_" + dial] = c->currentData().toString();
        refresh();
    }

    void dialTurned(const QString &dial, QComboBox *c)
    {
        if (c->currentData().toString() == "custom")
            return;
        turn(dial, c->currentData().toString());
        custom = false;
        // (the other dial's own edits stay)
    }

    void edited(const QString &key, const QJsonValue &v)
    {
        values[key] = v;
        custom = true;
        refresh();
    }

    // the editors from the values, the dials from the core's matching
    void refresh()
    {
        const QJsonObject r = view();
        const QJsonObject d = r["dials"].toObject();
        for (const auto &[dial, c] : {std::pair<QString, QComboBox *>{"print", print}, {"hardware", hardware}}) {
            QSignalBlocker b(c);
            c->setCurrentIndex(qMax(0, c->findData(d[dial].toString())));
        }
        for (const auto &v : r["settings"].toArray()) {
            const QJsonObject s = v.toObject();
            QWidget *e = editors.value(s["key"].toString());
            const QJsonValue cur = s["current"];
            if (auto *c = qobject_cast<QComboBox *>(e)) {
                QSignalBlocker b(c);
                int i = c->findData(cur.toVariant());
                if (i < 0 && cur.isDouble()) {       // a factor not in the list
                    c->addItem(tr("%1x").arg(cur.toDouble()), cur.toDouble());
                    i = c->count() - 1;
                }
                c->setCurrentIndex(qMax(0, i));
            } else if (auto *sp = qobject_cast<QSpinBox *>(e)) {
                QSignalBlocker b(sp);
                sp->setValue(int(cur.toDouble(1)));
            }
        }
        const QString pa = presets["print"].toObject()[print->currentData().toString()].toObject()["about"].toString();
        const QString ha = presets["hardware"].toObject()[hardware->currentData().toString()].toObject()["about"].toString();
        about->setText((pa.isEmpty() ? tr("Print: custom settings.") : pa) + "\n" + (ha.isEmpty() ? tr("Hardware: custom settings.") : ha));
        chips->setText(r["chips_note"].toString());
    }

    QComboBox *print, *hardware;
    QLabel *held;       // why the Hardware dial is held (holdHardware)
    QLabel *about, *chips;
    QCheckBox *advanced;
    QWidget *settingsBox;
    QGridLayout *settingsForm;
    QString modelId;
    QJsonObject presets, values;
    QJsonArray settings;
    QMap<QString, QWidget *> editors;
    bool custom = false;
};
