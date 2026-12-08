// Faults (F3, fault injection): the Faults panel and menu, the dialog that sets one, the fault plan editor, the
// banner while one is on, and the words beside the pill.
//
// Every fault acts on the emulated hardware - a thermistor's reading, a heater's power, an end switch, a probe, a
// motor's steps, the filament, the mains - never on Klipper's or the printer's files (scribbler_core::faults, the
// emulator's fault_rules.h). The firmware finds out by its sensors; this window only shows what is set and what the
// firmware said. Nothing here clears a fault by itself: a fault ends when it is cleared, at its own end time, or when
// the printer is switched off.
#pragma once
#include "shell.h"
#include "widgets.h"

namespace faults {

// a part's word and a kind's numbers into the words scribbler fault ID set takes: "x_motor=slip:2%@8000"
inline QString words(const QString &part, const QString &kind, const QStringList &numbers)
{
    QString w = part + "=" + kind;
    if (!numbers.isEmpty())
        w += ":" + numbers.join(kind == QLatin1String("slip") ? QStringLiteral("@") : QStringLiteral("/"));
    return w;
}

inline QString unitSuffix(const QString &unit)
{
    if (unit == QLatin1String("pct"))
        return QStringLiteral("%");
    if (unit == QLatin1String("mm/s2") || unit == QLatin1String("n"))
        return QString();
    return unit;
}

inline QString number(double v)
{
    return QString::number(v, 'g', 6);
}

// "14:02:11" of a record's "set_utc" ("2026-12-07T14:02:11.3Z"), in local time
inline QString clock(const QString &utc)
{
    QDateTime t = QDateTime::fromString(utc, Qt::ISODateWithMs);
    if (!t.isValid())
        t = QDateTime::fromString(utc, Qt::ISODate);
    return t.isValid() ? t.toLocalTime().toString(QStringLiteral("HH:mm:ss")) : utc;
}

}  // namespace faults

// One fault: its kind, its numbers, when, for how long. The same fault as a command line under it.
class FaultDialog : public QDialog
{
public:
    FaultDialog(const QString &printer, const QJsonObject &part, const QString &kind, QWidget *parent) : QDialog(parent), id(printer), part(part)
    {
        const bool power = part["type"].toString() == QLatin1String("power");
        setWindowTitle(tr("Fault: %1").arg(part["label"].toString().toLower()));
        setMinimumWidth(620);
        auto *v = new QVBoxLayout(this);
        auto *detail = new QLabel(tr("%1 - %2.").arg(part["label"].toString(), part["acts_on"].toString()) +
                                  (part["footnote"].toString().isEmpty() ? QString() : QStringLiteral("<br><small>%1</small>").arg(part["footnote"].toString().toHtmlEscaped())));
        detail->setWordWrap(true);
        detail->setTextFormat(Qt::RichText);
        v->addWidget(detail);
        auto *form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        // the kinds, each with what it does and what the firmware usually says
        auto *kindsBox = new QWidget;
        auto *kl = new QVBoxLayout(kindsBox);
        kl->setContentsMargins(0, 0, 0, 0);
        group = new QButtonGroup(this);
        const QJsonArray kinds = part["kinds"].toArray();
        for (qsizetype i = 0; i < kinds.size(); i++) {
            const QJsonObject k = kinds[i].toObject();
            auto *row = new QWidget;
            auto *rl = new QGridLayout(row);
            rl->setContentsMargins(0, 2, 0, 2);
            auto *r = new QRadioButton(k["label"].toString());
            QFont f = r->font();
            f.setWeight(QFont::DemiBold);
            r->setFont(f);
            group->addButton(r, int(i));
            rl->addWidget(r, 0, 0, 1, 2);
            QString say = k["effect"].toString();
            if (!k["reaction"].toString().isEmpty())
                say += (k["reaction_by"].toString() == QLatin1String("printer") ? tr(" The printer usually reports: \"%1\".") : tr(" Klipper usually reports: \"%1\"."))
                           .arg(k["reaction"].toString());
            auto *l = new QLabel(say);
            l->setWordWrap(true);
            l->setContentsMargins(22, 0, 0, 0);
            l->setEnabled(false);
            rl->addWidget(l, 1, 0, 1, 2);
            // its numbers
            QList<QLineEdit *> edits;
            auto *nums = new QHBoxLayout;
            nums->setContentsMargins(22, 0, 0, 0);
            for (const auto &pv : k["params"].toArray()) {
                const QJsonObject p = pv.toObject();
                auto *e = new QLineEdit(faults::number(p["default"].toDouble()));
                e->setMaximumWidth(90);
                e->setProperty("unit", p["unit"].toString());
                nums->addWidget(e);
                const QString u = faults::unitSuffix(p["unit"].toString());
                nums->addWidget(new QLabel(u.isEmpty() ? p["label"].toString() : u + " " + p["label"].toString()));
                connect(e, &QLineEdit::textChanged, this, [this] { follow(); });
                edits << e;
            }
            nums->addStretch(1);
            if (!edits.isEmpty())
                rl->addLayout(nums, 2, 0, 1, 2);
            params << edits;
            kl->addWidget(row);
            if (k["id"].toString() == kind || (kind.isEmpty() && i == 0))
                r->setChecked(true);
        }
        connect(group, &QButtonGroup::idClicked, this, [this] { follow(); });
        form->addRow(tr("Fault"), kindsBox);
        // when
        auto *whenRow = new QHBoxLayout;
        when = new QComboBox;
        when->addItem(tr("Now"), "now");
        when->addItem(tr("After a delay"), "after");
        // (the cables', networks' and storage's faults are set by scribbler, not timed in the emulator: no height)
        const bool byHost = !part["how"].toString().isEmpty();
        if (!power && !byHost)
            when->addItem(tr("At a height (Z)"), "z");
        when->addItem(tr("At a layer"), "layer");
        when->addItem(tr("At print progress"), "progress");
        when->addItem(tr("When Klipper logs"), "log");
        whenValue = new QLineEdit;
        whenRow->addWidget(when);
        whenRow->addWidget(whenValue, 1);
        whenHint = new QLabel;
        whenHint->setWordWrap(true);
        whenHint->setEnabled(false);
        auto *wb = new QVBoxLayout;
        wb->addLayout(whenRow);
        wb->addWidget(whenHint);
        form->addRow(tr("When"), wb);
        // for how long
        auto *spanRow = new QHBoxLayout;
        span = new QComboBox;
        if (power) {
            span->addItem(tr("Stay off"), "");
            span->addItem(tr("Restore power after"), "for");
        } else {
            span->addItem(tr("Until cleared"), "");
            span->addItem(tr("For a duration"), "for");
            if (!byHost)
                span->addItem(tr("Intermittent"), "intermittent");
        }
        spanValue = new QLineEdit;
        spanRow->addWidget(span);
        spanRow->addWidget(spanValue, 1);
        form->addRow(power ? tr("Then") : tr("For how long"), spanRow);
        seed = new QSpinBox;
        seed->setRange(0, 1000000);
        seed->setValue(1);
        seed->setToolTip(tr("Random choices (bursts, slips) come from this seed and the printer's clock: the same seed repeats a run"));
        form->addRow(tr("Seed"), seed);
        // a fault that can change what is stored (damaged data): a snapshot first, ticked
        snapshot = new QCheckBox(tr("Take a snapshot of the printer first"));
        snapshot->setChecked(true);
        snapshot->setToolTip(tr("Damaged data can end up written back to the printer's storage for good. The snapshot lets you go back to how it is "
                                "now (Snapshots in the launcher)."));
        form->addRow(QString(), snapshot);
        v->addLayout(form);
        if (power) {
            auto *n = new QLabel(tr("Like pulling the plug: the mains signal drops first (where the printer monitors it), the power supply holds for its "
                                    "hold-up time, then every board and chip stops at once. Data already written to storage is kept; resuming is up "
                                    "to the firmware. Not simulated: brown-outs, the storage chip's write cache."));
            n->setWordWrap(true);
            n->setEnabled(false);
            v->addWidget(n);
        }
        cli = new QLabel;
        cli->setTextInteractionFlags(Qt::TextSelectableByMouse);
        cli->setWordWrap(true);
        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        cli->setFont(mono);
        v->addWidget(cli);
        error = new QLabel;
        error->setWordWrap(true);
        QPalette ep = error->palette();
        ep.setColor(QPalette::WindowText, shell::look().badText);
        error->setPalette(ep);
        error->hide();
        v->addWidget(error);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
        setButton = bb->addButton(power ? tr("Cut power") : tr("Apply"), QDialogButtonBox::AcceptRole);
        v->addWidget(bb);
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(bb, &QDialogButtonBox::accepted, this, [this] { send(); });
        connect(when, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
            const QString w = when->currentData().toString();
            whenValue->setText(w == "after" ? "30s" : w == "z" ? "2.4" : w == "layer" ? "5" : w == "progress" ? "40%" : w == "log" ? "Move out of range" : QString());
            follow();
        });
        connect(span, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
            const QString s = span->currentData().toString();
            spanValue->setText(s == "for" ? "10s" : s == "intermittent" ? "200ms/5s" : QString());
            follow();
        });
        connect(whenValue, &QLineEdit::textChanged, this, [this] { follow(); });
        connect(spanValue, &QLineEdit::textChanged, this, [this] { follow(); });
        connect(seed, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { follow(); });
        connect(snapshot, &QCheckBox::toggled, this, [this] { follow(); });
        follow();
    }

    QString chosenWords() const
    {
        const int k = group->checkedId();
        const QJsonObject kind = part["kinds"].toArray().at(qMax(k, 0)).toObject();
        // (a bare number is in the unit beside its field; one typed with its own unit stays as typed)
        QStringList nums;
        if (k >= 0 && k < params.size())
            for (QLineEdit *e : params[k])
                nums << e->text().trimmed();
        return faults::words(part["name"].toString(), kind["id"].toString(), nums);
    }
    QString at() const
    {
        const QString w = when->currentData().toString(), x = whenValue->text().trimmed();
        if (w == "now")
            return QStringLiteral("now");
        if (w == "after")
            return "+" + x;
        return w + "=" + x;
    }
    QString forHow() const
    {
        const QString s = span->currentData().toString(), x = spanValue->text().trimmed();
        return s.isEmpty() ? QString() : s == "intermittent" ? "intermittent:" + x : x;
    }

private:
    void follow()
    {
        const QString w = when->currentData().toString();
        whenValue->setVisible(w != "now");
        spanValue->setVisible(!span->currentData().toString().isEmpty());
        const int k = group->checkedId();
        const bool changes = part["kinds"].toArray().at(qMax(k, 0)).toObject()["changes_storage"].toBool();
        snapshot->setVisible(changes);
        const bool byHost = !part["how"].toString().isEmpty();
        if (w == "after" && byHost)
            whenHint->setText(tr("Timed by scribbler on your computer's clock, within about half a second."));
        else
            whenHint->setText(w == "z" || w == "after" || w == "now" ? tr("Exact: timed by the emulator on the printer's own clock.")
                                                                     : tr("Detected by scribbler from Moonraker and Klipper's log, within about half a second (the delay is "
                                                                          "recorded in faults.log)."));
        QString line = QStringLiteral("scribbler fault %1 set %2").arg(id, chosenWords());
        if (at() != "now")
            line += " --at " + at();
        if (!forHow().isEmpty())
            line += " --for " + forHow();
        if (seed->value() != 1)
            line += QStringLiteral(" --seed %1").arg(seed->value());
        if (changes && !snapshot->isChecked())
            line += QStringLiteral(" --no-snapshot");
        cli->setText(tr("Command line: %1").arg(line));
    }
    void send()
    {
        setButton->setEnabled(false);
        QJsonObject op{{"op", "set"}, {"words", chosenWords()}, {"at", at()}, {"for", forHow()}, {"seed", seed->value()}, {"snapshot", snapshot->isChecked()}};
        const QByteArray i = id.toUtf8(), j = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_fault_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            setButton->setEnabled(true);
            if (r["ok"].toBool()) {
                accept();
                return;
            }
            error->setText(r["error"].toString());
            error->show();
        });
    }

    QString id;
    QJsonObject part;
    QButtonGroup *group = nullptr;
    QList<QList<QLineEdit *>> params;
    QComboBox *when = nullptr, *span = nullptr;
    QLineEdit *whenValue = nullptr, *spanValue = nullptr;
    QLabel *whenHint = nullptr, *cli = nullptr, *error = nullptr;
    QSpinBox *seed = nullptr;
    QCheckBox *snapshot = nullptr;
    QPushButton *setButton = nullptr;
};

// A fault plan: a list of faults with their times, kept in the printer's folder (faults/NAME.json), run at will - the
// same file run-test --faults and recipes take.
class FaultPlanDialog : public QDialog
{
public:
    FaultPlanDialog(const QString &printer, QWidget *parent) : QDialog(parent), id(printer)
    {
        setWindowTitle(tr("Fault plan"));
        resize(640, 460);
        auto *v = new QVBoxLayout(this);
        auto *about = new QLabel(tr("A list of faults and when they trigger, as JSON: [{\"set\": \"x_motor=skip:2mm\", \"at\": \"layer=5\"}, "
                                    "{\"set\": \"nozzle_thermistor=open\", \"at\": \"+60s\", \"for\": \"10s\"}]. Plans are saved in the printer's "
                                    "folder (faults/) and can also be used by scribbler run-test --faults and by recipes. Faults are cleared when the "
                                    "printer is switched off; run the plan again to restore them."));
        about->setWordWrap(true);
        v->addWidget(about);
        auto *row = new QHBoxLayout;
        saved = new QComboBox;
        saved->setMinimumWidth(220);
        row->addWidget(new QLabel(tr("Saved plans:")));
        row->addWidget(saved, 1);
        name = new QLineEdit(QStringLiteral("plan"));
        row->addWidget(new QLabel(tr("Name:")));
        row->addWidget(name);
        v->addLayout(row);
        text = new QPlainTextEdit;
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        text->setPlainText(QStringLiteral("[\n  {\"set\": \"x_motor=skip:2mm\", \"at\": \"layer=5\"}\n]\n"));
        v->addWidget(text, 1);
        said = new QLabel;
        said->setWordWrap(true);
        v->addWidget(said);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
        auto *save = bb->addButton(tr("Save"), QDialogButtonBox::ActionRole);
        auto *run = bb->addButton(tr("Run now"), QDialogButtonBox::ActionRole);
        v->addWidget(bb);
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(save, &QPushButton::clicked, this, [this] { ask(QJsonObject{{"op", "plan_save"}, {"name", name->text()}, {"steps", steps()}}, tr("Saved as %1")); });
        connect(run, &QPushButton::clicked, this, [this] { ask(QJsonObject{{"op", "plan_run"}, {"steps", steps()}}, tr("Faults applied.")); });
        connect(saved, QOverload<int>::of(&QComboBox::activated), this, [this](int i) { openPlan(saved->itemData(i).toString()); });
        list();
    }

private:
    QJsonArray steps() const { return QJsonDocument::fromJson(text->toPlainText().toUtf8()).array(); }
    void list()
    {
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_fault_json(i.constData(), "{\"op\": \"plans\"}")); }, [this](const QJsonObject &r) {
            saved->clear();
            for (const auto &p : r["plans"].toArray())
                saved->addItem(QFileInfo(p.toString()).completeBaseName(), p.toString());
            if (!saved->count())
                saved->addItem(tr("(none yet)"));
        });
    }
    void openPlan(const QString &path)
    {
        if (path.isEmpty())
            return;
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "plan_read"}, {"path", path}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_fault_json(i.constData(), j.constData())); }, [this, path](const QJsonObject &r) {
            if (r["ok"].toBool()) {
                text->setPlainText(QString::fromUtf8(QJsonDocument(r["steps"].toArray()).toJson(QJsonDocument::Indented)));
                name->setText(QFileInfo(path).completeBaseName());
            }
            said->setText(r["ok"].toBool() ? QString() : r["error"].toString());
        });
    }
    void ask(const QJsonObject &op, const QString &done)
    {
        if (QJsonDocument::fromJson(text->toPlainText().toUtf8()).isNull()) {
            said->setText(tr("Not valid JSON: expected a list of {\"set\", \"at\", \"for\"} objects."));
            return;
        }
        const QByteArray i = id.toUtf8(), j = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_fault_json(i.constData(), j.constData())); }, [this, done](const QJsonObject &r) {
            said->setText(r["ok"].toBool() ? done.arg(r["path"].toString()) : r["error"].toString());
            list();
        });
    }

    QString id;
    QComboBox *saved = nullptr;
    QLineEdit *name = nullptr;
    QPlainTextEdit *text = nullptr;
    QLabel *said = nullptr;
};

// The banner once the firmware has reacted to a fault that is on: what it is, since when, and the reaction in Klipper's
// own words with how long after the fault it came. Amber; red for a heater stuck on (it keeps heating after Klipper's shutdown), which offers
// "Cut the power…".
class FaultBanner : public QFrame
{
public:
    std::function<void(int)> onClear;          // a fault's number
    std::function<void()> onCut, onLog;

    FaultBanner()
    {
        setObjectName(QStringLiteral("faultBanner"));
        auto *h = new QHBoxLayout(this);
        h->setContentsMargins(14, 6, 14, 6);
        h->setSpacing(12);
        icon = new QLabel(QStringLiteral("!"));
        icon->setFixedSize(22, 22);
        icon->setAlignment(Qt::AlignCenter);
        h->addWidget(icon, 0, Qt::AlignVCenter);
        auto *v = new QVBoxLayout;
        v->setSpacing(2);
        v->setContentsMargins(0, 0, 0, 0);
        title = new QLabel;
        QFont f = title->font();
        f.setWeight(QFont::DemiBold);
        title->setFont(f);
        title->setWordWrap(true);
        more = new QLabel;
        more->setWordWrap(true);
        more->setTextFormat(Qt::RichText);
        for (QLabel *l : {title, more}) {
            QSizePolicy sp(QSizePolicy::Preferred, QSizePolicy::Minimum);
            sp.setHeightForWidth(true);
            l->setSizePolicy(sp);
        }
        v->addWidget(title);
        v->addWidget(more);
        h->addLayout(v, 1);
        h->setAlignment(v, Qt::AlignVCenter);
        clear = new QPushButton(tr("Clear fault"));
        cut = new QPushButton(tr("Cut power…"));
        log = new QPushButton(tr("Klipper's log"));
        for (QPushButton *b : {clear, cut, log}) {
            b->setProperty("bb", "plain");
            h->addWidget(b, 0, Qt::AlignVCenter);
        }
        connect(clear, &QPushButton::clicked, this, [this] { if (onClear) onClear(current); });
        connect(cut, &QPushButton::clicked, this, [this] { if (onCut) onCut(); });
        connect(log, &QPushButton::clicked, this, [this] { if (onLog) onLog(); });
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    // as high as its words need at the width it has (a toolbar asks for the size, not the height for a width)
    QSize sizeHint() const override
    {
        const int w = qMax(width(), 600);
        return QSize(w, layout()->hasHeightForWidth() ? layout()->heightForWidth(w) : layout()->sizeHint().height());
    }
    QSize minimumSizeHint() const override { return QSize(300, sizeHint().height()); }

    // the status's "faults"; whether there is something to show
    bool set(const QJsonObject &f)
    {
        const QJsonArray on = f["on"].toArray();
        if (on.isEmpty())
            return false;
        // shown when the firmware has reacted to one that is on, or while a heater is stuck on (that one first)
        const int reacted = f["reaction"].toObject()["id"].toInt();
        QJsonObject pick;
        for (const auto &x : on)
            if (x.toObject()["danger"].toBool() || (pick.isEmpty() && x.toObject()["id"].toInt() == reacted))
                pick = x.toObject();
        if (pick.isEmpty())
            return false;
        current = pick["id"].toInt();
        const bool red = pick["danger"].toBool();
        title->setText(tr("Fault active: %1 %2 (since %3)%4")
                           .arg(pick["part_label"].toString().toLower(), pick["kind_label"].toString().toLower(), faults::clock(pick["fired_utc"].toString().isEmpty() ? pick["set_utc"].toString() : pick["fired_utc"].toString()),
                                on.size() > 1 ? tr(" (+%1 more)").arg(on.size() - 1) : QString()));
        QString m;
        const QJsonObject emu = pick["emulator"].toObject(), re = f["reaction"].toObject();
        if (re["id"].toInt() == current && !re["said"].toString().isEmpty())
            m = (re["by"].toString() == QLatin1String("printer") ? tr("The printer at %1: <b>%2</b> (%3 s after the fault).") : tr("Klipper at %1: <b>%2</b> (%3 s after the fault)."))
                    .arg(faults::clock(re["utc"].toString()), re["said"].toString().toHtmlEscaped()).arg(re["after_s"].toDouble());
        else if (!pick["reaction_usual"].toString().isEmpty())
            m = (pick["reaction_by"].toString() == QLatin1String("printer") ? tr("The printer usually reports \"%1\". No response yet.") : tr("Klipper usually reports \"%1\". No response yet."))
                    .arg(pick["reaction_usual"].toString().toHtmlEscaped());
        if (emu.contains("part_c"))
            m += tr(" Actual temperature: %1 °C.").arg(emu["part_c"].toDouble(), 0, 'f', 0);
        if (emu.contains("lost_mm"))
            m += tr(" Position lost: %1 mm.").arg(emu["lost_mm"].toDouble(), 0, 'f', 2);
        if (red)
            m += tr(" <b>The heater keeps heating after the shutdown</b>, like a welded relay. Nothing in the printer can turn it off: clear the "
                    "fault or cut power.");
        more->setText(m);
        cut->setVisible(red);
        const shell::Look l = shell::look();
        const QColor back = red ? l.badBack : l.waitBack, line = red ? l.badLine : l.noteLine, head = red ? l.badText : l.waitText, body = red ? l.badMore : l.noteText;
        setStyleSheet(QStringLiteral("QFrame#faultBanner { background: %1; border-bottom: 1px solid %2; } QLabel { color: %3; background: transparent; }")
                          .arg(back.name(), line.name(), body.name()));
        title->setStyleSheet(QStringLiteral("color: %1;").arg(head.name()));
        icon->setStyleSheet(QStringLiteral("background: %1; color: %2; border-radius: 11px; font-weight: bold;").arg(head.name(), back.name()));
        QTimer::singleShot(0, this, [this] { fit(); });
        return true;
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QFrame::resizeEvent(e);
        if (e->size().width() != e->oldSize().width())
            QTimer::singleShot(0, this, [this] { fit(); });
    }

private:
    void fit()
    {
        if (height() != sizeHint().height()) {
            setFixedHeight(sizeHint().height());
            updateGeometry();
        }
    }
    QLabel *icon = nullptr, *title = nullptr, *more = nullptr;
    QPushButton *clear = nullptr, *cut = nullptr, *log = nullptr;
    int current = 0;
};

// The Faults panel: what is on, armed or waiting at its top (each with Clear), Clear all and Fault plan…, then this
// printer's parts by group, each with Set… (the dialog) or Clear. The menu "Faults" has the same, by group.
class FaultsPanel : public QWidget
{
public:
    std::function<void()> onChanged;           // something was set or cleared: the window asks the status again

    explicit FaultsPanel(const QString &printer) : id(printer)
    {
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *inner = new QWidget;
        lay = new QVBoxLayout(inner);
        lay->setContentsMargins(10, 8, 10, 8);
        lay->setSpacing(6);
        top = new QLabel;
        top->setWordWrap(true);
        top->setTextFormat(Qt::RichText);
        top->hide();
        lay->addWidget(top);
        topButtons = new QHBoxLayout;
        lay->addLayout(topButtons);
        auto *row = new QHBoxLayout;
        auto *all = new QPushButton(tr("Clear all"));
        auto *plan = new QPushButton(tr("Fault plan…"));
        row->addWidget(all);
        row->addWidget(plan);
        row->addStretch(1);
        lay->addLayout(row);
        rows = new QVBoxLayout;
        lay->addLayout(rows);
        auto *note = new QLabel(tr("Simulated hardware failures. The firmware detects them through its own sensors, as on a real printer. Faults are "
                                   "cleared when the printer is switched off."));
        note->setWordWrap(true);
        note->setEnabled(false);
        lay->addWidget(note);
        lay->addStretch(1);
        scroll->setWidget(inner);
        outer->addWidget(scroll);
        connect(all, &QPushButton::clicked, this, [this] { clearFault(QStringLiteral("all")); });
        connect(plan, &QPushButton::clicked, this, [this] { FaultPlanDialog(id, window()).exec(); changed(); });
    }

    // the window's status: the parts once the printer runs; what is on, armed, waiting
    void sync(const QJsonObject &status, bool running)
    {
        setEnabled(running);
        if (running && parts.isEmpty() && !asking)
            loadParts();
        state = status["faults"].toObject();
        const QJsonArray on = state["on"].toArray(), armed = state["armed"].toArray(), waiting = state["waiting"].toArray();
        QStringList lines;
        auto line = [](const QJsonObject &f, const QString &what) {
            return QStringLiteral("<b>%1</b> %2 %3 · <i>%4</i>")
                .arg(what, f["part_label"].toString().toHtmlEscaped(), f["kind_label"].toString().toLower().toHtmlEscaped(),
                     QObject::tr("set %1 by %2, %3").arg(faults::clock(f["set_utc"].toString()), f["by"].toString(), f["at"].toString() == "now" ? f["for"].toString() : f["at"].toString()));
        };
        for (const auto &x : on)
            lines << line(x.toObject(), tr("Active:"));
        for (const auto &x : armed)
            lines << line(x.toObject(), tr("Armed:"));
        for (const auto &x : waiting)
            lines << line(x.toObject(), tr("Waiting:"));
        const QString html = lines.join("<br>");
        {   // (its colours from the theme as it is now: light or dark may have been switched since)
            const shell::Look l = shell::look();
            const QString css = on.isEmpty() ? QStringLiteral("background: %1; color: %2; padding: 6px; border-radius: 6px;").arg(l.picked.name(), l.link.name())
                                             : QStringLiteral("background: %1; color: %2; padding: 6px; border-radius: 6px;").arg(l.waitBack.name(), l.waitText.name());
            if (css != top->styleSheet())
                top->setStyleSheet(css);
        }
        if (html != shownTop) {
            shownTop = html;
            top->setText(html);
            top->setVisible(!html.isEmpty());
            while (QLayoutItem *it = topButtons->takeAt(0)) {
                delete it->widget();
                delete it;
            }
            for (const QJsonArray &list : {on, armed, waiting})
                for (const auto &x : list) {
                    const QJsonObject f = x.toObject();
                    auto *b = new QPushButton(tr("Clear #%1 %2").arg(f["id"].toInt()).arg(f["part"].toString()));
                    const int n = f["id"].toInt();
                    connect(b, &QPushButton::clicked, this, [this, n] { clearFault(QString::number(n)); });
                    topButtons->addWidget(b);
                }
            topButtons->addStretch(1);
            markRows();
        }
    }

    int onCount() const { return int(state["on"].toArray().size()); }
    int armedCount() const { return int(state["armed"].toArray().size() + state["waiting"].toArray().size()); }
    QJsonObject faultsState() const { return state; }

    // the Faults menu: by group, each part's kinds; the panel, a plan, Clear all
    void fillMenu(QMenu *menu, QAction *showPanel)
    {
        menu->clear();
        QMap<QString, QMenu *> groups;
        for (const auto &gv : groupOrder) {
            const QString g = gv.toString();
            bool any = false;
            for (const auto &pv : parts)
                any = any || pv.toObject()["group"].toString() == g;
            if (any)
                groups[g] = menu->addMenu(g);
        }
        for (const auto &pv : parts) {
            const QJsonObject p = pv.toObject();
            QMenu *m = groups.value(p["group"].toString());
            if (!m)
                continue;
            for (const auto &kv : p["kinds"].toArray()) {
                const QJsonObject k = kv.toObject();
                const QString kid = k["id"].toString();
                connect(m->addAction(tr("%1: %2…").arg(p["label"].toString(), k["label"].toString().toLower())), &QAction::triggered, this, [this, p, kid] { ask(p, kid); });
            }
            m->addSeparator();
        }
        if (parts.isEmpty())
            menu->addAction(tr("(available while the printer is running)"))->setEnabled(false);
        menu->addSeparator();
        if (showPanel)
            menu->addAction(showPanel);
        connect(menu->addAction(tr("Fault plan…")), &QAction::triggered, this, [this] { FaultPlanDialog(id, window()).exec(); changed(); });
        connect(menu->addAction(tr("Clear all faults")), &QAction::triggered, this, [this] { clearFault(QStringLiteral("all")); });
    }

    std::function<void()> onParts;             // the parts arrived: the menu can be filled

    void ask(const QJsonObject &part, const QString &kind)
    {
        FaultDialog d(id, part, kind, window());
        if (d.exec() == QDialog::Accepted)
            changed();
    }

    void clearFault(const QString &which)
    {
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "clear"}, {"which", which}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_fault_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                QMessageBox::warning(window(), tr("Faults"), r["error"].toString());
            changed();
        });
    }

    // a fault by its words, at once (the banner's "Cut the power…")
    void setNow(const QString &words)
    {
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "set"}, {"words", words}, {"at", "now"}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_fault_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                QMessageBox::warning(window(), tr("Faults"), r["error"].toString());
            changed();
        });
    }

    // for the self-test's pictures: "faultdialog PART KIND FILE.png" (the dialog, its picture, closed); "faultplan FILE.png"
    bool play(const QString &what, const QString &arg)
    {
        QDialog *d = nullptr;
        QString file;
        if (what == QLatin1String("faultdialog")) {
            const QString name = arg.section(' ', 0, 0), kind = arg.section(' ', 1, 1);
            file = arg.section(' ', 2);
            for (const auto &pv : parts)
                if (pv.toObject()["name"].toString() == name)
                    d = new FaultDialog(id, pv.toObject(), kind, window());
        } else if (what == QLatin1String("faultplan")) {
            file = arg;
            d = new FaultPlanDialog(id, window());
        } else {
            return false;
        }
        if (d) {
            d->setAttribute(Qt::WA_DeleteOnClose);
            d->show();
            QTimer::singleShot(1500, d, [d, file] {
                d->grab().save(file);
                d->close();
            });
        }
        return true;
    }

private:
    void changed()
    {
        if (onChanged)
            onChanged();
    }
    void loadParts()
    {
        asking = true;
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_fault_json(i.constData(), "{\"op\": \"list\"}")); }, [this](const QJsonObject &r) {
            asking = false;
            if (!r["ok"].toBool())
                return;
            parts = r["parts"].toArray();
            groupOrder = r["groups"].toArray();
            build();
            if (onParts)
                onParts();
        });
    }
    void build()
    {
        QString group;
        for (const auto &pv : parts) {
            const QJsonObject p = pv.toObject();
            if (p["group"].toString() != group) {
                group = p["group"].toString();
                auto *h = new QLabel(group);
                QFont f = h->font();
                f.setWeight(QFont::DemiBold);
                h->setFont(f);
                h->setContentsMargins(0, 8, 0, 0);
                rows->addWidget(h);
            }
            auto *row = new QWidget;
            auto *rl = new QGridLayout(row);
            rl->setContentsMargins(0, 2, 0, 2);
            auto *name = new QLabel(p["label"].toString());
            name->setToolTip(p["footnote"].toString());
            QStringList ks;
            for (const auto &kv : p["kinds"].toArray())
                ks << kv.toObject()["label"].toString().toLower();
            auto *what = new QLabel(ks.join(" · "));
            what->setWordWrap(true);
            what->setEnabled(false);
            auto *b = new QPushButton(tr("Set…"));
            rl->addWidget(name, 0, 0);
            rl->addWidget(what, 1, 0);
            rl->addWidget(b, 0, 1, 2, 1, Qt::AlignVCenter);
            rl->setColumnStretch(0, 1);
            rows->addWidget(row);
            Row r;
            r.part = p;
            r.what = what;
            r.button = b;
            r.kinds = ks.join(" · ");
            rowList << r;
            const int at = int(rowList.size() - 1);
            connect(b, &QPushButton::clicked, this, [this, at] {
                const Row &r = rowList[at];
                if (r.onId > 0)
                    clearFault(QString::number(r.onId));
                else
                    ask(r.part, QString());
            });
        }
        markRows();
    }
    // a part with a fault on: its row shows it, and its button clears it
    void markRows()
    {
        for (Row &r : rowList) {
            r.onId = 0;
            QString words;
            for (const char *k : {"on", "armed", "waiting"})
                for (const auto &x : state[k].toArray()) {
                    const QJsonObject f = x.toObject();
                    if (f["part"].toString() == r.part["name"].toString()) {
                        r.onId = f["id"].toInt();
                        const QString st = QString::fromLatin1(k) == QLatin1String("on") ? tr("active") : QString::fromLatin1(k) == QLatin1String("armed") ? tr("armed") : tr("waiting");
                        words = tr("%1: %2, since %3").arg(st, f["kind_label"].toString().toLower(), faults::clock(f["set_utc"].toString()));
                    }
                }
            r.what->setText(r.onId ? words : r.kinds);
            r.what->setEnabled(r.onId != 0);
            r.button->setText(r.onId ? tr("Clear") : tr("Set…"));
        }
    }

    struct Row {
        QJsonObject part;
        QLabel *what = nullptr;
        QPushButton *button = nullptr;
        QString kinds;
        int onId = 0;
    };
    QString id;
    QJsonArray parts, groupOrder;
    QJsonObject state;
    QVBoxLayout *lay = nullptr, *rows = nullptr;
    QHBoxLayout *topButtons = nullptr;
    QLabel *top = nullptr;
    QString shownTop;
    QList<Row> rowList;
    bool asking = false;
};
