// Compare input shapers (A/B): Job > Compare input shapers (A/B)… in a printer's window, and the
// launcher's Printer menu. Runs `scribbler shaper-ab` (host/core shaper_ab.rs) as timing.h runs
// `scribbler timing`: for each variant (no shaping, Klipper's calibration, the user's G-code) and
// repeat, a copy of a golden printer is made, calibrated and given the same moves with the
// vibration recorder on, then deleted. Three pages: what to compare; the runs as they go (Stop
// after this run, Stop now - through the tool's standard input, which every system has); the
// results (mean ± spread a figure, the shapers Klipper chose, what is and is not measured).
// One comparison at a time (the tool holds a lock): one dialog for the whole program, which can
// be closed while it runs - the window's status bar says so, and the menu brings it back.
// The tool's own command and the start command (--custom-cmd, --start-cmd) run any shell
// command: they stay on the command line.
#pragma once
#include "widgets.h"
#include "timing.h"
// (sure(): main.cpp, before this is included)

class ShaperAbDialog : public QDialog
{
public:
    // the one dialog: made the first time, shown again after
    static ShaperAbDialog *open(const QString &printer, std::function<void(const QString &)> showPrinter)
    {
        static QPointer<ShaperAbDialog> one;
        if (!one)
            one = new ShaperAbDialog;
        one->showPrinter = std::move(showPrinter);
        if (!one->busy())
            one->setPrinter(printer);
        one->show();
        one->raise();
        one->activateWindow();
        return one;
    }
    // while a comparison runs: what it is at, in a few words (the windows' status bars); else empty
    static QString &line()
    {
        static QString said;
        return said;
    }

    bool busy() const { return run && run->state() != QProcess::NotRunning; }

    // For pictures and tests (PrinterWindow::play "shaperab ..."): "variant none|klipper|custom on|off",
    // "repeats N", "fast on|off", "out DIR", "results REPORT.json", "start", "stop-after", "stop-now" (no question asked), "grab FILE.png"
    void play(const QString &what, const QString &arg)
    {
        if (what == "variant") {
            QCheckBox *b = arg.startsWith("none") ? none : arg.startsWith("klipper") ? klipper : custom;
            b->setChecked(arg.endsWith(" on"));
        } else if (what == "repeats") {
            repeats->setValue(arg.toInt());
        } else if (what == "out") {
            outDir->setText(arg);
        } else if (what == "fast") {
            fastHeat->setChecked(arg == "on");
        } else if (what == "start") {
            start();
        } else if ((what == "stop-after" || what == "stop-now") && busy()) {
            run->write((what + "\n").toUtf8());
            stopAsked = what == "stop-now" ? tr("Stopping now…") : tr("Stopping after this run…");
            says();
        } else if (what == "results" && !busy()) {
            // (a finished comparison's report.json shown as its results: no share of no shaping, which the tool works out)
            QFile f(arg);
            const QJsonObject r = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
            result = QJsonObject{{"done", true}, {"report", arg}, {"stopped", r["stopped"]}, {"summary", r["summary"]}, {"table", r["table"]}};
            variantsNow.clear();
            for (const QJsonValue &v : r["variants"].toArray())
                variantsNow << v.toString();
            showResults();
            pages->setCurrentIndex(2);
        } else if (what == "grab") {
            grab().save(arg);
        }
    }

protected:
    void closeEvent(QCloseEvent *e) override
    {
        // (running: only hidden; the menu brings it back)
        hide();
        e->ignore();
    }

private:
    explicit ShaperAbDialog() : QDialog(nullptr)
    {
        setWindowTitle(tr("Compare input shapers (A/B)"));
        resize(860, 680);
        auto *outer = new QVBoxLayout(this);
        pages = new QStackedWidget;
        outer->addWidget(pages, 1);
        buildSetup();
        buildRunning();
        buildResults();
        tick = new QTimer(this);
        connect(tick, &QTimer::timeout, this, [this] { says(); });
        tick->start(1000);
        // (the program quits while one runs: stopped, its copy deleted, not left running without anyone reading it)
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            if (busy()) {
                run->write("stop-now\n");
                run->waitForFinished(120000);
            }
        });
    }
    ~ShaperAbDialog() override
    {
        if (busy()) {
            run->write("stop-now\n");
            run->waitForFinished(60000);
        }
    }

    // ---------------------------------------------------------------- what to compare

    void buildSetup()
    {
        auto *page = new QWidget;
        auto *v = new QVBoxLayout(page);
        auto *intro = new QLabel(tr("For each variant and repeat, a copy of a golden printer is made, calibrated (or not), and given the same moves with the vibration recorder on; "
                                    "then it is deleted. Compared: how much the head rings after each move (the residual vibration), and what the calibration costs in time. "
                                    "Your printers are not touched; only the copies made here are used."));
        intro->setWordWrap(true);
        v->addWidget(intro);
        leftoverBar = new QFrame;
        leftoverBar->setFrameShape(QFrame::StyledPanel);
        auto *lb = new QHBoxLayout(leftoverBar);
        leftoverText = new QLabel;
        leftoverText->setWordWrap(true);
        lb->addWidget(leftoverText, 1);
        auto *del = new QPushButton(tr("Delete them"));
        connect(del, &QPushButton::clicked, this, [this] { deleteLeftovers(); });
        lb->addWidget(del);
        leftoverBar->hide();
        v->addWidget(leftoverBar);

        auto *form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        golden = new QComboBox;
        golden->setToolTip(tr("A snapshot of a ready printer (first start done, Klipper ready): every copy starts from it"));
        form->addRow(tr("Golden printer"), golden);
        noGolden = new QLabel(tr("No snapshot yet. Take one of a ready printer (first start done, Klipper ready) while it is off: "
                                 "the launcher's Printer › Take a snapshot…, or scribbler snapshot take ID NAME on the command line."));
        noGolden->setWordWrap(true);
        noGolden->hide();
        form->addRow(QString(), noGolden);

        auto *variants = new QVBoxLayout;
        none = new QCheckBox(tr("No shaping (input shaping off)"));
        none->setChecked(true);
        klipper = new QCheckBox(tr("Klipper's calibration (SHAPER_CALIBRATE, then the shapers it recommends)"));
        klipper->setChecked(true);
        auto *customRow = new QHBoxLayout;
        custom = new QCheckBox(tr("Your own G-code:"));
        customFile = new QLineEdit;
        customFile->setPlaceholderText(tr("a file of commands, one per line (SET_INPUT_SHAPER …)"));
        auto *customPick = new QPushButton(tr("Choose…"));
        connect(customPick, &QPushButton::clicked, this, [this] { pickInto(customFile, tr("Your own calibration G-code"), tr("G-code (*.gcode *.g *.txt);;All files (*)")); custom->setChecked(true); });
        customRow->addWidget(custom);
        customRow->addWidget(customFile, 1);
        customRow->addWidget(customPick);
        variants->addWidget(none);
        variants->addWidget(klipper);
        variants->addLayout(customRow);
        form->addRow(tr("Variants"), variants);

        repeats = new QSpinBox;
        repeats->setRange(1, 20);
        repeats->setValue(3);
        repeats->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        repeats->setToolTip(tr("How many copies of each variant to run: results are given as mean ± spread across them"));
        form->addRow(tr("Repeats"), repeats);

        auto *moves = new QVBoxLayout;
        auto *builtRow = new QHBoxLayout;
        builtIn = new QRadioButton(tr("The built-in pattern"));
        builtIn->setChecked(true);
        builtRow->addWidget(builtIn);
        auto *patternMore = new QPushButton(tr("More"));
        patternMore->setFlat(true);
        builtRow->addWidget(patternMore);
        builtRow->addStretch(1);
        moves->addLayout(builtRow);
        pattern = new QWidget;
        auto *pl = new QHBoxLayout(pattern);
        pl->setContentsMargins(20, 0, 0, 0);
        auto spin = [&](const QString &label, double lo, double hi, double val, const QString &suffix) {
            auto *s = new QDoubleSpinBox;
            s->setRange(lo, hi);
            s->setDecimals(0);
            s->setValue(val);
            s->setSuffix(suffix);
            pl->addWidget(new QLabel(label));
            pl->addWidget(s);
            return s;
        };
        centreX = spin(tr("Centre X"), 0, 1000, 110, tr(" mm"));
        centreY = spin(tr("Y"), 0, 1000, 110, tr(" mm"));
        spanMm = spin(tr("Span"), 5, 500, 60, tr(" mm"));
        speed = spin(tr("Speed"), 10, 1000, 250, tr(" mm/s"));
        accel = spin(tr("Acceleration"), 100, 50000, 10000, tr(" mm/s²"));
        pl->addStretch(1);
        pattern->hide();
        moves->addWidget(pattern);
        connect(patternMore, &QPushButton::clicked, this, [this, patternMore] {
            pattern->setVisible(!pattern->isVisible());
            patternMore->setText(pattern->isVisible() ? tr("Less") : tr("More"));
        });
        auto *gcodeRow = new QHBoxLayout;
        gcodeMoves = new QRadioButton(tr("A G-code file, printed:"));
        gcodeFile = new QLineEdit;
        auto *gcodePick = new QPushButton(tr("Choose…"));
        connect(gcodePick, &QPushButton::clicked, this, [this] { pickInto(gcodeFile, tr("G-code file with the moves"), tr("G-code (*.gcode *.g);;All files (*)")); gcodeMoves->setChecked(true); });
        gcodeRow->addWidget(gcodeMoves);
        gcodeRow->addWidget(gcodeFile, 1);
        gcodeRow->addWidget(gcodePick);
        moves->addLayout(gcodeRow);
        form->addRow(tr("The moves"), moves);

        auto *copies = new QVBoxLayout;
        auto *resRow = new QHBoxLayout;
        resonance = new QComboBox;
        resonance->addItem(tr("The golden printer's"), "golden");
        resonance->addItem(tr("A profile file…"), "file");
        resonance->setToolTip(tr("How the carriage resonates for the accelerometers in the copies (the Resonance profile on the Tweaks tab)"));
        resFile = new QLineEdit;
        resFile->setPlaceholderText(tr("a resonance profile, JSON"));
        resFile->hide();
        auto *resPick = new QPushButton(tr("Choose…"));
        resPick->hide();
        connect(resonance, &QComboBox::currentIndexChanged, this, [this, resPick] {
            const bool file = resonance->currentData().toString() == "file";
            resFile->setVisible(file);
            resPick->setVisible(file);
        });
        connect(resPick, &QPushButton::clicked, this, [this] { pickInto(resFile, tr("A resonance profile"), tr("Resonance profiles (*.json);;All files (*)")); });
        resRow->addWidget(new QLabel(tr("Resonance profile")));
        resRow->addWidget(resonance);
        resRow->addWidget(resFile, 3);
        resRow->addWidget(resPick);
        resRow->addStretch(1);
        copies->addLayout(resRow);
        fastHeat = new QCheckBox(tr("Fast heating (less faithful)"));
        fastHeat->setToolTip(tr("The copies heat up 20 times faster from cold. Less like the real printer; the calibration and the moves don't heat, so this only shortens a start that heats."));
        copies->addWidget(fastHeat);
        keep = new QCheckBox(tr("Keep the copies"));
        keep->setToolTip(tr("Keep them in the list afterwards for inspection, marked as belonging to the comparison (you can delete them from here later)"));
        copies->addWidget(keep);
        form->addRow(tr("The copies"), copies);

        auto *outRow = new QHBoxLayout;
        outDir = new QLineEdit;
        outDir->setPlaceholderText(tr("Documents/scribbler/shaper-ab-TIME"));
        auto *outPick = new QPushButton(tr("Change…"));
        connect(outPick, &QPushButton::clicked, this, [this] {
            const QString d = QFileDialog::getExistingDirectory(this, tr("Results folder"), outDir->text().isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) : outDir->text());
            if (!d.isEmpty())
                outDir->setText(QDir::toNativeSeparators(d));
        });
        outRow->addWidget(outDir, 1);
        outRow->addWidget(outPick);
        form->addRow(tr("Save results in"), outRow);
        v->addLayout(form);

        setupNote = new QLabel;
        setupNote->setWordWrap(true);
        v->addWidget(setupNote);
        v->addStretch(1);
        auto *buttons = new QHBoxLayout;
        buttons->addStretch(1);
        startButton = new QPushButton(tr("Start the comparison"));
        startButton->setDefault(true);
        connect(startButton, &QPushButton::clicked, this, [this] { start(); });
        buttons->addWidget(startButton);
        auto *close = new QPushButton(tr("Close"));
        connect(close, &QPushButton::clicked, this, [this] { hide(); });
        buttons->addWidget(close);
        v->addLayout(buttons);
        for (QAbstractButton *b : std::initializer_list<QAbstractButton *>{none, klipper, custom, builtIn, gcodeMoves})
            connect(b, &QAbstractButton::toggled, this, [this] { estimate(); });
        connect(repeats, &QSpinBox::valueChanged, this, [this] { estimate(); });
        pages->addWidget(page);
    }

    void pickInto(QLineEdit *into, const QString &title, const QString &filter)
    {
        QSettings st;
        const QString f = QFileDialog::getOpenFileName(this, title, into->text().isEmpty() ? st.value("shaperab/dir").toString() : QFileInfo(into->text()).absolutePath(), filter);
        if (f.isEmpty())
            return;
        st.setValue("shaperab/dir", QFileInfo(f).absolutePath());
        into->setText(QDir::toNativeSeparators(f));
    }

    // (the setup's choices for this printer; the page shown stays: a comparison's results are
    // kept until Run again…)
    void setPrinter(const QString &printer)
    {
        id = printer;
        // the golden printers; the one this printer was made from first
        QString from;
        const QString dir = take(nvm_status_json(id.toUtf8().constData()))["dir"].toString();
        QFile mf(dir + "/machine.json");
        if (!dir.isEmpty() && mf.open(QIODevice::ReadOnly))
            from = QJsonDocument::fromJson(mf.readAll()).object()["from_snapshot"].toObject()["name"].toString();
        const QJsonArray snaps = take(nvm_snapshots_json())["snapshots"].toArray();
        golden->clear();
        for (const auto &v : snaps) {
            const QJsonObject s = v.toObject();
            const QString note = s["note"].toString();
            golden->addItem(tr("%1 — %2%3").arg(s["name"].toString(), s["model_name"].toString(s["model"].toString()), note.isEmpty() ? QString() : " · " + note), s["name"].toString());
        }
        golden->setCurrentIndex(qMax(0, golden->findData(from)));
        golden->setVisible(!snaps.isEmpty());
        noGolden->setVisible(snaps.isEmpty());
        // this printer's own resonance profile: offered for the copies too
        const int own = resonance->findData("own");
        if (own >= 0)
            resonance->removeItem(own);
        ownProfile = QJsonValue();
        for (const auto &v : take(nvm_tweaks_json(id.toUtf8().constData()))["tweaks"].toArray())
            if (v.toObject()["id"].toString() == "resonance" && (v.toObject()["saved"].isObject() || v.toObject()["saved"].isArray()))
                ownProfile = v.toObject()["saved"];
        if (!ownProfile.isNull())
            resonance->insertItem(1, tr("This printer's own (%1)").arg(id), "own");
        refreshLeftovers();
        estimate();
    }

    void refreshLeftovers()
    {
        const QJsonObject r = take(nvm_shaper_ab_json("leftovers"));
        const QJsonArray l = r["leftovers"].toArray();
        othersRunning = r["running"].toBool() && !busy();
        QStringList names;
        for (const auto &v : l)
            names << v.toObject()["id"].toString();
        if (l.size() == 1)
            leftoverText->setText(tr("1 copy left by a comparison that was stopped or kept: %1").arg(names.join(QString())));
        else
            leftoverText->setText(tr("%1 copies left by a comparison that was stopped or kept: %2").arg(l.size()).arg(names.join(QStringLiteral(", "))));
        leftoverBar->setVisible(!l.isEmpty() && !othersRunning && !busy());
    }

    void deleteLeftovers()
    {
        if (!sure(this, windowTitle(), tr("Delete the copies left by a comparison?"), tr("Only the printers it created (marked as such) are deleted, along with their recordings."), tr("Delete them")))
            return;
        leftoverText->setText(tr("Deleting…"));
        async(this, [] { return take(nvm_shaper_ab_json("delete-leftovers")); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                QMessageBox::warning(this, windowTitle(), r["error"].toString());
            refreshLeftovers();
        });
    }

    QStringList chosenVariants() const
    {
        QStringList v;
        if (none->isChecked())
            v << "none";
        if (klipper->isChecked())
            v << "klipper";
        if (custom->isChecked())
            v << "custom";
        return v;
    }

    // how long, from the last comparison's runs (each variant's own); other printers running
    void estimate()
    {
        QSettings st;
        double total = 0;
        bool known = true;
        for (const QString &v : chosenVariants()) {
            const double s = st.value("shaperab/run-s-" + v).toDouble();
            known = known && s > 0;
            total += s * repeats->value();
        }
        QStringList notes;
        if (chosenVariants().isEmpty())
            notes << tr("<b>Choose at least one variant.</b>");
        else if (known)
            notes << tr("About %1 (based on the last comparison's runs on this computer).").arg(minutes(total));
        else
            notes << tr("No estimate yet: the first comparison provides one. A Klipper calibration alone can take half an hour on an emulated board.");
        int others = 0;
        for (const auto &m : take(nvm_machines_json())["machines"].toArray())
            others += m.toObject()["running"].toBool();
        if (others > 0)
            notes << tr("%1 printer(s) running now: timings are most comparable on an idle computer.").arg(others);
        if (othersRunning)
            notes << tr("<b>Another comparison is running</b> (only one at a time).");
        setupNote->setText(notes.join(QStringLiteral("<br>")));
        startButton->setEnabled(!chosenVariants().isEmpty() && golden->count() > 0 && !othersRunning && !busy());
    }

    static QString minutes(double s)
    {
        return s < 90 ? tr("%1 s").arg(int(s)) : s < 5400 ? tr("%1 min").arg(int(s / 60 + 0.5)) : tr("%1 h %2 min").arg(int(s / 3600)).arg(int(s / 60) % 60);
    }

    // ---------------------------------------------------------------- running

    void buildRunning()
    {
        auto *page = new QWidget;
        auto *v = new QVBoxLayout(page);
        runHead = new QLabel;
        runHead->setWordWrap(true);
        runHead->setTextFormat(Qt::RichText);
        v->addWidget(runHead);
        runList = new QListWidget;
        runList->setSelectionMode(QAbstractItemView::NoSelection);
        v->addWidget(runList, 1);
        auto *stepsRow = new QHBoxLayout;
        auto *showSteps = new QPushButton(tr("Show the steps"));
        showSteps->setCheckable(true);
        stepsRow->addWidget(showSteps);
        stepsRow->addStretch(1);
        v->addLayout(stepsRow);
        steps = new QPlainTextEdit;
        steps->setReadOnly(true);
        steps->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        steps->hide();
        v->addWidget(steps, 1);
        connect(showSteps, &QPushButton::toggled, steps, &QWidget::setVisible);
        auto *buttons = new QHBoxLayout;
        copyWindow = new QPushButton(tr("Show the copy's window"));
        connect(copyWindow, &QPushButton::clicked, this, [this] {
            if (showPrinter && !current.isEmpty())
                showPrinter(current);
        });
        buttons->addWidget(copyWindow);
        buttons->addStretch(1);
        stopAfter = new QPushButton(tr("Stop after this run"));
        connect(stopAfter, &QPushButton::clicked, this, [this] {
            if (busy()) {
                run->write("stop-after\n");
                stopAsked = tr("Stopping after this run…");
                says();
            }
        });
        buttons->addWidget(stopAfter);
        stopNow = new QPushButton(tr("Stop now"));
        connect(stopNow, &QPushButton::clicked, this, [this] {
            if (busy() && sure(this, windowTitle(), tr("Stop now?"), tr("The current copy is stopped and deleted; finished runs are kept in the report."), tr("Stop now"))) {
                run->write("stop-now\n");
                stopAsked = tr("Stopping now…");
                says();
            }
        });
        buttons->addWidget(stopNow);
        auto *hideButton = new QPushButton(tr("Close"));
        hideButton->setToolTip(tr("The comparison keeps running; Job › Compare input shapers reopens this window"));
        connect(hideButton, &QPushButton::clicked, this, [this] { hide(); });
        buttons->addWidget(hideButton);
        v->addLayout(buttons);
        pages->addWidget(page);
    }

    void start()
    {
        const QString tool = timingTool();
        if (tool.isEmpty()) {
            setupNote->setText(tr("<b>The command-line tool was not found next to this program.</b>"));
            return;
        }
        QString out = outDir->text().trimmed();
        if (out.isEmpty())
            out = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/scribbler/shaper-ab-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
        outNow = QDir::fromNativeSeparators(out);
        variantsNow = chosenVariants();
        QStringList args{"shaper-ab", golden->currentData().toString(), "--variants", variantsNow.join(','), "--repeats", QString::number(repeats->value()),
                         "--out", outNow, "--progress", "json"};
        if (custom->isChecked()) {
            if (customFile->text().trimmed().isEmpty()) {
                setupNote->setText(tr("<b>Choose a G-code file for your own variant.</b>"));
                return;
            }
            args << "--custom-gcode" << customFile->text().trimmed();
        }
        if (gcodeMoves->isChecked()) {
            if (gcodeFile->text().trimmed().isEmpty()) {
                setupNote->setText(tr("<b>Choose a G-code file with the moves, or the built-in pattern.</b>"));
                return;
            }
            args << "--gcode" << gcodeFile->text().trimmed();
        } else {
            args << "--center" << QString::number(centreX->value()) << QString::number(centreY->value()) << "--span" << QString::number(spanMm->value())
                 << "--speed" << QString::number(speed->value()) << "--accel" << QString::number(accel->value());
        }
        const QString res = resonance->currentData().toString();
        if (res == "file") {
            if (resFile->text().trimmed().isEmpty()) {
                setupNote->setText(tr("<b>Choose a resonance profile file.</b>"));
                return;
            }
            args << "--set" << "resonance=" + resFile->text().trimmed();
        } else if (res == "own") {
            // (this printer's profile, as a file of the results: the copies read it)
            QDir().mkpath(outNow);
            QFile f(outNow + "/resonance-profile.json");
            if (f.open(QIODevice::WriteOnly)) {
                f.write((ownProfile.isArray() ? QJsonDocument(ownProfile.toArray()) : QJsonDocument(ownProfile.toObject())).toJson());
                f.close();
                args << "--set" << "resonance=" + f.fileName();
            }
        }
        if (fastHeat->isChecked())
            args << "--set" << "fast_heat=on";
        if (keep->isChecked())
            args << "--keep";
        // the runs, waiting
        runList->clear();
        runRows.clear();
        int n = 0;
        for (int r = 1; r <= repeats->value(); r++)
            for (const QString &v : std::as_const(variantsNow)) {
                runRows << QJsonObject{{"variant", v}, {"repeat", r}, {"state", "waiting"}};
                runList->addItem(QString());
                n++;
            }
        steps->clear();
        steps->appendPlainText(withoutHome(QStringLiteral("scribbler ") + args.join(' ')));
        stopAsked.clear();
        current.clear();
        lastStep = QJsonObject();
        result = QJsonObject();
        stderrText.clear();
        clock.start();
        run = new QProcess(this);
        connect(run, &QProcess::readyReadStandardOutput, this, [this] {
            while (run->canReadLine())
                took(QString::fromUtf8(run->readLine()).trimmed());
        });
        connect(run, &QProcess::readyReadStandardError, this, [this] {
            const QString e = QString::fromUtf8(run->readAllStandardError());
            stderrText += e;
            steps->appendPlainText(withoutHome(e.trimmed()));
        });
        connect(run, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) { finished(code); });
        connect(run, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart)
                finished(-1);
        });
        run->start(tool, args);
        pages->setCurrentIndex(1);
        says();
    }

    // one line of the tool's: a step, or the end ({"done": true, ...})
    void took(const QString &text)
    {
        if (text.isEmpty())
            return;
        const QJsonObject o = QJsonDocument::fromJson(text.toUtf8()).object();
        if (o.isEmpty()) {
            steps->appendPlainText(withoutHome(text));
            return;
        }
        if (o["done"].toBool()) {
            result = o;
            return;
        }
        lastStep = o;
        current = o["printer"].toString();
        const int at = o["run"].toInt() - 1;
        for (int i = 0; i < runRows.size(); i++) {
            QJsonObject r = runRows[i];
            if (i < at && r["state"].toString() == "running") {
                r["state"] = "done";
                r["took"] = o["elapsed_s"].toDouble() - r["began"].toDouble();
            }
            if (i == at && o["step"].toString() == "done") {
                r["state"] = "done";
                r["took"] = o["elapsed_s"].toDouble() - r["began"].toDouble();
            } else if (i == at) {
                if (r["state"].toString() == "waiting")
                    r["began"] = o["elapsed_s"].toDouble();
                r["state"] = o["step"].toString() == "failed" ? "failed" : "running";
                r["step"] = o["step"].toString();
                r["detail"] = o["detail"].toString();
            }
            runRows[i] = r;
        }
        steps->appendPlainText(QStringLiteral("%1  run %2/%3 %4 %5: %6%7").arg(o["elapsed_s"].toDouble(), 7, 'f', 1).arg(o["run"].toInt()).arg(o["of"].toInt())
                                   .arg(o["variant"].toString()).arg(o["repeat"].toInt()).arg(o["step"].toString(), o["detail"].toString().isEmpty() ? QString() : " (" + o["detail"].toString() + ")"));
        says();
    }

    // the running page's words, and the status bars' line
    void says()
    {
        if (!busy()) {
            line().clear();
            return;
        }
        const double el = clock.elapsed() / 1000.0;
        for (int i = 0; i < runRows.size() && i < runList->count(); i++) {
            const QJsonObject r = runRows[i];
            const QString state = r["state"].toString();
            QString t = tr("%1. %2, repeat %3: ").arg(i + 1).arg(variantName(r["variant"].toString())).arg(r["repeat"].toInt());
            if (state == "waiting")
                t += tr("waiting");
            else if (state == "done")
                t += tr("done (%1)").arg(minutes(r["took"].toDouble()));
            else if (state == "failed")
                t += tr("failed: %1").arg(r["detail"].toString());
            else
                t += tr("%1%2 (%3 so far)").arg(r["step"].toString(), r["detail"].toString().isEmpty() ? QString() : ": " + r["detail"].toString(), minutes(el - r["began"].toDouble()));
            runList->item(i)->setText(t);
            runList->item(i)->setForeground(state == "waiting" ? palette().color(QPalette::Disabled, QPalette::Text) : palette().color(QPalette::Text));
        }
        QSettings st;
        double guess = 0;
        for (const QString &v : std::as_const(variantsNow))
            guess += st.value("shaperab/run-s-" + v).toDouble() * repeats->value();
        const int at = lastStep["run"].toInt();
        QString head = lastStep.isEmpty() ? tr("Starting…") : tr("<b>Run %1 of %2</b> · %3, repeat %4 · %5%6").arg(at).arg(lastStep["of"].toInt())
                                                                  .arg(variantName(lastStep["variant"].toString())).arg(lastStep["repeat"].toInt())
                                                                  .arg(lastStep["step"].toString().toHtmlEscaped(), lastStep["detail"].toString().isEmpty() ? QString() : ": " + lastStep["detail"].toString().toHtmlEscaped());
        head += "<br>" + tr("%1 so far%2").arg(minutes(el), guess > 0 ? tr(" of about %1").arg(minutes(guess)) : QString());
        if (!stopAsked.isEmpty())
            head += "<br><b>" + stopAsked + "</b>";
        runHead->setText(head);
        copyWindow->setEnabled(!current.isEmpty() && showPrinter);
        copyWindow->setToolTip(current.isEmpty() ? QString() : tr("Open the window of %1 (it is deleted when its run ends, unless the copies are kept)").arg(current));
        line() = lastStep.isEmpty() ? tr("Comparing input shapers") : tr("Comparing input shapers: run %1 of %2").arg(at).arg(lastStep["of"].toInt());
    }

    static QString variantName(const QString &v)
    {
        return v == "none" ? tr("no shaping") : v == "klipper" ? tr("Klipper's calibration") : v == "custom" ? tr("your own") : v;
    }

    void finished(int code)
    {
        line().clear();
        // each variant's time a run, for the next estimate
        QSettings st;
        QMap<QString, QPair<double, int>> took;
        for (const QJsonObject &r : std::as_const(runRows))
            if (r["state"].toString() == "done") {
                took[r["variant"].toString()].first += r["took"].toDouble();
                took[r["variant"].toString()].second++;
            }
        for (auto it = took.cbegin(); it != took.cend(); ++it)
            if (it.value().second > 0)
                st.setValue("shaperab/run-s-" + it.key(), it.value().first / it.value().second);
        if (result.isEmpty()) {
            resultHead->setText(tr("<b>The comparison ended without results</b> (%1).<br>%2").arg(code < 0 ? tr("the command-line tool failed to start") : tr("exit status %1").arg(code),
                                                                                                       withoutHome(stderrText.trimmed()).toHtmlEscaped().replace('\n', "<br>")));
            table->clear();
            table->setRowCount(0);
            shapers->clear();
        } else {
            showResults();
        }
        pages->setCurrentIndex(2);
        show();
        refreshLeftovers();
    }

    // ---------------------------------------------------------------- results

    void buildResults()
    {
        auto *page = new QWidget;
        auto *v = new QVBoxLayout(page);
        resultHead = new QLabel;
        resultHead->setWordWrap(true);
        resultHead->setTextFormat(Qt::RichText);
        resultHead->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(resultHead);
        table = new QTableWidget;
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        v->addWidget(table, 1);
        shapers = new QLabel;
        shapers->setWordWrap(true);
        shapers->setTextFormat(Qt::RichText);
        shapers->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(shapers);
        auto *measured = new QLabel(tr("<b>Measured</b>: the head's deviation from its stepped position in the emulator's model of the carriage (its resonance profile), every millisecond of printer time, "
                                       "after each move of the same pattern; residual energy is what remains in the 200 ms after a move. Also the calibration's duration, by the printer's clock and by this computer's. "
                                       "<b>Not measured</b>: print quality, or a real printer's frame - the copies vibrate only as their profile defines. "
                                       "* Klipper's CPU time is the emulated board's (from the copy's /proc, through adb: \"–\" without developer access): compare it between the variants, not with a real printer."));
        measured->setWordWrap(true);
        measured->setEnabled(false);
        v->addWidget(measured);
        auto *buttons = new QHBoxLayout;
        auto *copy = new QPushButton(tr("Copy the table"));
        connect(copy, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(withoutHome(result["table"].toString())); });
        buttons->addWidget(copy);
        auto *files = new QPushButton(tr("Show the files"));
        connect(files, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(outNow)); });
        buttons->addWidget(files);
        buttons->addStretch(1);
        auto *again = new QPushButton(tr("Run again…"));
        connect(again, &QPushButton::clicked, this, [this] {
            outDir->clear();
            pages->setCurrentIndex(0);
            refreshLeftovers();
            estimate();
        });
        buttons->addWidget(again);
        auto *close = new QPushButton(tr("Close"));
        connect(close, &QPushButton::clicked, this, [this] { hide(); });
        buttons->addWidget(close);
        v->addLayout(buttons);
        pages->addWidget(page);
    }

    void showResults()
    {
        const QJsonObject sum = result["summary"].toObject(), pct = result["residual_pct_of_none"].toObject();
        QStringList said;
        for (const QString &v : std::as_const(variantsNow))
            if (pct.contains(v))
                said << (v == "klipper" ? tr("Klipper's calibration left %1 % of the residual vibration without shaping.") : tr("Your own left %1 % of the residual vibration without shaping."))
                            .arg(QLocale().toString(pct[v].toDouble(), 'f', 1));
        if (said.isEmpty() && variantsNow.size() == 1)
            said << tr("Results for one variant: compare them with another comparison, or run again with more variants.");
        else if (said.isEmpty() && !variantsNow.contains("none"))
            said << tr("Results for each variant (no-shaping was not included, so there is no percentage of it).");
        else if (said.isEmpty())
            said << tr("Results for each variant.");
        int failed = 0;
        for (const QString &v : std::as_const(variantsNow))
            failed += sum[v].toObject()["failed"].toInt();
        QString head = "<b>" + said.join(' ') + "</b>";
        if (!result["stopped"].isNull())
            head += "<br>" + tr("Stopped (%1): results of the runs finished so far.").arg(result["stopped"].toString());
        if (failed && result["stopped"].isNull())     // (a run stopped counts as failed in the report)
            head += "<br>" + tr("%1 run(s) failed: see Show the steps on the previous page, or the report, for why.").arg(failed);
        head += "<br>" + tr("Report: %1").arg(withoutHome(QDir::toNativeSeparators(result["report"].toString())).toHtmlEscaped());
        resultHead->setText(head);
        // the figures, in the tool's order
        static const char *figures[][2] = {
            {"calibration printer s", QT_TRANSLATE_NOOP("ShaperAb", "Calibration, printer's time (s)")},
            {"calibration host s", QT_TRANSLATE_NOOP("ShaperAb", "Calibration, this computer's time (s)")},
            {"calibration time factor", QT_TRANSLATE_NOOP("ShaperAb", "Calibration: times slower than real")},
            {"calibration slow % (max)", QT_TRANSLATE_NOOP("ShaperAb", "Calibration: slowest (%)")},
            {"Klipper CPU s (emulated *)", QT_TRANSLATE_NOOP("ShaperAb", "Klipper's CPU time (s, emulated *)")},
            {"moves: residual energy um^2 s", QT_TRANSLATE_NOOP("ShaperAb", "Moves: residual energy (µm²·s)")},
            {"moves: total energy um^2 s", QT_TRANSLATE_NOOP("ShaperAb", "Moves: total energy (µm²·s)")},
            {"moves: settling RMS um (mean)", QT_TRANSLATE_NOOP("ShaperAb", "Moves: settling RMS (µm, mean)")},
            {"moves: peak X um", QT_TRANSLATE_NOOP("ShaperAb", "Moves: peak X (µm)")},
            {"moves: peak Y um", QT_TRANSLATE_NOOP("ShaperAb", "Moves: peak Y (µm)")},
            {"moves: dominant Hz", QT_TRANSLATE_NOOP("ShaperAb", "Moves: dominant ring (Hz)")},
            {"moves: printer s", QT_TRANSLATE_NOOP("ShaperAb", "Moves: printer's time (s)")},
        };
        table->clear();
        table->setColumnCount(int(variantsNow.size()));
        QStringList heads;
        for (const QString &v : std::as_const(variantsNow))
            heads << tr("%1 (%2 run(s))").arg(variantName(v)).arg(sum[v].toObject()["runs"].toInt());
        table->setHorizontalHeaderLabels(heads);
        table->setRowCount(int(std::size(figures)));
        QStringList rowNames;
        for (int r = 0; r < int(std::size(figures)); r++) {
            rowNames << QCoreApplication::translate("ShaperAb", figures[r][1]);
            for (int c = 0; c < variantsNow.size(); c++) {
                const QJsonObject s = sum[variantsNow[c]].toObject()["figures"].toObject()[QLatin1String(figures[r][0])].toObject();
                const QString cell = s.isEmpty() ? QStringLiteral("–")
                                     : s["n"].toInt() > 1 ? QStringLiteral("%1 ± %2").arg(QLocale().toString(s["mean"].toDouble(), 'g', 4), QLocale().toString(s["sd"].toDouble(), 'g', 2))
                                                          : QLocale().toString(s["mean"].toDouble(), 'g', 4);
                auto *item = new QTableWidgetItem(cell);
                item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
                if (!s.isEmpty())
                    item->setToolTip(tr("%1 to %2, over %3 run(s)").arg(QLocale().toString(s["min"].toDouble(), 'g', 4), QLocale().toString(s["max"].toDouble(), 'g', 4)).arg(s["n"].toInt()));
                table->setItem(r, c, item);
            }
        }
        table->setVerticalHeaderLabels(rowNames);
        table->resizeColumnsToContents();
        // the shapers Klipper chose, run by run
        QStringList chose;
        int n = 0;
        for (const auto &v : sum["klipper"].toObject()["shapers"].toArray()) {
            const QJsonObject s = v.toObject();
            QStringList axes;
            for (const QString &a : s.keys())
                axes << QStringLiteral("%1 %2 %3 Hz").arg(a.toUpper(), s[a].toObject()["type"].toString()).arg(s[a].toObject()["freq"].toDouble());
            chose << tr("run %1: %2").arg(++n).arg(axes.join(QStringLiteral(", ")));
        }
        shapers->setText(chose.isEmpty() ? QString() : tr("<b>The shapers Klipper chose</b>: %1").arg(chose.join(QStringLiteral("; ")).toHtmlEscaped()));
    }

    QString id, current, outNow, stopAsked, stderrText;
    QStringList variantsNow;
    QJsonValue ownProfile;
    QList<QJsonObject> runRows;
    QJsonObject lastStep, result;
    QElapsedTimer clock;
    bool othersRunning = false;
    std::function<void(const QString &)> showPrinter;
    QProcess *run = nullptr;
    QTimer *tick;
    QStackedWidget *pages;
    // setup
    QFrame *leftoverBar;
    QLabel *leftoverText, *noGolden, *setupNote;
    QComboBox *golden, *resonance;
    QCheckBox *none, *klipper, *custom, *fastHeat, *keep;
    QLineEdit *customFile, *gcodeFile, *resFile, *outDir;
    QSpinBox *repeats;
    QRadioButton *builtIn, *gcodeMoves;
    QWidget *pattern;
    QDoubleSpinBox *centreX, *centreY, *spanMm, *speed, *accel;
    QPushButton *startButton;
    // running
    QLabel *runHead;
    QListWidget *runList;
    QPlainTextEdit *steps;
    QPushButton *copyWindow, *stopAfter, *stopNow;
    // results
    QLabel *resultHead, *shapers;
    QTableWidget *table;
};
