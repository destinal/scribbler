// The simulated plastic in the printer window (host/core plastic.rs, README "Simulated plastic"):
// while the Tweaks tab's switch is on, each print is recorded with the head's true path; here the
// 3D view draws the part along it (Scene3D::setSimulated), coloured by how far each outer wall is
// from where the steps put it and exaggerated if wanted, the Vibration pane gets the outer wall
// unrolled, and the part can be exported. All of it is hidden while the switch is off.
#pragma once
#include <QtWidgets>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>
#include "widgets.h"
#include "view3d.h"

namespace plastic {

// a deviation's colour: blue inward, a light grey at none, red outward (as the exports colour it)
inline QColor colour(float dev, float scale)
{
    const float f = qBound(-1.f, dev / qMax(scale, 1e-6f), 1.f);
    const float lo[3] = {59, 76, 192}, mid[3] = {242, 242, 242}, hi[3] = {180, 4, 38};
    const float *b = f < 0 ? lo : hi, t = std::fabs(f);
    return QColor(int(mid[0] + (b[0] - mid[0]) * t), int(mid[1] + (b[1] - mid[1]) * t), int(mid[2] + (b[2] - mid[2]) * t));
}

// the exaggerations offered (the slider's stops)
inline const QVector<int> &stops()
{
    static const QVector<int> s{1, 5, 10, 20, 50};
    return s;
}

// A bar of the colour scale: "in -176 µm [blue..red] +176 µm out".
class Legend : public QWidget
{
public:
    float scale = 1;
    QSize sizeHint() const override { return {230, 20}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QString left = tr("in −%1 µm").arg(qRound(scale)), right = tr("+%1 µm out").arg(qRound(scale));
        const QFontMetrics fm(font());
        const int lw = fm.horizontalAdvance(left), rw = fm.horizontalAdvance(right);
        const QRect bar(lw + 6, height() / 2 - 4, qMax(20, width() - lw - rw - 12), 8);
        QLinearGradient g(bar.topLeft(), bar.topRight());
        for (int i = 0; i <= 10; i++)
            g.setColorAt(i / 10.0, colour((i - 5) / 5.f, 1));
        p.fillRect(bar, g);
        p.setPen(palette().color(QPalette::WindowText));
        p.drawText(QRect(0, 0, lw, height()), Qt::AlignVCenter | Qt::AlignLeft, left);
        p.drawText(QRect(bar.right() + 6, 0, rw, height()), Qt::AlignVCenter | Qt::AlignLeft, right);
    }
};

// The outer wall unrolled: along the wall across, the layers up, coloured by the outward deviation.
// Hover: the layer, its height, the place along the wall, the deviation. Drag across ripples along a
// layer: their number, wavelength and frequency (as Klipper's ringing tower is measured).
class WallView : public QWidget
{
public:
    WallView()
    {
        setMouseTracking(true);
        setMinimumSize(240, 120);
        setCursor(Qt::CrossCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    // nvm_plastic_wall_json's answer
    void setWall(const QJsonObject &w)
    {
        wall = w;
        rows = wall["layers"].toArray();
        scale = float(wall["scale_um"].toDouble(1));
        longest = 0;
        for (const auto &r : rows)
            longest = qMax(longest, r.toObject()["round"].toDouble());
        picture = QImage();
        update();
    }
    std::function<void(const QString &)> onSay;     // the readout under it
    // a drag across `layer` (from 1) from a to b mm, as the mouse would make it (the selftest)
    void measure(int layer, double a, double b)
    {
        sel = {layer - 1, a, b};
        selecting = true;
        say(sel.row, b);
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const QPalette &pal = palette();
        p.fillRect(rect(), pal.color(QPalette::Base));
        const QRect area = plot();
        if (rows.isEmpty() || longest <= 0) {
            p.setPen(pal.color(QPalette::PlaceholderText));
            p.drawText(rect().adjusted(12, 0, -12, 0), Qt::AlignCenter | Qt::TextWordWrap,
                       tr("No outer wall recorded yet. With Simulated plastic on (Tweaks tab), every print is recorded."));
            return;
        }
        if (picture.isNull())
            makePicture();
        p.drawImage(area, picture);
        // the scale: millimetres along, layers up
        p.setPen(pal.color(QPalette::PlaceholderText));
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.85);
        p.setFont(f);
        const double kx = area.width() / longest;
        const double step = longest > 400 ? 50 : longest > 120 ? 20 : longest > 40 ? 10 : 5;
        for (double s = 0; s <= longest + 1e-9; s += step)
            p.drawText(QPointF(area.left() + s * kx - 6, area.bottom() + 14), tr("%1 mm").arg(s));
        const double rh = double(area.height()) / rows.size();
        const int every = rows.size() > 60 ? 20 : 10;
        for (int j = 0; j < rows.size(); j += every)
            p.drawText(QRectF(0, area.bottom() - (j + 1) * rh - 6, area.left() - 4, 14), Qt::AlignRight | Qt::AlignVCenter, QString::number(j + 1));
        // a drag across ripples
        if (selecting && sel.row >= 0 && sel.row < rows.size()) {
            const double y = area.bottom() - (sel.row + 0.5) * rh;
            QPen pen(pal.color(QPalette::Text), 2);
            p.setPen(pen);
            p.drawLine(QPointF(area.left() + sel.a * kx, y), QPointF(area.left() + sel.b * kx, y));
        }
    }
    void resizeEvent(QResizeEvent *) override { update(); }
    void mousePressEvent(QMouseEvent *e) override
    {
        int row;
        double s;
        if (!at(e->position(), &row, &s))
            return;
        sel = {row, s, s};
        selecting = true;
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        int row;
        double s;
        if (!at(e->position(), &row, &s))
            return;
        if (selecting && (e->buttons() & Qt::LeftButton)) {
            sel.b = s;
            update();
            say(sel.row, s);
            return;
        }
        say(row, s);
    }
    void mouseReleaseEvent(QMouseEvent *) override {}

private:
    QRect plot() const { return rect().adjusted(30, 6, -8, -20); }
    bool at(const QPointF &pt, int *row, double *s) const
    {
        const QRect a = plot();
        if (rows.isEmpty() || longest <= 0 || !a.adjusted(0, 0, 1, 1).contains(pt.toPoint()))
            return false;
        *row = qBound(0, int((a.bottom() - pt.y()) / (double(a.height()) / rows.size())), int(rows.size()) - 1);
        *s = qMax(0.0, (pt.x() - a.left()) / (a.width() / longest));
        return true;
    }
    // the deviation and the time at s mm along a layer's wall (between its points; none in a jump)
    bool devAt(int row, double s, double *dev, double *ms) const
    {
        const QJsonArray pts = rows[row].toObject()["pts"].toArray();
        for (int i = 1; i < pts.size(); i++) {
            const QJsonArray a = pts[i - 1].toArray(), b = pts[i].toArray();
            const double pa = a[0].toDouble(), pb = b[0].toDouble();
            if (b[3].toInt() && pa <= s && s <= pb) {
                const double f = pb > pa ? (s - pa) / (pb - pa) : 0;
                *dev = a[1].toDouble() + (b[1].toDouble() - a[1].toDouble()) * f;
                *ms = a[2].toDouble() + (b[2].toDouble() - a[2].toDouble()) * f;
                return true;
            }
        }
        return false;
    }
    void say(int row, double s)
    {
        if (!onSay || row < 0 || row >= rows.size())
            return;
        const QJsonObject r = rows[row].toObject();
        double dev = 0, ms = 0;
        QString text = tr("Layer %1 (top %2 mm) · %3 mm along the wall").arg(row + 1).arg(r["z"].toDouble(), 0, 'f', 2).arg(s, 0, 'f', 1);
        if (devAt(row, s, &dev, &ms))
            text += tr(" · %1%2 µm").arg(dev >= 0 ? "+" : "").arg(dev, 0, 'f', 1);
        if (selecting && sel.row == row && std::fabs(sel.b - sel.a) > 0.2) {
            // the ripples between: their crossings of the mean, over the time the head took
            const double a = qMin(sel.a, sel.b), b = qMax(sel.a, sel.b);
            QVector<double> d;
            double t0 = 0, t1 = 0, x;
            const bool ok0 = devAt(row, a, &x, &t0), ok1 = devAt(row, b, &x, &t1);
            for (double p = a; p <= b; p += 0.02)
                if (devAt(row, p, &x, &ms))
                    d << x;
            double mean = 0;
            for (double v : d)
                mean += v;
            mean /= qMax(1, int(d.size()));
            int crossings = 0;
            for (int i = 1; i < d.size(); i++)
                crossings += (d[i - 1] - mean) * (d[i] - mean) < 0;
            const double waves = crossings / 2.0, secs = std::fabs(t1 - t0) / 1000;
            if (ok0 && ok1 && waves >= 0.5 && secs > 0)
                text = tr("Measured: %1 waves over %2 mm · wavelength %3 mm · at %4 mm/s: <b>%5 Hz</b>")
                           .arg(waves, 0, 'f', 1)
                           .arg(b - a, 0, 'f', 2)
                           .arg((b - a) / waves, 0, 'f', 2)
                           .arg((b - a) / secs, 0, 'f', 0)
                           .arg(waves / secs, 0, 'f', 1);
        }
        onSay(text);
    }
    void makePicture()
    {
        const QRect a = plot();
        const int w = qMax(1, a.width()), h = int(rows.size());
        picture = QImage(w, h, QImage::Format_RGB32);
        picture.fill(palette().color(QPalette::Base));
        const double kx = w / longest;
        for (int j = 0; j < h; j++) {
            const QJsonObject r = rows[j].toObject();
            const QJsonArray pts = r["pts"].toArray();
            const double round = r["round"].toDouble();
            const int loop = qMax(1, int(round * kx));
            QRgb *line = reinterpret_cast<QRgb *>(picture.scanLine(h - 1 - j));
            for (int i = 1; i < pts.size(); i++) {
                const QJsonArray pa = pts[i - 1].toArray(), pb = pts[i].toArray();
                if (!pb[3].toInt())
                    continue;
                double sa = pa[0].toDouble(), sb = pb[0].toDouble();
                if (sb < sa)
                    sb += round;        // (round past the start: on from the left)
                const int xa = int(sa * kx), xb = int(sb * kx);
                for (int x = xa; x <= xb; x++) {
                    const float f = xb > xa ? float(x - xa) / float(xb - xa) : 0.f;
                    const float d = float(pa[1].toDouble() + (pb[1].toDouble() - pa[1].toDouble()) * f);
                    line[qMin(x % loop, w - 1)] = colour(d, scale).rgb();
                }
            }
        }
    }

    QJsonObject wall;
    QJsonArray rows;
    float scale = 1;
    double longest = 0;
    QImage picture;
    struct Sel { int row = -1; double a = 0, b = 0; } sel;
    bool selecting = false;
};

// The Vibration pane with a second mode: [Graphs | Unrolled wall] above it; the switch shown only
// while the simulated plastic is on.
class VibrationModes : public QWidget
{
public:
    VibrationModes(QWidget *graphs, QWidget *parent = nullptr) : QWidget(parent)
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(0);
        modeRow = new QWidget;
        auto *h = new QHBoxLayout(modeRow);
        h->setContentsMargins(8, 4, 8, 0);
        graphsButton = new QToolButton;
        graphsButton->setText(tr("Graphs"));
        wallButton = new QToolButton;
        wallButton->setText(tr("Unrolled wall"));
        for (QToolButton *b : {graphsButton, wallButton}) {
            b->setCheckable(true);
            b->setAutoExclusive(true);
            b->setToolButtonStyle(Qt::ToolButtonTextOnly);
            h->addWidget(b);
        }
        graphsButton->setChecked(true);
        h->addStretch(1);
        v->addWidget(modeRow);
        stack = new QStackedWidget;
        stack->addWidget(graphs);
        auto *wp = new QWidget;
        auto *wl = new QVBoxLayout(wp);
        wl->setContentsMargins(8, 4, 8, 4);
        auto *top = new QHBoxLayout;
        auto *lead = new QLabel(tr("The outer wall laid flat: along the wall →, layers ↑. Drag across ripples to measure them."));
        lead->setWordWrap(true);
        top->addWidget(lead, 1);
        legend = new Legend;
        top->addWidget(legend);
        wl->addLayout(top);
        view = new WallView;
        wl->addWidget(view, 1);
        readout = new QLabel;
        readout->setTextFormat(Qt::RichText);
        readout->setMinimumHeight(QFontMetrics(font()).height() + 4);
        wl->addWidget(readout);
        view->onSay = [this](const QString &t) { readout->setText(t); };
        stack->addWidget(wp);
        v->addWidget(stack, 1);
        connect(wallButton, &QToolButton::toggled, this, [this](bool on) {
            stack->setCurrentIndex(on ? 1 : 0);
            if (on && onWall)
                onWall();
        });
        setOn(false);
    }
    std::function<void()> onWall;       // the wall came to the front: its data wanted
    void setOn(bool on)
    {
        modeRow->setVisible(on);
        if (!on)
            graphsButton->setChecked(true);
    }
    bool wallShown() const { return stack->currentIndex() == 1 && isVisible(); }
    void showWall(bool on) { (on ? wallButton : graphsButton)->setChecked(true); }
    WallView *view;
    Legend *legend;

private:
    QWidget *modeRow;
    QToolButton *graphsButton, *wallButton;
    QStackedWidget *stack;
    QLabel *readout;
};

// The window's simulated plastic: the model of the last recording, read as it grows, and the 3D
// view's, the Machine pane's and the Vibration pane's parts of it.
class Plastic : public QObject
{
public:
    enum Colour { Filament, Height, Deviation };

    Plastic(const QString &printer, Machine3D *view, QWidget *parent) : QObject(parent), id(printer), solid(view), model(nvm_plastic_open(printer.toUtf8().constData()))
    {
        // under the 3D view: Exaggerate, the scale
        bar = new QWidget;
        auto *h = new QHBoxLayout(bar);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(new QLabel(tr("Exaggerate")));
        slider = new QSlider(Qt::Horizontal);
        slider->setRange(0, int(stops().size()) - 1);
        slider->setPageStep(1);
        slider->setTickPosition(QSlider::TicksBelow);
        slider->setMaximumWidth(140);
        slider->setAccessibleName(tr("Exaggerate the deviation"));
        slider->setToolTip(tr("Draws the head's deviation from the commanded path this many times larger, across the path only: ripples of a few µm become visible"));
        h->addWidget(slider);
        times = new QLabel;
        times->setMinimumWidth(QFontMetrics(times->font()).horizontalAdvance(QStringLiteral("×50")) + 4);
        h->addWidget(times);
        h->addSpacing(12);
        legend = new Legend;
        h->addWidget(legend, 1);
        connect(slider, &QSlider::valueChanged, this, [this](int i) {
            ex = stops().value(i, 1);
            times->setText(tr("×%1").arg(ex));
            badge->setText(tr("×%1").arg(ex));
            rebuild();
            place();
        });
        // the Machine pane's form: Walls
        wallsName = new QLabel(tr("Walls"));
        walls = new QLabel;
        walls->setToolTip(tr("How far the outer walls are from the commanded path (outward deviation), over the whole recording"));
        exportButton = new QPushButton(tr("Export the part…"));
        exportButton->setToolTip(tr("The part as simulated, for a mesh viewer: PLY (the deviation as a value, and colours), 3MF (with colours) or STL"));
        connect(exportButton, &QPushButton::clicked, this, [this] { exportPart(); });
        // over the 3D view: the exaggeration and what this is
        badge = new QLabel(solid);
        badge->setStyleSheet(QStringLiteral("background: #e0a33a; color: #1b1407; border-radius: 4px; padding: 1px 6px; font-weight: 700;"));
        tag = new QLabel(tr("Simulated plastic · approximate"), solid);
        tag->setToolTip(tr("Drawn along the head's true path from the printer's resonance model: as close to a real print as its resonance profile"));
        tag->setStyleSheet(QStringLiteral("background: rgba(30,33,38,200); color: #e8eaed; border-radius: 4px; padding: 2px 8px;"));
        solid->installEventFilter(this);
        slider->setValue(0);
        ex = 1;
        times->setText(tr("×1"));
        badge->setText(tr("×1"));
        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { poll(); });
        setOn(false);
    }
    ~Plastic() override { nvm_plastic_close(model); }

    // the switch (the printer's "plastic" setting, from its status)
    void setOn(bool yes)
    {
        if (yes == on && timer->isActive() == yes)
            return;
        on = yes;
        bar->setVisible(on);
        wallsName->setVisible(on);
        walls->setVisible(on);
        exportButton->setVisible(on);
        if (modes)
            modes->setOn(on);
        if (on) {
            timer->start(1000);
            poll();
        } else {
            timer->stop();
            solid->setSimulated({}, 0, 0);
        }
        place();
        if (onChanged)
            onChanged();
    }
    bool isOn() const { return on; }
    bool hasModel() const { return on && !verts.empty() && !hidden; }
    void setColour(int c)
    {
        mode = Colour(c);
        rebuild();
    }
    void setExaggeration(int x) { slider->setValue(qMax(0, int(stops().indexOf(x)))); }
    // "Clear the bed" was pressed (nvm_bed_clear): taken in now rather than at the next second
    void cleared()
    {
        if (on)
            poll();
    }
    void setModes(VibrationModes *m)
    {
        modes = m;
        modes->onWall = [this] { refreshWall(); };
        modes->setOn(on);
    }
    std::function<void()> onChanged;        // a part to draw came or went (the colour menu's Deviation)
    std::function<void(const QString &)> onSaid;     // what an export did (the status bar)
    QWidget *bar;
    QLabel *wallsName, *walls;
    QPushButton *exportButton;

    // For the selftest: "plastic ex N" (×N), "plastic wall [on|off]", "plastic measure LAYER A B", "plastic export FILE"
    bool play(const QString &what, const QString &arg)
    {
        if (what != "plastic")
            return false;
        const QStringList w = arg.split(' ', Qt::SkipEmptyParts);
        if (w.value(0) == "ex")
            setExaggeration(w.value(1).toInt());
        else if (w.value(0) == "wall" && modes)
            modes->showWall(w.value(1) != "off");
        else if (w.value(0) == "measure" && modes)
            modes->view->measure(w.value(1).toInt(), w.value(2).toDouble(), w.value(3).toDouble());
        else if (w.value(0) == "export")
            exportTo(w.value(1), false);
        return true;
    }

protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == solid && (e->type() == QEvent::Resize || e->type() == QEvent::Show))
            place();
        return false;
    }

private:
    void place()
    {
        const bool shown = hasModel();
        tag->setVisible(shown);
        badge->setVisible(shown && ex > 1);
        tag->adjustSize();
        badge->adjustSize();
        tag->move(solid->width() - tag->width() - 8, 8);
        badge->move(8, 8);
    }
    // reads what is new in the model
    void poll()
    {
        const qint64 n = nvm_plastic_poll(model);
        const quint32 e = nvm_plastic_epoch(model);
        bool changed = false;
        if (e != epoch) {
            // another recording: drawn in place of the record's strands from those of now on (all of them when
            // this window opened with it under way)
            if (epoch != 0)
                from = solid->strandCount();
            epoch = e;
            verts.clear();
            changed = true;
        }
        // taken off the bed ("Clear the bed", in any window or `scribbler clear-bed`): not drawn until the next recording
        if (nvm_plastic_cleared(model) != (hidden ? 1 : 0)) {
            hidden = !hidden;
            changed = true;
        }
        const size_t have = verts.size() / 12;
        if (n > 0 && size_t(n) > have) {
            verts.resize(size_t(n) * 12);
            const quint64 got = nvm_plastic_vertices(model, have, quint64(n) - have, verts.data() + have * 12);
            verts.resize(size_t(have + got) * 12);
            changed = true;
        }
        if (!changed)
            return;
        // the colour scale: the outer walls' 99th percentile
        std::vector<float> d;
        for (size_t i = 0; i < verts.size() / 12; i++)
            if ((int(verts[i * 12 + 10]) & 4) && verts[i * 12 + 11] != 0)
                d.push_back(std::fabs(verts[i * 12 + 11]));
        if (!d.empty()) {
            const size_t k = qMin(d.size() - 1, d.size() * 99 / 100);
            std::nth_element(d.begin(), d.begin() + std::ptrdiff_t(k), d.end());
            scale = qMax(0.1f, d[k]);
        }
        legend->scale = scale;
        legend->update();
        if (modes) {
            modes->legend->scale = scale;
            modes->legend->update();
        }
        rebuild();
        place();
        if (modes && modes->wallShown())
            refreshWall();
        if (onChanged)
            onChanged();
    }
    // the boxes for the 3D view, along the true path
    void rebuild()
    {
        if (!on || hidden || verts.empty()) {
            solid->setSimulated({}, 0, 0);
            walls->setText(on ? tr("nothing recorded yet") : QString());
            return;
        }
        const size_t n = verts.size() / 12;
        std::vector<float> out;
        out.reserve(n * Scene3D::STRIDE);
        const QColor fil = QColor(0xd8, 0x8a, 0x2c);
        const float filament[3] = {float(fil.redF()), float(fil.greenF()), float(fil.blueF())};
        double sum2 = 0, peak = 0;
        int outer = 0;
        float top = 0;
        auto truePlace = [this](const float *v) {
            const float en = v[4] * 1e-3f * float(ex), et = v[5] * 1e-3f * float(ex), nx = std::cos(v[6]), ny = std::sin(v[6]);
            return QPointF(v[1] + en * nx + et * ny, v[2] + en * ny - et * nx);
        };
        float lastZ = -1, layer = 0;
        for (size_t i = 0; i < n; i++) {
            const float *v = &verts[i * 12];
            const int flags = int(v[10]);
            if (flags & 4) {
                sum2 += double(v[11]) * v[11];
                peak = qMax(peak, double(std::fabs(v[11])));
                outer++;
            }
            top = qMax(top, v[3]);
            if (i + 1 >= n || (int(verts[(i + 1) * 12 + 10]) & 1))
                continue;       // (the strand's last point: no box from it)
            const float *u = &verts[(i + 1) * 12];
            if (v[3] != lastZ) {
                lastZ = v[3];
                layer = solid->layerNear(v[3]);
            }
            const QPointF a = truePlace(v), b = truePlace(u);
            float rgb[3];
            if (mode == Deviation) {
                const QColor c = colour((v[11] + u[11]) / 2, scale);
                rgb[0] = float(c.redF()), rgb[1] = float(c.greenF()), rgb[2] = float(c.blueF());
                if (int(layer) % 2)     // (the 3D view darkens every other layer: not the deviation's colours)
                    for (float &x : rgb)
                        x = qMin(1.f, x / 0.82f);
            } else {
                memcpy(rgb, filament, sizeof rgb);
            }
            const float w = qMax(0.15f, v[7]), hh = qMax(0.05f, v[8]);
            const float box[Scene3D::STRIDE] = {float(a.x()), float(a.y()), v[3], float(b.x()), float(b.y()), v[3], w, hh, rgb[0], rgb[1], rgb[2], layer};
            out.insert(out.end(), box, box + Scene3D::STRIDE);
        }
        solid->setSimulated(std::move(out), from, top);
        walls->setText(outer ? tr("outward RMS %1 µm, peak %2 µm").arg(std::sqrt(sum2 / outer), 0, 'f', 1).arg(peak, 0, 'f', 0) : tr("no outer walls yet"));
    }
    void refreshWall()
    {
        if (modes)
            modes->view->setWall(take(nvm_plastic_wall_json(model)));
    }
    void exportPart()
    {
        QSettings st;
        const QString dir = st.value("plastic/export-dir", QDir::homePath()).toString();
        QString selected;
        const QString file = QFileDialog::getSaveFileName(bar->window(), tr("Export the part"), QDir(dir).filePath(QStringLiteral("part.ply")),
                                                          tr("PLY, with the deviation (*.ply);;3MF, with colours (*.3mf);;STL (*.stl)"), &selected);
        if (file.isEmpty())
            return;
        st.setValue("plastic/export-dir", QFileInfo(file).absolutePath());
        bool exaggerated = false;
        if (ex > 1) {
            QMessageBox q(QMessageBox::Question, tr("Export the part"), tr("Export the walls as they are, or with the deviation shown ×%1 as in the view?").arg(ex), QMessageBox::NoButton, bar->window());
            QPushButton *real = q.addButton(tr("As they are"), QMessageBox::AcceptRole);
            q.addButton(tr("×%1, as shown").arg(ex), QMessageBox::AcceptRole);
            q.addButton(QMessageBox::Cancel);
            q.exec();
            if (q.clickedButton() == q.button(QMessageBox::Cancel))
                return;
            exaggerated = q.clickedButton() != real;
        }
        exportTo(file, exaggerated);
    }
    void exportTo(const QString &file, bool exaggerated)
    {
        QJsonArray args{QStringLiteral("export"), file};
        if (exaggerated)
            args << QStringLiteral("--exaggerate") << QString::number(ex);
        const QByteArray i = id.toUtf8(), a = QJsonDocument(args).toJson(QJsonDocument::Compact);
        exportButton->setEnabled(false);
        async(this, [i, a] { return take(nvm_plastic_json(i.constData(), a.constData())); }, [this, file](const QJsonObject &r) {
            exportButton->setEnabled(true);
            if (!onSaid)
                return;
            if (r["ok"].toBool())
                onSaid(tr("Exported the part to %1 (%2 layers, %3 triangles)").arg(QFileInfo(file).fileName()).arg(r["layers"].toInt()).arg(r["triangles"].toInt()));
            else
                onSaid(tr("Could not export the part: %1").arg(r["error"].toString()));
        });
    }

    QString id;
    Machine3D *solid;
    nvm_plastic *model;
    VibrationModes *modes = nullptr;
    QTimer *timer;
    QSlider *slider;
    QLabel *times, *badge, *tag;
    Legend *legend;
    std::vector<float> verts;       // the model's vertices, 12 floats each (nvm_plastic_vertices)
    quint32 epoch = 0;
    quint64 from = 0;
    bool on = false, hidden = false;
    int ex = 1;
    Colour mode = Filament;
    float scale = 1;
};

}   // namespace plastic
