// The printer window's Vibration pane (View > Views, Job > Record vibrations): the vibration
// recorder of the chip that steps X (host/core vib.rs, `scribbler vib`). Record / Stop and where
// the file goes; while it records, live graphs over the last 1 to 60 s of the printer's time -
// the head's deviation from its stepped place (um), the model's acceleration at the head
// (mm/s^2), and each accelerometer's readings as the firmware took them (mm/s^2, the chip's
// noise and offsets) - with the moves as light bands; after Stop, the summary (vib.rs summary():
// the run's figures, the moves). A recording started on the command line shows here and Stop
// works on it. Closing the pane does not stop a recording (the window's status bar says it).
// The files are read as they grow (nvm_vib_rows_json: whole lines from an offset), every 100 ms
// while the pane is shown; the status every 1.5 s.
#pragma once
#include "widgets.h"

namespace vib {

// X and Y: told apart in colour-blind sight too, on the plots' ground (not the temperatures' colours);
// the ground dark, or light in a light set
inline bool light() { return QApplication::palette().color(QPalette::Window).lightness() >= 128; }
inline QColor xColor() { return QColor(0xd0, 0x80, 0x2c); }
inline QColor yColor() { return QColor(0x3a, 0x9b, 0xe0); }
inline QColor ground() { return light() ? QColor(0xfb, 0xfb, 0xfc) : QColor(0x12, 0x14, 0x18); }

// a series over the printer's time (seconds), two values a moment
struct Series {
    QVector<double> t, a, b;
    void add(double at, double x, double y)
    {
        t.append(at);
        a.append(x);
        b.append(y);
    }
    // only what is after `from`
    void keepFrom(double from)
    {
        const auto cut = std::lower_bound(t.cbegin(), t.cend(), from) - t.cbegin();
        if (cut > 0) {
            t.remove(0, cut);
            a.remove(0, cut);
            b.remove(0, cut);
        }
    }
    void clear() { t.clear(), a.clear(), b.clear(); }
};

// One graph: lines over [t0, t1] of the printer's time, each pixel's column drawn from the least
// to the greatest value in it; the moves as light bands; the values where the pointer is.
class Plot : public QWidget
{
public:
    struct Line {
        const Series *s;
        bool second;        // (b, else a)
        QColor colour;
        Qt::PenStyle style;
        QString name;
    };
    QList<Line> lines;
    const QVector<QPair<double, double>> *bands = nullptr;
    double t0 = 0, t1 = 1;
    QString unit, empty;

    explicit Plot(QWidget *parent = nullptr) : QWidget(parent)
    {
        setMouseTracking(true);
        setMinimumHeight(70);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

protected:
    void leaveEvent(QEvent *) override
    {
        hover = -1;
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        hover = e->position().x();
        update();
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(rect(), ground());
        const QRectF area(52, 6, width() - 60, height() - 22);
        const bool lit = light();
        const QColor soft = lit ? QColor(0x5b, 0x64, 0x72) : QColor(0x8a, 0x93, 0xa3), faint = lit ? QColor(0xe2, 0xe5, 0xea) : QColor(0x2a, 0x2f, 0x38);
        QFont f = font();
        f.setPixelSize(10);
        p.setFont(f);
        if (bands)
            for (const auto &b : *bands) {
                if (b.second < t0 || b.first > t1)
                    continue;
                const double x0 = area.left() + (qMax(b.first, t0) - t0) / (t1 - t0) * area.width();
                const double x1 = area.left() + (qMin(b.second, t1) - t0) / (t1 - t0) * area.width();
                p.fillRect(QRectF(x0, area.top(), qMax(1.0, x1 - x0), area.height()), lit ? QColor(0, 0, 0, 14) : QColor(255, 255, 255, 18));
            }
        // the range of what is shown (0 always in it)
        double lo = 0, hi = 0;
        bool any = false;
        for (const Line &l : std::as_const(lines)) {
            const QVector<double> &v = l.second ? l.s->b : l.s->a;
            for (auto i = first(l.s->t, t0); i < l.s->t.size() && l.s->t[i] <= t1; i++) {
                lo = qMin(lo, v[i]);
                hi = qMax(hi, v[i]);
                any = true;
            }
        }
        if (!any) {
            p.setPen(soft);
            p.drawText(area, Qt::AlignCenter, empty);
            return;
        }
        if (hi - lo < 1e-9)
            hi = lo + 1;
        const double pad = (hi - lo) * 0.08;
        lo -= pad;
        hi += pad;
        auto yOf = [&](double v) { return area.bottom() - (v - lo) / (hi - lo) * area.height(); };
        // the grid: a round step, about four lines
        const double raw = (hi - lo) / 4, mag = std::pow(10.0, std::floor(std::log10(raw)));
        const double step = raw / mag < 2 ? 2 * mag : raw / mag < 5 ? 5 * mag : 10 * mag;
        for (double g = std::ceil(lo / step) * step; g <= hi; g += step) {
            const double y = yOf(g);
            p.setPen(qAbs(g) < step / 2 ? (lit ? QColor(0xa9, 0xb0, 0xba) : QColor(0x4a, 0x52, 0x60)) : faint);
            p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
            p.setPen(soft);
            p.drawText(QRectF(0, y - 7, area.left() - 4, 14), Qt::AlignRight | Qt::AlignVCenter, QLocale().toString(qAbs(g) < step / 2 ? 0.0 : g, qAbs(step) >= 1 ? 'f' : 'g', qAbs(step) >= 1 ? 0 : 3));
        }
        p.setPen(soft);
        p.drawText(QRectF(0, area.bottom() + 2, area.left() - 4, 14), Qt::AlignRight, unit);
        // the time: seconds before the last moment shown
        const double tstep = (t1 - t0) <= 2 ? 0.25 : (t1 - t0) <= 10 ? 1 : 10;
        for (double g = 0; g <= t1 - t0 + 1e-9; g += tstep) {
            const double x = area.right() - g / (t1 - t0) * area.width();
            p.setPen(faint);
            p.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
            p.setPen(soft);
            if (g == 0)     // (the last moment shown, the printer's time: inside the graph)
                p.drawText(QRectF(x - 80, area.bottom() + 2, 80, 14), Qt::AlignRight, tr("%1 s").arg(t1, 0, 'f', 1));
            else if (x - area.left() > 20 && area.right() - x > 50)
                p.drawText(QRectF(x - 30, area.bottom() + 2, 60, 14), Qt::AlignCenter, QStringLiteral("−%1").arg(g));
        }
        // the lines: each column of pixels from its least to its greatest value
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setClipRect(area);
        for (const Line &l : std::as_const(lines)) {
            const QVector<double> &v = l.second ? l.s->b : l.s->a;
            QPolygonF poly;
            int col = INT_MIN;
            double mn = 0, mx = 0;
            auto flush = [&] {
                if (col == INT_MIN)
                    return;
                poly << QPointF(col + 0.5, yOf(mn));
                if (mx != mn)
                    poly << QPointF(col + 0.5, yOf(mx));
            };
            for (auto i = first(l.s->t, t0); i < l.s->t.size() && l.s->t[i] <= t1; i++) {
                const int c = int(area.left() + (l.s->t[i] - t0) / (t1 - t0) * area.width());
                if (c != col) {
                    flush();
                    col = c;
                    mn = mx = v[i];
                } else {
                    mn = qMin(mn, v[i]);
                    mx = qMax(mx, v[i]);
                }
            }
            flush();
            p.setPen(QPen(l.colour, 1.3, l.style));
            p.drawPolyline(poly);
        }
        p.setClipping(false);
        // the values where the pointer is
        if (hover >= area.left() && hover <= area.right()) {
            const double at = t0 + (hover - area.left()) / area.width() * (t1 - t0);
            p.setPen(lit ? QColor(0x3a, 0x40, 0x4a) : QColor(0xc8, 0xcc, 0xd4));
            p.drawLine(QPointF(hover, area.top()), QPointF(hover, area.bottom()));
            QStringList said{tr("%1 s").arg(at, 0, 'f', 3)};
            for (const Line &l : std::as_const(lines)) {
                const auto i = first(l.s->t, at);
                if (i < l.s->t.size() && qAbs(l.s->t[i] - at) < (t1 - t0) / 50)
                    said << QStringLiteral("%1 %2").arg(l.name, QLocale().toString((l.second ? l.s->b : l.s->a)[i], 'f', 1));
            }
            const QString text = said.join(QStringLiteral("   ")) + QStringLiteral(" ") + unit;
            const QRectF box = p.fontMetrics().boundingRect(text).adjusted(-5, -3, 5, 3);
            QRectF at2 = box.translated(qMin(hover + 8, area.right() - box.width()) - box.left(), area.top() + 4 - box.top());
            p.fillRect(at2, lit ? QColor(0xff, 0xff, 0xff, 230) : QColor(0x22, 0x26, 0x2e, 230));
            p.drawText(at2, Qt::AlignCenter, text);
        }
    }

private:
    static qsizetype first(const QVector<double> &t, double from) { return std::lower_bound(t.cbegin(), t.cend(), from) - t.cbegin(); }
    double hover = -1;
};

}   // namespace vib

class VibrationPane : public QWidget
{
public:
    std::function<void(bool)> onRecording;      // a recording began or ended (here, on the command line, or the printer stopped)

    explicit VibrationPane(const QString &printer, QWidget *parent = nullptr) : QWidget(parent), id(printer)
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 6, 8, 6);
        v->setSpacing(6);
        // the top line: Record / Stop, the file, what is recorded, More
        auto *top = new QHBoxLayout;
        top->setSpacing(8);
        recordButton = new QPushButton(tr("Record"));
        recordButton->setAccessibleName(tr("Record vibrations"));
        connect(recordButton, &QPushButton::clicked, this, [this] { record(!recording); });
        top->addWidget(recordButton);
        fileLabel = new QLabel;
        fileLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        fileLabel->setMinimumWidth(40);
        fileLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        top->addWidget(fileLabel, 1);
        changeButton = new QPushButton(tr("Change…"));
        changeButton->setToolTip(tr("Where to save the next recording"));
        connect(changeButton, &QPushButton::clicked, this, [this] { chooseFile(); });
        top->addWidget(changeButton);
        sizeLabel = new QLabel;
        top->addWidget(sizeLabel);
        moreButton = new QPushButton(tr("More"));
        moreButton->setFlat(true);
        moreButton->setCursor(Qt::PointingHandCursor);
        top->addWidget(moreButton);
        v->addLayout(top);
        moreText = new QLabel;
        moreText->setWordWrap(true);
        moreText->setTextInteractionFlags(Qt::TextSelectableByMouse);
        moreText->setEnabled(false);
        moreText->hide();
        v->addWidget(moreText);
        connect(moreButton, &QPushButton::clicked, this, [this] {
            moreText->setVisible(!moreText->isVisible());
            moreButton->setText(moreText->isVisible() ? tr("Less") : tr("More"));
        });
        whyNot = new QLabel;
        whyNot->setWordWrap(true);
        whyNot->hide();
        v->addWidget(whyNot);

        pages = new QStackedWidget;
        v->addWidget(pages, 1);
        // the live graphs
        auto *live = new QWidget;
        auto *lv = new QVBoxLayout(live);
        lv->setContentsMargins(0, 0, 0, 0);
        lv->setSpacing(2);
        auto *spanRow = new QHBoxLayout;
        liveHead = new QLabel;
        liveHead->setTextFormat(Qt::RichText);
        spanRow->addWidget(liveHead, 1);
        span = new QComboBox;
        for (int s : {1, 2, 10, 60})
            span->addItem(s == 1 ? tr("1 second") : tr("%1 seconds").arg(s), s);
        span->setCurrentIndex(1);
        span->setToolTip(tr("How much printer time the graphs show"));
        span->setAccessibleName(tr("Time shown"));
        connect(span, &QComboBox::currentIndexChanged, this, [this] { redraw(); });
        spanRow->addWidget(span);
        lv->addLayout(spanRow);
        auto legend = [](const QString &what) {
            auto *l = new QLabel(QStringLiteral("<b>%1</b> &nbsp; <span style='color:%2'>■ X</span> &nbsp; <span style='color:%3'>■ Y</span>")
                                     .arg(what, vib::xColor().name(), vib::yColor().name()));
            l->setTextFormat(Qt::RichText);
            return l;
        };
        lv->addWidget(legend(tr("The head's deviation from its stepped position")));
        devPlot = new vib::Plot;
        devPlot->unit = tr("µm");
        devPlot->empty = tr("Not recording");
        devPlot->lines = {{&dev, false, vib::xColor(), Qt::SolidLine, QStringLiteral("X")}, {&dev, true, vib::yColor(), Qt::SolidLine, QStringLiteral("Y")}};
        devPlot->bands = &bands;
        lv->addWidget(devPlot, 3);
        lv->addWidget(legend(tr("The model's acceleration at the head")));
        accPlot = new vib::Plot;
        accPlot->unit = tr("mm/s²");
        accPlot->empty = tr("Not recording");
        accPlot->lines = {{&acc, false, vib::xColor(), Qt::SolidLine, QStringLiteral("X")}, {&acc, true, vib::yColor(), Qt::SolidLine, QStringLiteral("Y")}};
        accPlot->bands = &bands;
        lv->addWidget(accPlot, 2);
        sensorLegend = legend(tr("Accelerometer readings, as the firmware received them"));
        sensorLegend->setToolTip(tr("Each sensor's readings, including the chip's noise and offsets, as Klipper received them; only while the firmware reads it (during a test: ACCELEROMETER_MEASURE, TEST_RESONANCES, SHAPER_CALIBRATE)"));
        lv->addWidget(sensorLegend);
        sensorPlot = new vib::Plot;
        sensorPlot->unit = tr("mm/s²");
        sensorPlot->empty = tr("No readings yet: the firmware reads its accelerometers only during a test (ACCELEROMETER_MEASURE, SHAPER_CALIBRATE)");
        sensorPlot->bands = &bands;
        lv->addWidget(sensorPlot, 2);
        pages->addWidget(live);

        // the summary after a stop (scrolled where the pane is low)
        auto *sumScroll = new QScrollArea;
        sumScroll->setWidgetResizable(true);
        sumScroll->setFrameShape(QFrame::NoFrame);
        auto *sum = new QWidget;
        auto *sv = new QVBoxLayout(sum);
        sv->setContentsMargins(0, 0, 0, 0);
        summaryHead = new QLabel;
        summaryHead->setWordWrap(true);
        summaryHead->setTextFormat(Qt::RichText);
        summaryHead->setTextInteractionFlags(Qt::TextSelectableByMouse);
        sv->addWidget(summaryHead);
        tiles = new QGridLayout;
        tiles->setSpacing(6);
        sv->addLayout(tiles);
        sensorsText = new QLabel;
        sensorsText->setWordWrap(true);
        sensorsText->setTextFormat(Qt::RichText);
        sensorsText->setTextInteractionFlags(Qt::TextSelectableByMouse);
        sv->addWidget(sensorsText);
        movesTable = new QTableWidget;
        movesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        movesTable->verticalHeader()->hide();
        movesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        movesTable->setMinimumHeight(180);
        sv->addWidget(movesTable, 1);
        auto *sumButtons = new QHBoxLayout;
        allMoves = new QPushButton;
        connect(allMoves, &QPushButton::clicked, this, [this] {
            showAll = !showAll;
            fillMoves();
        });
        sumButtons->addWidget(allMoves);
        sumButtons->addStretch(1);
        auto *files = new QPushButton(tr("Show the files"));
        files->setToolTip(tr("Open the folder with the recording, its summary and the accelerometer files"));
        connect(files, &QPushButton::clicked, this, [this] {
            if (!summaryOf.isEmpty())
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(summaryOf).absolutePath()));
        });
        sumButtons->addWidget(files);
        auto *other = new QPushButton(tr("Summary of another recording…"));
        connect(other, &QPushButton::clicked, this, [this] { summaryOfFile(); });
        sumButtons->addWidget(other);
        auto *back = new QPushButton(tr("Live graphs"));
        connect(back, &QPushButton::clicked, this, [this] { pages->setCurrentIndex(0); });
        sumButtons->addWidget(back);
        sv->addLayout(sumButtons);
        sumScroll->setWidget(sum);
        pages->addWidget(sumScroll);

        statusTimer = new QTimer(this);
        connect(statusTimer, &QTimer::timeout, this, [this] { fetchStatus(); });
        statusTimer->start(1500);
        rowsTimer = new QTimer(this);
        connect(rowsTimer, &QTimer::timeout, this, [this] { fetchRows(); });
        rowsTimer->start(100);
        words();
    }

    bool isRecording() const { return recording; }

    // Record (with the file chosen, else the printer's folder) or Stop
    void record(bool on)
    {
        if (on == recording || asking)
            return;
        QJsonArray args{on ? "start" : "stop"};
        if (on && !chosen.isEmpty())
            args << chosen;
        asking = true;
        recordButton->setEnabled(false);
        const QByteArray i = id.toUtf8(), a = QJsonDocument(args).toJson(QJsonDocument::Compact);
        async(this, [i, a] { return take(nvm_vib_json(i.constData(), a.constData())); }, [this, on](const QJsonObject &r) {
            asking = false;
            recordButton->setEnabled(true);
            if (!r["ok"].toBool()) {
                said(r["error"].toString());
                if (onRecording)        // (the menu's tick back as it is)
                    onRecording(recording);
                fetchStatus();
                return;
            }
            said(QString());
            if (on) {
                begin(r["path"].toString(), r["sensors"].toArray());
                chosen.clear();
            } else {
                ended();
                showSummary(r["summary"].toString());
            }
        });
    }

    // For pictures and tests: "vib record|stop", "vib span SECONDS", "vib summary FILE.csv", "vib live", "vib grab FILE.png"
    bool play(const QString &what, const QString &arg)
    {
        if (what != "vib")
            return false;
        const QString op = arg.section(' ', 0, 0), rest = arg.section(' ', 1);
        if (op == "record" || op == "stop")
            record(op == "record");
        else if (op == "span")
            span->setCurrentIndex(qMax(0, span->findData(rest.toInt())));
        else if (op == "summary")
            summaryOfFile(rest);
        else if (op == "live")
            pages->setCurrentIndex(0);
        else if (op == "grab")      // "vib grab FILE.png": the window, as it is
            window()->grab().save(rest);
        return true;
    }

protected:
    void showEvent(QShowEvent *e) override
    {
        QWidget::showEvent(e);
        fetchStatus();
    }

private:
    // ---- the state: from the printer's emulator

    void fetchStatus()
    {
        if (statusBusy || !window()->isVisible() || (!isVisible() && !recording))
            return;
        statusBusy = true;
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_vib_json(i.constData(), "[\"status\"]")); }, [this](const QJsonObject &r) {
            statusBusy = false;
            if (asking)
                return;
            if (!r["ok"].toBool()) {
                // (switched off, or not up yet: nothing to record from)
                available = false;
                why = r["error"].toString().contains(QStringLiteral("not running")) ? tr("The printer is not running.") : r["error"].toString();
                if (recording) {
                    ended();
                    said(tr("The printer stopped while recording: %1 keeps what was recorded up to then (use Summary of another recording… to summarize it).").arg(QDir::toNativeSeparators(path)));
                }
                words();
                return;
            }
            if (r["recording"].toBool()) {
                available = true;
                why.clear();
                rows = r["rows"].toInteger();
                const QString p = r["path"].toString();
                if (!recording || p != path)
                    begin(p, r["sensors"].toArray());       // (started elsewhere: on the command line)
                else
                    takeSensors(r["sensors"].toArray());
            } else {
                available = r["available"].toBool();
                why = available ? QString() : tr("This printer's emulator has no vibration recorder (an older build, or a printer whose X axis is not driven by an emulated chip).");
                if (recording) {        // (stopped elsewhere)
                    ended();
                    const QString json = QFileInfo(path).path() + "/" + QFileInfo(path).completeBaseName() + ".json";
                    if (QFileInfo::exists(json))
                        showSummary(json);
                }
                lastFile = r["last"].toString();
            }
            words();
        });
    }

    void begin(const QString &p, const QJsonArray &sensors)
    {
        recording = true;
        available = true;
        path = p;
        dev.clear();
        acc.clear();
        bands.clear();
        havePlace = false;
        now = 0;
        sensorPlot->lines.clear();      // (before the series it points into go)
        sensorSeries.clear();
        sensorNames.clear();
        offsets.clear();
        // (a long recording begun elsewhere: from about its last minute)
        offsets[path] = qMax<qint64>(0, QFileInfo(path).size() - 60 * 1000 * 80);
        takeSensors(sensors);
        pages->setCurrentIndex(0);
        words();
        if (onRecording)
            onRecording(true);
    }

    void takeSensors(const QJsonArray &sensors)
    {
        bool changed = false;
        for (const auto &v : sensors) {
            const QJsonObject s = v.toObject();
            const QString p = s["path"].toString();
            if (p.isEmpty() || offsets.contains(p))
                continue;
            offsets[p] = qMax<qint64>(0, QFileInfo(p).size() - 60 * 3200 * 70);
            sensorNames[p] = tr("%1 on %2").arg(s["kind"].toString(), s["chip"].toString());
            sensorSeries[p] = vib::Series();
            changed = true;
        }
        if (changed) {
            // one pair of lines a sensor: the first solid, the next dashed
            sensorPlot->lines.clear();
            int n = 0;
            for (auto it = sensorSeries.cbegin(); it != sensorSeries.cend(); ++it, ++n) {
                const Qt::PenStyle style = n == 0 ? Qt::SolidLine : n == 1 ? Qt::DashLine : Qt::DotLine;
                const QString tag = sensorSeries.size() > 1 ? QStringLiteral(" (%1)").arg(sensorNames[it.key()]) : QString();
                sensorPlot->lines << vib::Plot::Line{&it.value(), false, vib::xColor(), style, "X" + tag} << vib::Plot::Line{&it.value(), true, vib::yColor(), style, "Y" + tag};
            }
            QStringList names;
            for (const QString &p : sensorSeries.keys())
                names << sensorNames[p];
            sensorLegend->setToolTip(names.join(QStringLiteral(", ")) + (sensorSeries.size() > 1 ? tr(": first solid, second dashed") : QString()));
        }
    }

    void ended()
    {
        recording = false;
        lastFile = path;
        words();
        if (onRecording)
            onRecording(false);
    }

    // ---- the rows, while the pane is shown

    void fetchRows()
    {
        if (rowsBusy || !recording || !isVisible())
            return;
        rowsBusy = true;
        QList<QPair<QByteArray, qint64>> asks;
        for (auto it = offsets.cbegin(); it != offsets.cend(); ++it)
            asks << qMakePair(it.key().toUtf8(), it.value());
        async(this, [asks] {
            QJsonObject out;
            for (const auto &a : asks)
                out[QString::fromUtf8(a.first)] = take(nvm_vib_rows_json(a.first.constData(), quint64(a.second), 20000));
            return out;
        }, [this](const QJsonObject &r) {
            rowsBusy = false;
            for (auto it = r.begin(); it != r.end(); ++it) {
                const QJsonObject got = it.value().toObject();
                if (!got["ok"].toBool() || !offsets.contains(it.key()))
                    continue;
                offsets[it.key()] = got["next"].toInteger();
                if (got["kind"].toString() == "recording")
                    takeRecording(got["rows"].toArray());
                else if (sensorSeries.contains(it.key()))
                    for (const auto &row : got["rows"].toArray()) {
                        const QJsonArray x = row.toArray();
                        sensorSeries[it.key()].add(x[0].toDouble(), x[4].toDouble(), x[5].toDouble());
                    }
            }
            // the last minute is kept
            const double from = now - 61;
            dev.keepFrom(from);
            acc.keepFrom(from);
            for (auto &s : sensorSeries)
                s.keepFrom(from);
            while (!bands.isEmpty() && bands.first().second < from)
                bands.removeFirst();
            redraw();
            words();
        });
    }

    // the recorder's rows: printer_s, real_s, slow_pct, x, y, dev_x, dev_y, acc_x, acc_y; the
    // moves cut as the summary cuts them (the stepped place changing, gaps under 20 ms joined)
    void takeRecording(const QJsonArray &rowsIn)
    {
        for (const auto &row : rowsIn) {
            const QJsonArray x = row.toArray();
            const double t = x[0].toDouble(), px = x[3].toDouble(), py = x[4].toDouble();
            dev.add(t, x[5].toDouble(), x[6].toDouble());
            acc.add(t, x[7].toDouble(), x[8].toDouble());
            if (havePlace && (px != lastX || py != lastY)) {
                if (!bands.isEmpty() && t - bands.last().second <= 0.02)
                    bands.last().second = t;
                else
                    bands.append(qMakePair(t - 0.001, t));
            }
            lastX = px;
            lastY = py;
            havePlace = true;
            now = t;
        }
    }

    void redraw()
    {
        const double s = span->currentData().toDouble();
        const double t1 = qMax(now, s), t0 = t1 - s;
        for (vib::Plot *p : {devPlot, accPlot, sensorPlot}) {
            p->t0 = t0;
            p->t1 = t1;
            p->update();
        }
    }

    // ---- the words

    void words()
    {
        const QString cli = QStringLiteral("scribbler vib %1 start [FILE] · stop · status · summary [FILE]").arg(id);
        recordButton->setText(recording ? tr("Stop") : tr("Record"));
        recordButton->setEnabled(!asking && (recording || available));
        recordButton->setToolTip(recording ? tr("Stop recording and show the summary") : available ? tr("Record the head's motion every millisecond of printer time, plus each accelerometer's readings")
                                                                                                  : why);
        changeButton->setVisible(!recording);
        if (recording) {
            // (the file's name; where it is, on hover)
            fileLabel->setText(QFileInfo(path).fileName());
            fileLabel->setToolTip(QDir::toNativeSeparators(path));
            const double secs = double(rows) / 1000;
            sizeLabel->setText(tr("%1 of printer time · %2").arg(secs < 60 ? tr("%1 s").arg(secs, 0, 'f', 1) : tr("%1 min %2 s").arg(int(secs) / 60).arg(int(secs) % 60, 2, 10, QLatin1Char('0')),
                                                                       QLocale().formattedDataSize(QFileInfo(path).size())));
        } else {
            fileLabel->setText(chosen.isEmpty() ? tr("Saved in the printer's folder: vib/vib-TIME.csv") : QFileInfo(chosen).fileName());
            fileLabel->setToolTip(chosen.isEmpty() ? tr("Each recording gets its own file, named after its start time") : QDir::toNativeSeparators(chosen));
            sizeLabel->clear();
        }
        whyNot->setText(why);
        whyNot->setVisible(!recording && !why.isEmpty());
        moreText->setText(tr("The recorder writes the head's position and its deviation from the stepped position every millisecond of printer time, "
                             "plus each accelerometer's readings as the firmware received them (FILE-accel-CHIP.csv) in a separate file. "
                             "About 70 KB per second of printer time (250 MB an hour), more while a sensor is read; about 0.4 % of one CPU core on this computer. "
                             "Closing this pane does not stop it. When it stops, a summary is saved next to the file (FILE.json). "
                             "Command-line equivalent: %1").arg(cli));
        liveHead->setText(recording ? tr("Recording · moves are shown as light bands; the gaps between them are settling time") : tr("Not recording"));
    }

    void said(const QString &text)
    {
        whyNot->setText(text);
        whyNot->setVisible(!text.isEmpty());
    }

    void chooseFile()
    {
        QSettings st;
        const QString f = QFileDialog::getSaveFileName(this, tr("Save vibration recording as"), st.value("vib/dir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString(),
                                                       tr("Recordings (*.csv)"));
        if (f.isEmpty())
            return;
        st.setValue("vib/dir", QFileInfo(f).absolutePath());
        chosen = f.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive) ? f : f + ".csv";
        words();
    }

    // ---- the summary

    void summaryOfFile(QString f = QString())
    {
        if (f.isEmpty()) {
            QSettings st;
            f = QFileDialog::getOpenFileName(this, tr("Summary of a recording"), lastFile.isEmpty() ? st.value("vib/dir").toString() : QFileInfo(lastFile).absolutePath(),
                                             tr("Recordings (*.csv)"));
            if (f.isEmpty())
                return;
        }
        summaryHead->setText(tr("Reading %1…").arg(QDir::toNativeSeparators(f).toHtmlEscaped()));
        pages->setCurrentIndex(1);
        const QByteArray i = id.toUtf8(), a = QJsonDocument(QJsonArray{"summary", f}).toJson(QJsonDocument::Compact);
        async(this, [i, a] { return take(nvm_vib_json(i.constData(), a.constData())); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool()) {
                summaryHead->setText(r["error"].toString().toHtmlEscaped());
                return;
            }
            showSummary(r["summary"].toString());
        });
    }

    void showSummary(const QString &jsonPath)
    {
        QFile f(jsonPath);
        if (!f.open(QIODevice::ReadOnly)) {
            summaryHead->setText(tr("No summary: %1").arg(QDir::toNativeSeparators(jsonPath).toHtmlEscaped()));
            pages->setCurrentIndex(1);
            return;
        }
        summaryOf = jsonPath;
        summary = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject run = summary["run"].toObject(), e = run["energy_um2s"].toObject();
        summaryHead->setText(tr("<b>Summary</b> of %1").arg(QDir::toNativeSeparators(summary["file"].toString(jsonPath)).toHtmlEscaped()));
        while (QLayoutItem *it = tiles->takeAt(0)) {
            if (it->widget())
                it->widget()->deleteLater();
            delete it;
        }
        auto num = [](double v, int d = 1) { return QLocale().toString(v, 'f', d); };
        auto pair = [&](const QJsonValue &v) { return tr("X %1 · Y %2").arg(num(v.toArray()[0].toDouble()), num(v.toArray()[1].toDouble())); };
        const QJsonObject slow = run["slow_pct"].toObject();
        const QList<QPair<QString, QString>> list = {
            {tr("Moves"), QString::number(run["moves"].toInt())},
            {tr("Residual energy, settling"), tr("%1 µm²·s").arg(num(e["settling"].toDouble()))},
            {tr("Residual energy, whole run"), tr("%1 µm²·s").arg(num(e["total"].toDouble()))},
            {tr("RMS deviation"), pair(run["rms_um"]) + tr(" µm")},
            {tr("Peak deviation"), pair(run["peak_um"]) + tr(" µm")},
            {tr("Dominant ring"), run["dominant_hz"].isDouble() ? tr("%1 Hz").arg(num(run["dominant_hz"].toDouble())) : tr("none")},
            {tr("Mean settling RMS"), tr("%1 µm").arg(num(run["settle_rms_um_mean"].toDouble(), 2))},
            {tr("Printer time"), run["time_factor"].toDouble() < 1.005 && slow["max"].toDouble() < 100.5
                                       ? tr("%1 s in %2 s real time (real-time speed)").arg(num(run["printer_s"].toDouble()), num(run["real_s"].toDouble()))
                                       : tr("%1 s in %2 s real time (%3× slower on average, %4× at worst)").arg(num(run["printer_s"].toDouble()), num(run["real_s"].toDouble()), num(run["time_factor"].toDouble(), 2),
                                                                                                          num(slow["max"].toDouble() / 100, 2))},
        };
        int n = 0;
        for (const auto &t : list) {
            auto *tile = new QLabel(QStringLiteral("<small>%1</small><br><b>%2</b>").arg(t.first.toHtmlEscaped(), t.second.toHtmlEscaped()));
            tile->setTextFormat(Qt::RichText);
            tile->setFrameShape(QFrame::StyledPanel);
            tile->setMargin(6);
            tile->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
            tile->setTextInteractionFlags(Qt::TextSelectableByMouse);
            tiles->addWidget(tile, n / 4, n % 4);
            n++;
        }
        QStringList sens;
        for (const auto &v : summary["sensors"].toArray()) {
            const QJsonObject s = v.toObject();
            const QJsonArray rms = s["still_rms_mms2"].toArray();
            sens << tr("<b>%1</b> (%2): %3 readings, %4 per second%5").arg(QFileInfo(s["file"].toString()).fileName().toHtmlEscaped(), s["kind"].toString().toHtmlEscaped())
                        .arg(s["readings"].toInteger()).arg(num(s["per_s"].toDouble()))
                        .arg(rms.size() == 3 ? tr("; noise while the head is still: X %1, Y %2, Z %3 mm/s² RMS").arg(num(rms[0].toDouble()), num(rms[1].toDouble()), num(rms[2].toDouble())) : QString());
        }
        sensorsText->setText(sens.isEmpty() ? tr("No accelerometer was read while recording.") : tr("Accelerometers: ") + sens.join(QStringLiteral("<br>")));
        showAll = false;
        fillMoves();
        pages->setCurrentIndex(1);
    }

    void fillMoves()
    {
        const QJsonArray moves = summary["moves"].toArray();
        const int shown = showAll ? int(moves.size()) : qMin(10, int(moves.size()));
        movesTable->clear();
        movesTable->setColumnCount(8);
        movesTable->setHorizontalHeaderLabels({tr("Start (s)"), tr("From → to (mm)"), tr("Distance (mm)"), tr("RMS X / Y (µm)"), tr("Peak X / Y (µm)"),
                                               tr("Settling RMS X / Y (µm)"), tr("Settling energy (µm²·s)"), tr("Ring (Hz)")});
        movesTable->setRowCount(shown);
        // (rounded first, + 0.0: no "-0.0")
        auto one = [](double v, int d) { const double p = std::pow(10.0, d); return QString::number(std::round(v * p) / p + 0.0, 'f', d); };
        auto two = [one](const QJsonValue &v, int d) { return QStringLiteral("%1 / %2").arg(one(v.toArray()[0].toDouble(), d), one(v.toArray()[1].toDouble(), d)); };
        for (int i = 0; i < shown; i++) {
            const QJsonObject m = moves[i].toObject(), st = m["settle"].toObject();
            const QStringList cells = {QString::number(m["start"].toDouble(), 'f', 3),
                                       QStringLiteral("%1 → %2").arg(two(m["from"], 1).replace(" / ", ", "), two(m["to"], 1).replace(" / ", ", ")),
                                       QString::number(m["distance_mm"].toDouble(), 'f', 1), two(m["rms_um"], 1), two(m["peak_um"], 1), two(st["rms_um"], 1),
                                       QString::number(st["energy_um2s"].toDouble(), 'f', 1), st["hz"].isDouble() ? QString::number(st["hz"].toDouble(), 'f', 1) : QStringLiteral("–")};
            for (int c = 0; c < cells.size(); c++) {
                auto *item = new QTableWidgetItem(cells[c]);
                if (c != 1)
                    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
                movesTable->setItem(i, c, item);
            }
        }
        movesTable->resizeColumnsToContents();
        allMoves->setVisible(moves.size() > 10);
        allMoves->setText(showAll ? tr("The first 10 moves") : tr("All %1 moves").arg(moves.size()));
    }

    QString id, path, chosen, lastFile, why, summaryOf;
    bool recording = false, available = true, asking = false, statusBusy = false, rowsBusy = false, showAll = false, havePlace = false;
    qint64 rows = 0;
    double now = 0, lastX = 0, lastY = 0;
    vib::Series dev, acc;
    QMap<QString, vib::Series> sensorSeries;
    QMap<QString, QString> sensorNames;
    QMap<QString, qint64> offsets;      // each file's: how far it was read
    QVector<QPair<double, double>> bands;
    QJsonObject summary;
    QPushButton *recordButton, *changeButton, *moreButton, *allMoves;
    QLabel *fileLabel, *sizeLabel, *moreText, *whyNot, *liveHead, *sensorLegend, *summaryHead, *sensorsText;
    QComboBox *span;
    QStackedWidget *pages;
    vib::Plot *devPlot, *accPlot, *sensorPlot;
    QGridLayout *tiles;
    QTableWidget *movesTable;
    QTimer *statusTimer, *rowsTimer;
};
