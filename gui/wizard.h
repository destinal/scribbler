// The first-run wizard (F2): the launcher's right side while there is no printer, and File > "Set
// up a printer, step by step…" / "Check this computer…" later. Five steps: this computer (the
// core's doctor.rs), the printer (models.json joined with the recipes), its firmware (fetched with
// progress, resumed after a cut, cancelled; or a file of the user's), make it ready (the model's
// recipe run once as `scribbler golden make RECIPE --progress json`, a process of its own, so the
// job goes on when the wizard or the launcher is closed; or just the printer), done.
// A page, not a dialog: the list stays usable beside it. Nothing here changes the computer.
#pragma once
#include <QtWidgets>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QProcess>
#include <functional>
#include "widgets.h"
#include "shell.h"
#include "timing.h"
#if defined(SCRIBBLER_DBUS) && defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
#include <QDBusConnection>
#include <QDBusMessage>
#endif

namespace wizard {

inline QString megabytes(double b) { return QString::number(b / 1e6, 'f', 1) + QStringLiteral(" MB"); }

// "45 s", "7 min 10 s", "1 h 30 min"
inline QString duration(double s)
{
    const qint64 t = qRound64(qMax(0.0, s));
    if (t < 60)
        return QObject::tr("%1 s").arg(t);
    if (t < 3600)
        return t % 60 && t < 600 ? QObject::tr("%1 min %2 s").arg(t / 60).arg(t % 60) : QObject::tr("%1 min").arg(qRound(t / 60.0));
    return QObject::tr("%1 h %2 min").arg(t / 3600).arg(t % 3600 / 60, 2, 10, QChar('0'));
}

// What OpenGL this computer gives a window: "4.6", or "" where there is no 3.3 (the 3D view's need)
inline QString openGlVersion()
{
    QOffscreenSurface surface;
    surface.setFormat(QSurfaceFormat::defaultFormat());
    surface.create();
    QOpenGLContext ctx;
    ctx.setFormat(QSurfaceFormat::defaultFormat());
    if (!surface.isValid() || !ctx.create())
        return QString();
    const QSurfaceFormat f = ctx.format();
    const int v = f.majorVersion() * 10 + f.minorVersion();
    if (v < (ctx.isOpenGLES() ? 30 : 33))
        return QString();
    return QStringLiteral("%1%2.%3").arg(ctx.isOpenGLES() ? QStringLiteral("ES ") : QString()).arg(f.majorVersion()).arg(f.minorVersion());
}

// Whether the desktop's notification service answers (Linux, through D-Bus); -1 not known
inline int notificationsAnswer()
{
#if defined(SCRIBBLER_DBUS) && defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return 0;
    QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                                                    QStringLiteral("org.freedesktop.DBus"), QStringLiteral("NameHasOwner"));
    m << QStringLiteral("org.freedesktop.Notifications");
    const QDBusMessage r = bus.call(m, QDBus::Block, 2000);
    return r.type() == QDBusMessage::ReplyMessage && !r.arguments().isEmpty() && r.arguments().first().toBool() ? 1 : 0;
#else
    return -1;
#endif
}

// A level's mark: a round sign in the level's colours
class Mark : public QWidget
{
public:
    explicit Mark(const QString &level, QWidget *parent = nullptr) : QWidget(parent), level(level) { setFixedSize(20, 20); }
    void setLevel(const QString &l)
    {
        level = l;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QColor back = l.offBack, fore = l.link;
        QString sign = QStringLiteral("i");
        if (level == "ok") {
            back = l.okBack;
            fore = l.okText;
            sign = QStringLiteral("✓");
        } else if (level == "warn") {
            back = l.waitBack;
            fore = l.waitText;
            sign = QStringLiteral("!");
        } else if (level == "stop" || level == "bad") {
            back = l.badBack;
            fore = l.badText;
            sign = QStringLiteral("✕");
        } else if (level == "run") {
            sign = QStringLiteral("…");
        } else if (level == "wait") {
            sign = QString();
        }
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(back);
        p.drawEllipse(rect().adjusted(1, 1, -1, -1));
        QFont f = font();
        f.setBold(true);
        f.setPixelSize(11);
        p.setFont(f);
        p.setPen(fore);
        p.drawText(rect(), Qt::AlignCenter, sign);
    }

private:
    QString level;
};

// The five steps along the top: done ones ticked, the one at in the accent colour
class StepBar : public QWidget
{
public:
    QStringList names;
    int at = 0;
    explicit StepBar(const QStringList &names) : names(names) { setFixedHeight(40); }
    QSize sizeHint() const override { return QSize(720, 40); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const shell::Look l = shell::look();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        int x = 22;
        for (int i = 0; i < names.size(); i++) {
            const QRect c(x, 9, 22, 22);
            QColor back = Qt::transparent, fore = l.softer, edge = l.line;
            if (i < at) {
                back = l.okBack;
                fore = l.okText;
                edge = l.okBack;
            } else if (i == at) {
                back = l.mark;
                fore = QColor(0x08, 0x11, 0x1c);
                edge = l.mark;
            }
            p.setPen(QPen(edge, 1));
            p.setBrush(back);
            p.drawEllipse(c);
            QFont f = font();
            f.setBold(true);
            p.setFont(f);
            p.setPen(fore);
            p.drawText(c, Qt::AlignCenter, i < at ? QStringLiteral("✓") : QString::number(i + 1));
            f.setBold(false);
            p.setFont(f);
            p.setPen(i == at ? l.text : i < at ? l.soft : l.softer);
            const int w = p.fontMetrics().horizontalAdvance(names[i]);
            p.drawText(QRect(x + 30, 9, w + 4, 22), Qt::AlignVCenter | Qt::AlignLeft, names[i]);
            x += 30 + w + 12;
            if (i < names.size() - 1) {
                p.setPen(QPen(l.line, 1));
                p.drawLine(x, 20, x + 30, 20);
                x += 42;
            }
        }
    }
};

// A model's card in step 2: clicked to pick it
class Card : public QFrame
{
public:
    std::function<void()> clicked;
    explicit Card(QWidget *parent = nullptr) : QFrame(parent)
    {
        setCursor(Qt::PointingHandCursor);
        setMinimumHeight(118);
        setFrameShape(QFrame::NoFrame);
    }
    void setPicked(bool on)
    {
        picked = on;
        restyle();
    }
    void restyle()
    {
        const shell::Look l = shell::look();
        setStyleSheet(QStringLiteral("QFrame#card { border: 1px solid %1; border-radius: 8px; background: %2; }")
                          .arg((picked ? l.mark : l.line).name(), (picked ? l.picked : l.card).name()));
    }

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && clicked)
            clicked();
    }

private:
    bool picked = false;
};

inline QLabel *wrapped(const QString &text = QString())
{
    auto *l = new QLabel(text);
    l->setWordWrap(true);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    l->setTextFormat(Qt::RichText);
    return l;
}

inline QLabel *heading(const QString &text = QString())
{
    auto *l = new QLabel(text);
    QFont f = l->font();
    f.setPointSizeF(f.pointSizeF() * 1.45);
    f.setBold(true);
    l->setFont(f);
    l->setWordWrap(true);
    return l;
}

// A box of words in a level's colours (a note under the checks, the needs of a model)
inline void tint(QLabel *box, const QString &level)
{
    const shell::Look l = shell::look();
    QColor back = l.okBack, fore = l.okText;
    if (level == "warn") {
        back = l.waitBack;
        fore = l.waitText;
    } else if (level == "stop") {
        back = l.badBack;
        fore = l.badText;
    } else if (level == "info") {
        back = l.offBack;
        fore = l.text;
    }
    box->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border-radius: 6px; padding: 8px 10px; }").arg(back.name(), fore.name()));
}

class Page : public QWidget
{
public:
    // what the launcher does for the page
    std::function<void(bool)> onActive;     // the wizard is in front (true) or left (false)
    std::function<void()> onNewPrinter, onFromSnapshot;
    // openWindow: the printer's own window; startPrinter: switch it on (its window opens); selectPrinter: mark it in the list
    std::function<void(const QString &)> openWindow, startPrinter, selectPrinter, exportReport;

    Page()
    {
        names = {tr("This computer"), tr("The printer"), tr("Its firmware"), tr("Make it ready"), tr("Done")};
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        outer = new QStackedWidget;
        v->addWidget(outer);
        buildWelcome();
        buildSteps();
        const QString f = qEnvironmentVariable("SCRIBBLER_WIZARD_FIXTURE");
        if (!f.isEmpty()) {
            QFile file(f);
            if (file.open(QIODevice::ReadOnly))
                fixture = QJsonDocument::fromJson(file.readAll()).object();
        }
    }

    ~Page() override
    {
        // a golden printer being made goes on by itself: only our end of its output is let go
        if (make && make->state() != QProcess::NotRunning) {
            make->disconnect();
            make->setParent(nullptr);
        }
        if (timingRun) {
            timingRun->disconnect();
            timingRun->kill();
            timingRun->waitForFinished(1000);
        }
    }

    bool active() const { return outer->currentIndex() == 1; }

    // The welcome page (no printers yet), the wizard left as it is behind it
    void showWelcome()
    {
        outer->setCurrentIndex(0);
        if (onActive)
            onActive(false);
    }

    // From the File menu: at step 1 (step 2 when this computer was checked in the last 30 days),
    // or only step 1 (checkOnly)
    void begin(bool checkOnly = false)
    {
        onlyCheck = checkOnly;
        outer->setCurrentIndex(1);
        if (onActive)
            onActive(true);
        if (making())
            return goTo(3);
        const QJsonObject kept = ask("kept")["result"].toObject();
        const double when = kept["when"].toDouble();
        const bool recent = !checkOnly && when > 0 && QDateTime::currentSecsSinceEpoch() - qint64(when) < 30 * 24 * 3600 && kept["exit"].toInt() < 2;
        if (recent) {
            hostResult = kept;
            drawChecks();
            goTo(1);
        } else {
            goTo(0);
        }
    }

    // For the pictures of the self-test: "SCENE STATE" from the fixture (SCRIBBLER_WIZARD_FIXTURE)
    void play(const QString &scene, const QString &state)
    {
        outer->setCurrentIndex(scene == "welcome" ? 0 : 1);
        if (scene == "host") {
            hostResult = fixture["doctor"].toObject();
            if (state == "measure") {
                timingBusy = true;
                timingClock.start();
            }
            drawChecks();
            showStep(0);
        } else if (scene == "pick") {
            offers = fixture["offers"].toObject()["models"].toArray();
            untested->setChecked(state == "untested");
            drawCards();
            pickModel(fixture["pick"].toString("k1c"));
            showStep(1);
        } else if (scene == "fw") {
            offers = fixture["offers"].toObject()["models"].toArray();
            picked = fixture["pick"].toString("k1c");
            plan = fixture["plan"].toObject();
            fwState = state;
            if (state == "fetch")
                for (const auto &e : fixture["fetch"].toArray())
                    fetchEvent(e.toObject());
            if (state == "failed")
                fwError = fixture["fetch_error"].toString();
            drawPlan();
            showStep(2);
        } else if (scene == "ready") {
            offers = fixture["offers"].toObject()["models"].toArray();
            picked = fixture["pick"].toString("k1c");
            if (state == "choose") {
                readyStack->setCurrentIndex(0);
                fillChoices();
            } else {
                beginRun(offerOf(picked)["recipe"].toObject());
                for (const auto &e : fixture["golden"].toArray())
                    goldenEvent(e.toObject());
                if (state == "failed")
                    goldenEvent(QJsonObject{{"kind", "failed"}, {"error", fixture["golden_error"].toString()}});
            }
            showStep(3);
        } else if (scene == "done") {
            offers = fixture["offers"].toObject()["models"].toArray();
            picked = fixture["pick"].toString("k1c");
            const QJsonObject r = offerOf(picked)["recipe"].toObject();
            madeId = QStringLiteral("my-k1c");
            madeName = tr("My %1").arg(offerOf(picked)["name"].toString());
            madeSnapshot = r["snapshot"].toString();
            madeMeta = fixture["snapshot"].toObject();
            drawDone();
            showStep(4);
        }
    }

private:
    QStringList names;
    QJsonObject fixture;
    QStackedWidget *outer = nullptr, *pages = nullptr, *readyStack = nullptr;
    StepBar *bar = nullptr;
    QPushButton *back = nullptr, *next = nullptr, *closeButton = nullptr;
    QWidget *extrasBox = nullptr;
    QHBoxLayout *extras = nullptr;
    int at = 0;
    bool onlyCheck = false;
    // step 1
    QJsonObject hostResult;
    QLabel *hostTitle = nullptr, *hostNote = nullptr;
    QWidget *checksBox = nullptr;
    QGridLayout *checksGrid = nullptr;
    QProcess *timingRun = nullptr;
    bool timingBusy = false, hostAsked = false;
    QElapsedTimer timingClock;
    QString graphicsSaid;
    int notifySaid = -1;
    // step 2
    QJsonArray offers;
    QString picked;
    QLineEdit *findModel = nullptr;
    QCheckBox *untested = nullptr;
    QGridLayout *cardsGrid = nullptr;
    QWidget *cardsBox = nullptr;
    QList<QPair<QString, Card *>> cards;
    QLabel *needNote = nullptr, *pickHint = nullptr;
    int needExit = 0;
    // step 3
    QJsonObject plan;
    QString fwState, fwError;
    QLabel *fwTitle = nullptr, *fwLead = nullptr, *fwNote = nullptr, *fwHint = nullptr;
    QWidget *filesBox = nullptr;
    QGridLayout *filesGrid = nullptr;
    QHash<QString, QJsonObject> fetchProgress;      // by file name: the last progress event
    bool fetching = false;
    // step 4
    QLabel *readyTitle = nullptr, *readyLead = nullptr, *speedNote = nullptr;
    QRadioButton *goldenChoice = nullptr, *plainChoice = nullptr;
    QLabel *goldenWords = nullptr, *plainWords = nullptr;
    QComboBox *chipsChoice = nullptr;
    QCheckBox *speedups = nullptr, *developer = nullptr, *thenMake = nullptr;
    QLineEdit *nameEdit = nullptr;
    QLabel *runTitle = nullptr, *runHint = nullptr, *runError = nullptr;
    QProgressBar *runBar = nullptr;
    QTreeWidget *stepList = nullptr;
    QPlainTextEdit *logTail = nullptr;
    QWidget *screenBox = nullptr;
    ScreenView *screen = nullptr;
    QLabel *screenWait = nullptr;
    QProcess *make = nullptr;
    QString runRecipe, runSnapshot, printerId, runState, makeStderr, runLog;
    double runExpected = 0;
    QElapsedTimer runClock;
    QTimer *runTick = nullptr;
    bool plainRun = false;
    // step 5
    QString madeId, madeName, madeSnapshot;
    QJsonObject madeMeta;
    QLabel *doneTitle = nullptr, *doneLead = nullptr;
    QWidget *doneCards = nullptr;
    QHBoxLayout *doneCardsRow = nullptr;

    bool making() const { return (make && make->state() != QProcess::NotRunning) || runState == "plain" || runState == "making"; }

    // the core, or the fixture's answer for the pictures
    QJsonObject ask(const QString &what, const QJsonObject &op = QJsonObject())
    {
        if (!fixture.isEmpty())
            return what == "kept" ? QJsonObject() : fixture[what].toObject();
        QJsonObject o = op;
        if (what == "kept")
            o["op"] = "kept";
        const QByteArray j = QJsonDocument(o).toJson(QJsonDocument::Compact);
        if (what == "offers")
            return take(nvm_wizard_json("{\"op\":\"offers\"}"));
        return take(nvm_doctor_json(j.constData()));
    }

    QJsonObject offerOf(const QString &id) const
    {
        for (const auto &v : offers)
            if (v.toObject()["id"].toString() == id)
                return v.toObject();
        return QJsonObject();
    }

    QWidget *scrolled(QWidget *inner)
    {
        auto *s = new QScrollArea;
        s->setWidgetResizable(true);
        s->setFrameShape(QFrame::NoFrame);
        s->setWidget(inner);
        return s;
    }

    // ---- the welcome page

    void buildWelcome()
    {
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(46, 40, 46, 30);
        v->setSpacing(16);
        v->addWidget(heading(tr("Welcome to scribbler")));
        v->addWidget(wrapped(tr("scribbler runs a 3D printer's own software - the maker's Linux system, Klipper, the screen - on emulated boards and chips, so you can try it without the printer. "
                                "No maker's firmware comes with scribbler: it is fetched from the maker when you make a printer, or taken from a file you have.")));
        auto *card = new QFrame;
        card->setObjectName("card");
        const shell::Look l = shell::look();
        card->setStyleSheet(QStringLiteral("QFrame#card { border: 1px solid %1; border-radius: 10px; background: %2; }").arg(l.line.name(), l.card.name()));
        auto *cv = new QVBoxLayout(card);
        cv->setContentsMargins(16, 14, 16, 14);
        auto *ct = new QLabel(tr("The quickest way to a first printer"));
        ct->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        cv->addWidget(ct);
        cv->addWidget(wrapped(tr("1. Check this computer (a minute) · 2. Pick a printer · 3. Fetch its firmware from the maker · 4. Take it through its first start and self-check once, by a recipe, "
                                 "and keep that as a <b>golden printer</b>: every printer made from it afterwards is ready in seconds.")));
        auto *row = new QHBoxLayout;
        auto *go = new QPushButton(tr("Set up a printer, step by step"));
        go->setDefault(true);
        go->setStyleSheet(QStringLiteral("QPushButton { background: %1; color: white; border: 0; border-radius: 8px; padding: 9px 18px; font-weight: 600; }").arg(l.accent.name()));
        connect(go, &QPushButton::clicked, this, [this] { begin(); });
        auto *byHand = new QPushButton(tr("Make one by hand (New…)"));
        connect(byHand, &QPushButton::clicked, this, [this] { if (onNewPrinter) onNewPrinter(); });
        auto *fromSnap = new QPushButton(tr("From a snapshot…"));
        connect(fromSnap, &QPushButton::clicked, this, [this] { if (onFromSnapshot) onFromSnapshot(); });
        row->addWidget(go);
        row->addWidget(byHand);
        row->addWidget(fromSnap);
        row->addStretch(1);
        cv->addLayout(row);
        v->addWidget(card);
        auto *hint = wrapped(tr("Shown while there are no printers; later in the File menu."));
        hint->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        v->addWidget(hint);
        v->addStretch(1);
        outer->addWidget(scrolled(w));
    }

    // ---- the steps' frame

    void buildSteps()
    {
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(0);
        auto *head = new QHBoxLayout;
        head->setContentsMargins(16, 12, 16, 8);
        auto *title = new QLabel(tr("Set up a printer"));
        QFont f = title->font();
        f.setPointSizeF(f.pointSizeF() * 1.3);
        f.setBold(true);
        title->setFont(f);
        head->addWidget(title);
        head->addStretch(1);
        closeButton = new QPushButton(tr("Close (keep what is done)"));
        closeButton->setToolTip(tr("A fetched file stays, a golden printer being made goes on (it shows in the list)"));
        connect(closeButton, &QPushButton::clicked, this, [this] { showWelcome(); });
        head->addWidget(closeButton);
        v->addLayout(head);
        bar = new StepBar(names);
        v->addWidget(bar);
        auto *line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        line->setFrameShadow(QFrame::Plain);
        v->addWidget(line);
        pages = new QStackedWidget;
        pages->addWidget(scrolled(buildHost()));
        pages->addWidget(scrolled(buildPick()));
        pages->addWidget(scrolled(buildFirmware()));
        pages->addWidget(buildReady());
        pages->addWidget(scrolled(buildDone()));
        v->addWidget(pages, 1);
        auto *line2 = new QFrame;
        line2->setFrameShape(QFrame::HLine);
        line2->setFrameShadow(QFrame::Plain);
        v->addWidget(line2);
        auto *foot = new QHBoxLayout;
        foot->setContentsMargins(16, 8, 16, 10);
        back = new QPushButton(tr("Back"));
        connect(back, &QPushButton::clicked, this, [this] { goTo(qMax(0, at - 1)); });
        foot->addWidget(back);
        extrasBox = new QWidget;
        extras = new QHBoxLayout(extrasBox);
        extras->setContentsMargins(0, 0, 0, 0);
        foot->addWidget(extrasBox);
        foot->addStretch(1);
        next = new QPushButton(tr("Next"));
        next->setDefault(true);
        connect(next, &QPushButton::clicked, this, [this] { forward(); });
        foot->addWidget(next);
        v->addLayout(foot);
        outer->addWidget(w);
    }

    void clearExtras()
    {
        while (QLayoutItem *it = extras->takeAt(0)) {
            delete it->widget();
            delete it;
        }
    }

    QPushButton *extra(const QString &text, std::function<void()> f)
    {
        auto *b = new QPushButton(text);
        connect(b, &QPushButton::clicked, this, f);
        extras->addWidget(b);
        return b;
    }

    void showStep(int i)
    {
        at = i;
        bar->at = i;
        bar->update();
        pages->setCurrentIndex(i);
        foot();
    }

    void goTo(int i)
    {
        showStep(i);
        if (i == 0 && !hostAsked)
            checkHost();
        else if (i == 1 && offers.isEmpty())
            loadOffers();
        else if (i == 2)
            loadPlan();
        else if (i == 3 && !making() && runState != "failed")
            fillChoices();
    }

    void forward()
    {
        if (at == 0) {
            if (onlyCheck)
                return showWelcome();
            goTo(1);
        } else if (at == 1) {
            const QJsonObject m = offerOf(picked);
            if (m["source_needed"].isArray()) {      // (a Creator 5 from its owner's eMMC: the New dialog takes it)
                if (onNewPrinter)
                    onNewPrinter();
                return;
            }
            goTo(2);
        } else if (at == 2) {
            goTo(3);
        } else if (at == 3) {
            if (readyStack->currentIndex() == 0)
                startMaking();
        } else if (at == 4) {
            if (startPrinter && !madeId.isEmpty())
                startPrinter(madeId);       // (its window opens when it runs)
        }
    }

    // the footer as the step and its state have it
    void foot()
    {
        clearExtras();
        back->setVisible(at > 0 && at < 4 && !making() && runState != "failed");
        next->setVisible(true);
        next->setEnabled(true);
        if (at == 0) {
            back->setVisible(false);
            next->setText(onlyCheck ? tr("Done") : timingBusy ? tr("Next (the timing goes on)") : tr("Next"));
            next->setEnabled(hostResult.contains("checks") && !(hostResult["exit"].toInt() == 2 && !onlyCheck && stops() > 0));
            extra(tr("Copy the results"), [this] { copyResults(); });
            extra(tr("Check again"), [this] { checkHost(); });
        } else if (at == 1) {
            const QJsonObject m = offerOf(picked);
            next->setText(m["source_needed"].isArray() ? tr("Make it in New…") : tr("Next"));
            next->setEnabled(!picked.isEmpty() && needExit < 2);
        } else if (at == 2) {
            next->setText(fwState == "fetch" ? tr("Next (when fetched)") : fwState == "supply" ? tr("Next (when the file is there)") : tr("Next"));
            next->setEnabled(fwState == "here");
            if (fwState == "fetch")
                extra(tr("Cancel the download"), [] { nvm_cancel(); });
        } else if (at == 3) {
            if (readyStack->currentIndex() == 0) {
                next->setText(tr("Make it"));
                next->setEnabled(goldenChoice->isChecked() || !nameEdit->text().trimmed().isEmpty());
            } else if (runState == "failed") {
                next->setVisible(false);
                if (!printerId.isEmpty()) {
                    extra(tr("Open the printer"), [this] { if (selectPrinter) selectPrinter(printerId); });
                    extra(tr("Export a report…"), [this] { if (exportReport) exportReport(printerId); });
                }
                extra(tr("Recipe log"), [this] { openLog(); });
                auto *again = extra(tr("Run it again from the start"), [this] { runState.clear(); readyStack->setCurrentIndex(0); fillChoices(); foot(); });
                again->setDefault(true);
            } else {
                next->setVisible(false);
                if (!printerId.isEmpty())
                    extra(tr("Open its window"), [this] { if (openWindow) openWindow(printerId); });
                if (make && make->state() != QProcess::NotRunning)
                    extra(tr("Stop"), [this] { stopMaking(); });
                if (runState == "plain")
                    extra(tr("Cancel"), [] { nvm_cancel(); });
                auto *hint = new QLabel(tr("You can close the wizard: the job goes on and shows in the list."));
                hint->setStyleSheet(QStringLiteral("color: %1;").arg(shell::look().softer.name()));
                extras->addWidget(hint);
            }
        } else if (at == 4) {
            next->setText(tr("Start %1").arg(madeName));
            next->setVisible(!madeId.isEmpty());
            extra(tr("Set up another printer"), [this] {
                picked.clear();
                madeId.clear();
                runState.clear();
                readyStack->setCurrentIndex(0);
                offers = QJsonArray();
                goTo(1);
            });
        }
    }

    // ---- step 1: this computer

    QWidget *buildHost()
    {
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(24, 18, 24, 18);
        v->setSpacing(12);
        hostTitle = heading(tr("Checking this computer…"));
        v->addWidget(hostTitle);
        v->addWidget(wrapped(tr("Each check says what it found and why it matters. Nothing is changed on this computer: where something would help, the wizard says what to do.")));
        checksBox = new QFrame;
        checksBox->setObjectName("checks");
        const shell::Look l = shell::look();
        checksBox->setStyleSheet(QStringLiteral("QFrame#checks { border: 1px solid %1; border-radius: 8px; }").arg(l.line.name()));
        checksGrid = new QGridLayout(checksBox);
        checksGrid->setContentsMargins(12, 8, 12, 8);
        checksGrid->setHorizontalSpacing(12);
        checksGrid->setVerticalSpacing(10);
        checksGrid->setColumnStretch(2, 1);
        v->addWidget(checksBox);
        hostNote = wrapped();
        hostNote->hide();
        v->addWidget(hostNote);
        v->addStretch(1);
        return w;
    }

    int stops() const
    {
        int n = 0;
        for (const auto &c : hostResult["checks"].toArray())
            n += c.toObject()["level"].toString() == "stop";
        return n;
    }

    void checkHost()
    {
        hostAsked = true;
        hostTitle->setText(tr("Checking this computer…"));
        if (graphicsSaid.isNull()) {
            graphicsSaid = openGlVersion();
            if (graphicsSaid.isNull())
                graphicsSaid = QStringLiteral("");
            notifySaid = notificationsAnswer();
        }
        QJsonObject op{{"op", "check"}, {"quick", true}, {"graphics", graphicsSaid}};
        if (notifySaid >= 0)
            op["notifications"] = notifySaid == 1;
        if (!fixture.isEmpty()) {
            hostResult = fixture["doctor"].toObject();
            drawChecks();
            return;
        }
        const QByteArray j = QJsonDocument(op).toJson(QJsonDocument::Compact);
        async(this, [j] { return take(nvm_doctor_json(j.constData())); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool()) {
                hostTitle->setText(tr("The checks did not run: %1").arg(r["error"].toString()));
                return;
            }
            hostResult = r;
            drawChecks();
            measureTiming();
        });
    }

    // the timing test as a printer is started: `scribbler timing --emulators`, a program of its own (timing.h)
    void measureTiming()
    {
        if (timingBusy)
            return;
        const QString tool = timingTool();
        timingBusy = true;
        timingClock.start();
        drawChecks();
        auto *tick = new QTimer(this);
        connect(tick, &QTimer::timeout, this, [this, tick] {
            if (!timingBusy)
                return tick->deleteLater();
            drawChecks();
        });
        tick->start(1000);
        auto judge = [this](const QString &table) {
            const QByteArray j = QJsonDocument(QJsonObject{{"op", "timing"}, {"emulators", true}, {"table", table}}).toJson(QJsonDocument::Compact);
            async(this, [j] { return take(nvm_doctor_json(j.constData())); }, [this](const QJsonObject &r) {
                timingBusy = false;
                QJsonArray checks = hostResult["checks"].toArray();
                for (qsizetype i = 0; i < checks.size(); i++)
                    if (checks[i].toObject()["id"].toString() == "timing")
                        checks[i] = r["check"].toObject();
                hostResult["checks"] = checks;
                hostResult["timing_table"] = r["timing_table"];
                drawChecks();
            });
        };
        if (tool.isEmpty())
            return judge(QString());        // (measured in this program instead)
        timingRun = new QProcess(this);
        timingRun->setProcessChannelMode(QProcess::MergedChannels);
        connect(timingRun, &QProcess::finished, this, [this, judge](int, QProcess::ExitStatus) {
            const QString table = QString::fromUtf8(timingRun->readAll());
            timingRun->deleteLater();
            timingRun = nullptr;
            judge(table);
        });
        connect(timingRun, &QProcess::errorOccurred, this, [this, judge](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) {
                timingRun->deleteLater();
                timingRun = nullptr;
                judge(QString());
            }
        });
        timingRun->start(tool, {QStringLiteral("timing"), QStringLiteral("--emulators")});
    }

    void drawChecks()
    {
        while (QLayoutItem *it = checksGrid->takeAt(0)) {
            delete it->widget();
            delete it;
        }
        const shell::Look l = shell::look();
        int row = 0, warns = 0;
        for (const auto &cv : hostResult["checks"].toArray()) {
            const QJsonObject c = cv.toObject();
            QString level = c["level"].toString();
            QString says = c["says"].toString().toHtmlEscaped(), detail = c["detail"].toString().toHtmlEscaped();
            const bool measuring = c["id"].toString() == "timing" && timingBusy;
            if (measuring) {
                level = QStringLiteral("run");
                says = tr("Measuring how exactly this computer's waits end and how two chips keep time at rest… %1 of about 15 s").arg(timingClock.isValid() ? timingClock.elapsed() / 1000 : 0);
                detail = tr("The same test as scribbler timing --emulators; it goes on while you do.");
            }
            warns += level == "warn" || level == "stop";
            checksGrid->addWidget(new Mark(level), row, 0, Qt::AlignTop);
            auto *what = new QLabel(c["what"].toString());
            QFont bf = what->font();
            bf.setBold(true);
            what->setFont(bf);
            what->setMinimumWidth(150);
            checksGrid->addWidget(what, row, 1, Qt::AlignTop);
            auto *text = wrapped(QStringLiteral("%1<br><span style=\"color:%2; font-size:small\">%3</span>").arg(says, l.softer.name(), detail));
            checksGrid->addWidget(text, row, 2);
            const QString act = c["action"].toString();
            if (act == "measure" && !timingBusy) {
                auto *b = new QPushButton(tr("Measure again"));
                connect(b, &QPushButton::clicked, this, [this] { measureTiming(); });
                checksGrid->addWidget(b, row, 3, Qt::AlignTop);
            } else if (act == "copy-path") {
                auto *b = new QPushButton(tr("Copy the folder's path"));
                const QString path = hostResult["facts"].toObject()["work"].toString();
                connect(b, &QPushButton::clicked, this, [path] { QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path)); });
                checksGrid->addWidget(b, row, 3, Qt::AlignTop);
            } else if (act == "choose-folder") {
                auto *b = new QPushButton(tr("Open the folder"));
                const QString path = hostResult["facts"].toObject()["work"].toString();
                connect(b, &QPushButton::clicked, this, [path] { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); });
                checksGrid->addWidget(b, row, 3, Qt::AlignTop);
            }
            row++;
        }
        const int exit = hostResult["exit"].toInt();
        if (!hostResult.contains("checks"))
            hostTitle->setText(tr("Checking this computer…"));
        else if (exit == 2)
            hostTitle->setText(tr("Something on this computer stops a printer"));
        else if (warns)
            hostTitle->setText(warns == 1 ? tr("This computer can run printers, with one thing to look at") : tr("This computer can run printers, with %1 things to look at").arg(warns));
        else
            hostTitle->setText(tr("This computer is ready"));
        hostNote->setVisible(warns > 0);
        if (exit == 2) {
            hostNote->setText(tr("A line marked with a cross stops a printer from being made or started: see what it says."));
            tint(hostNote, "stop");
        } else {
            hostNote->setText(tr("You can go on: the warnings make printers slower or stop a later step; they do not stop the wizard. The disk is looked at again when a printer is picked."));
            tint(hostNote, "warn");
        }
        if (at == 0)
            foot();
    }

    void copyResults()
    {
        const QByteArray j = QJsonDocument(QJsonObject{{"op", "text"}, {"result", hostResult}}).toJson(QJsonDocument::Compact);
        QString text = take(nvm_doctor_json(j.constData()))["text"].toString();
        if (!hostResult["timing_table"].toString().isEmpty())
            text += "\n" + hostResult["timing_table"].toString();
        QGuiApplication::clipboard()->setText(withoutHome(text));
    }

    // ---- step 2: the printer

    QWidget *buildPick()
    {
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(24, 18, 24, 18);
        v->setSpacing(12);
        v->addWidget(heading(tr("Which printer?")));
        v->addWidget(wrapped(tr("Those marked \"works\" have been seen to start, home, level and print here. Firmware from the maker is fetched for you; for some printers the maker publishes nothing to download, and you give the file.")));
        auto *row = new QHBoxLayout;
        findModel = new QLineEdit;
        findModel->setPlaceholderText(tr("Find a model"));
        findModel->setClearButtonEnabled(true);
        findModel->setMaximumWidth(280);
        connect(findModel, &QLineEdit::textChanged, this, [this] { drawCards(); });
        row->addWidget(findModel);
        untested = new QCheckBox(tr("Show untested printers"));
        connect(untested, &QCheckBox::toggled, this, [this] { drawCards(); });
        row->addWidget(untested);
        pickHint = new QLabel;
        pickHint->setStyleSheet(QStringLiteral("color: %1;").arg(shell::look().softer.name()));
        row->addWidget(pickHint);
        row->addStretch(1);
        v->addLayout(row);
        cardsBox = new QWidget;
        cardsGrid = new QGridLayout(cardsBox);
        cardsGrid->setContentsMargins(0, 0, 0, 0);
        cardsGrid->setSpacing(10);
        for (int c = 0; c < 3; c++)
            cardsGrid->setColumnStretch(c, 1);
        v->addWidget(cardsBox);
        needNote = wrapped();
        needNote->hide();
        v->addWidget(needNote);
        v->addStretch(1);
        return w;
    }

    void loadOffers()
    {
        if (!fixture.isEmpty()) {
            offers = fixture["offers"].toObject()["models"].toArray();
            return drawCards();
        }
        async(this, [] { return take(nvm_wizard_json("{\"op\":\"offers\"}")); }, [this](const QJsonObject &r) {
            offers = r["models"].toArray();
            drawCards();
        });
    }

    QString firmwareWords(const QJsonObject &m) const
    {
        if (m["source_needed"].isArray())
            return tr("<b>You supply it</b>: a copy of a real printer's eMMC (made in New…)");
        if (m["firmware_at_hand"].toBool())
            return tr("Firmware at hand");
        if (m["can_fetch"].toBool())
            return m["maker"].toString().isEmpty() ? tr("Fetched from the project's releases") : tr("Firmware fetched from %1").arg(m["maker"].toString());
        return tr("<b>You supply it</b>: %1").arg(m["where"].toString().section(". ", 0, 0).toHtmlEscaped());
    }

    QString recipeWords(const QJsonObject &m) const
    {
        const QJsonObject r = m["recipe"].toObject();
        if (r.isEmpty())
            return tr("No recipe yet: it starts at its first-start pages");
        QString t = tr("Golden: %1").arg(r["snapshot"].toString());
        if (r["time_s"].isDouble())
            t += tr(", about %1").arg(duration(r["time_s"].toDouble()));
        if (r["made"].toBool())
            t += tr(" (made)");
        return t;
    }

    void drawCards()
    {
        while (QLayoutItem *it = cardsGrid->takeAt(0)) {
            delete it->widget();
            delete it;
        }
        cards.clear();
        const shell::Look l = shell::look();
        const QString want = findModel->text().trimmed();
        int n = 0, works = 0;
        for (const auto &mv : offers) {
            const QJsonObject m = mv.toObject();
            const QString state = m["state"].toString();
            works += state == "works";
            if (state != "works" && !untested->isChecked())
                continue;
            if (!want.isEmpty() && !m["name"].toString().contains(want, Qt::CaseInsensitive) && !m["maker"].toString().contains(want, Qt::CaseInsensitive))
                continue;
            auto *card = new Card;
            card->setObjectName("card");
            auto *cv = new QVBoxLayout(card);
            cv->setContentsMargins(12, 10, 12, 10);
            cv->setSpacing(4);
            const bool supply = m["source_needed"].isArray() || (!m["can_fetch"].toBool() && !m["firmware_at_hand"].toBool());
            const QString tag = state == "works" ? (supply ? tr("your file") : tr("works")) : tr("untested");
            const QColor tb = state != "works" ? l.offBack : supply ? l.waitBack : l.okBack, tf = state != "works" ? l.soft : supply ? l.waitText : l.okText;
            auto *name = new QLabel(QStringLiteral("<b>%1</b> &nbsp;<span style=\"background:%2; color:%3;\">&nbsp;%4&nbsp;</span>")
                                        .arg(m["name"].toString().toHtmlEscaped(), tb.name(), tf.name(), tag));
            cv->addWidget(name);
            const QJsonObject b = m["board"].toObject();
            auto *maker = new QLabel(QStringList{m["maker"].toString(), b["soc"].toString()}.filter(QRegularExpression(".")).join(QStringLiteral(" · ")));
            maker->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
            cv->addWidget(maker);
            cv->addWidget(wrapped(firmwareWords(m)));
            auto *rw = wrapped(recipeWords(m));
            rw->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
            cv->addWidget(rw);
            cv->addStretch(1);
            for (QLabel *lab : card->findChildren<QLabel *>())
                lab->setAttribute(Qt::WA_TransparentForMouseEvents);
            const QString id = m["id"].toString();
            card->clicked = [this, id] { pickModel(id); };
            card->setPicked(id == picked);
            cardsGrid->addWidget(card, n / 3, n % 3);
            cards << qMakePair(id, card);
            n++;
        }
        pickHint->setText(untested->isChecked() ? tr("Sorted by maker; all shown.") : tr("The %1 that work are shown.").arg(works));
    }

    void pickModel(const QString &id)
    {
        picked = id;
        for (auto &c : cards)
            c.second->setPicked(c.first == id);
        const QJsonObject m = offerOf(id);
        needExit = 0;
        needNote->show();
        needNote->setText(tr("Looking at what a %1 needs…").arg(m["name"].toString()));
        tint(needNote, "info");
        foot();
        auto said = [this, m](const QJsonObject &r) {
            const QJsonObject n = r["needs"].toObject();
            needExit = r["exit"].toInt();
            if (!m["needs"].isObject() && needExit < 2) {      // (an untested model: nothing measured or estimated)
                needNote->setText(tr("What a %1 needs is not known yet.").arg(m["name"].toString()));
                tint(needNote, "info");
                return foot();
            }
            QString disk;
            for (const auto &c : r["checks"].toArray())
                if (c.toObject()["id"].toString() == "disk")
                    disk = c.toObject()["says"].toString();
            const QString needs = tr("%1: needs about %2 GB of disk with its golden printer, %3 GB of memory and %4 cores while it runs")
                                      .arg(m["name"].toString())
                                      .arg(n["disk_gb"].toDouble(), 0, 'f', 0)
                                      .arg(n["mem_gb"].toDouble(), 0, 'f', 1)
                                      .arg(n["cores"].toDouble(), 0, 'f', 1);
            if (needExit == 2) {
                needNote->setText(needs + tr(". There is too little room: %1. Free some space, or keep the printers elsewhere (SCRIBBLER_WORK).").arg(disk));
                tint(needNote, "stop");
            } else {
                needNote->setText(needs + tr(". This computer has room."));
                tint(needNote, "ok");
            }
            if (n["estimate"].toBool())
                needNote->setText(needNote->text() + tr(" (Estimates.)"));
            foot();
        };
        if (!fixture.isEmpty())
            return said(fixture["doctor_model"].toObject());
        const QByteArray j = QJsonDocument(QJsonObject{{"op", "check"}, {"quick", true}, {"offline", true}, {"model", id}}).toJson(QJsonDocument::Compact);
        async(this, [j] { return take(nvm_doctor_json(j.constData())); }, [this, id, said](const QJsonObject &r) {
            if (id == picked)
                said(r);
        });
    }

    // ---- step 3: its firmware

    QWidget *buildFirmware()
    {
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(24, 18, 24, 18);
        v->setSpacing(12);
        fwTitle = heading();
        v->addWidget(fwTitle);
        fwLead = wrapped();
        v->addWidget(fwLead);
        filesBox = new QFrame;
        filesBox->setObjectName("checks");
        filesBox->setStyleSheet(QStringLiteral("QFrame#checks { border: 1px solid %1; border-radius: 8px; }").arg(shell::look().line.name()));
        filesGrid = new QGridLayout(filesBox);
        filesGrid->setContentsMargins(12, 8, 12, 8);
        filesGrid->setHorizontalSpacing(12);
        filesGrid->setVerticalSpacing(10);
        filesGrid->setColumnStretch(1, 1);
        v->addWidget(filesBox);
        fwNote = wrapped();
        fwNote->hide();
        v->addWidget(fwNote);
        fwHint = wrapped();
        fwHint->setStyleSheet(QStringLiteral("color: %1;").arg(shell::look().softer.name()));
        v->addWidget(fwHint);
        v->addStretch(1);
        return w;
    }

    QString modelName() const { return offerOf(picked)["name"].toString(); }

    void loadPlan()
    {
        if (fetching)
            return drawPlan();
        fwState = QStringLiteral("plan");
        fwError.clear();
        plan = QJsonObject();
        fwTitle->setText(tr("The %1's firmware").arg(modelName()));
        fwLead->setText(tr("Looking at what is needed…"));
        drawPlan();
        if (!fixture.isEmpty()) {
            plan = fixture["plan"].toObject();
            return planned();
        }
        const QByteArray m = picked.toUtf8();
        async(this, [m] { return take(nvm_fetch_json(m.constData(), "{\"op\":\"plan\",\"online\":true}", nullptr, nullptr)); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool()) {
                fwState = QStringLiteral("failed");
                fwError = r["error"].toString();
                return drawPlan();
            }
            plan = r;
            planned();
        });
    }

    // what the plan says: all here, a file to supply, or a fetch (started at once)
    void planned()
    {
        bool toFetch = false, supplied = false;
        for (const auto &f : plan["files"].toArray()) {
            const QJsonObject o = f.toObject();
            toFetch |= o["fetch"].toBool();
            supplied |= o["role"].toString() == "supplied" && o["at_hand"].isNull();
        }
        fwState = supplied ? QStringLiteral("supply") : toFetch ? QStringLiteral("fetch") : QStringLiteral("here");
        drawPlan();
        if (fwState == "fetch" && fixture.isEmpty())
            fetchNow();
    }

    static void fetchLine(const char *text, void *user)
    {
        auto *self = static_cast<Page *>(user);
        const QJsonObject o = QJsonDocument::fromJson(QByteArray(text)).object();
        QMetaObject::invokeMethod(self, [self, o] { self->fetchEvent(o); }, Qt::QueuedConnection);
    }

    void fetchEvent(const QJsonObject &e)
    {
        if (e["kind"].toString() == "progress")
            fetchProgress.insert(e["file"].toString(), e);
        else if (e["kind"].toString() == "line")
            fwHint->setText(e["text"].toString().toHtmlEscaped());
        if (at == 2)
            drawPlan();
    }

    void fetchNow()
    {
        fetching = true;
        fwState = QStringLiteral("fetch");
        fetchProgress.clear();
        drawPlan();
        const QByteArray m = picked.toUtf8();
        async(this, [this, m] { return take(nvm_fetch_json(m.constData(), "{\"op\":\"fetch\"}", &Page::fetchLine, this)); }, [this](const QJsonObject &r) {
            fetching = false;
            if (r["ok"].toBool())
                return loadPlan();
            fwState = r["error"].toString() == "cancelled" ? QStringLiteral("cancelled") : QStringLiteral("failed");
            fwError = r["error"].toString();
            drawPlan();
        });
    }

    void drawPlan()
    {
        while (QLayoutItem *it = filesGrid->takeAt(0)) {
            delete it->widget();
            delete it;
        }
        const shell::Look l = shell::look();
        const QString name = modelName();
        if (fwState == "fetch")
            fwTitle->setText(tr("Fetching the %1's firmware").arg(name));
        else if (fwState == "here")
            fwTitle->setText(tr("The %1's firmware is here").arg(name));
        else if (fwState == "supply")
            fwTitle->setText(tr("The %1's firmware: you supply it").arg(name));
        else
            fwTitle->setText(tr("The %1's firmware").arg(name));
        if (fwState == "supply")
            fwLead->setText(tr("The maker publishes no address this program may fetch it from: download it yourself and put it into the firmware folder. scribbler never shares or re-hosts a maker's files."));
        else if (fwState == "fetch")
            fwLead->setText(tr("From the maker, the version this program was tried with. Each file is kept only if it checks out; a download that is cut goes on from where it stopped."));
        else if (fwState == "here")
            fwLead->setText(tr("Everything a new %1 is made from is at hand.").arg(name));
        else
            fwLead->setText(plan.isEmpty() ? tr("Looking at what is needed…") : QString());
        int row = 0;
        for (const auto &fv : plan["files"].toArray()) {
            const QJsonObject f = fv.toObject();
            const QString file = f["file"].toString();
            const QJsonObject p = fetchProgress.value(file);
            QString level = f["at_hand"].isString() || f["role"].toString() == "adbd" ? QStringLiteral("ok") : QStringLiteral("info");
            if (!p.isEmpty())
                level = p["end"].toBool() ? QStringLiteral("ok") : QStringLiteral("run");
            if ((fwState == "failed" || fwState == "cancelled") && f["fetch"].toBool() && (p.isEmpty() || !p["end"].toBool()))
                level = QStringLiteral("stop");
            if (fwState == "supply" && f["role"].toString() == "supplied")
                level = QStringLiteral("warn");
            filesGrid->addWidget(new Mark(level), row, 0, Qt::AlignTop);
            auto *col = new QVBoxLayout;
            auto *fn = new QLabel(QStringLiteral("<b>%1</b>").arg(file.toHtmlEscaped()));
            fn->setTextInteractionFlags(Qt::TextSelectableByMouse);
            fn->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            col->addWidget(fn);
            QString from = f["from"].toString().toHtmlEscaped() + tr(" · checked by %1").arg(f["check"].toString().toHtmlEscaped());
            if (f["at_hand"].isString())
                from += tr(" · at hand: %1").arg(withoutHome(f["at_hand"].toString()).toHtmlEscaped());
            auto *fl = wrapped(QStringLiteral("<span style=\"color:%1\">%2</span>").arg(l.soft.name(), from));
            col->addWidget(fl);
            if (!p.isEmpty() && !p["end"].toBool()) {
                auto *pb = new QProgressBar;
                pb->setRange(0, 1000);
                pb->setTextVisible(false);
                pb->setMaximumHeight(8);
                const double total = p["total"].toDouble();
                pb->setValue(total > 0 ? int(1000 * p["done"].toDouble() / total) : 0);
                col->addWidget(pb);
            }
            filesGrid->addLayout(col, row, 1);
            QString size = f["size"].isDouble() ? megabytes(f["size"].toDouble()) : f["fetch"].toBool() ? tr("size told when fetched") : QString();
            if (f["role"].toString() == "adbd")
                size = tr("shipped");
            if (!p.isEmpty() && !p["end"].toBool()) {
                size = tr("%1 of %2").arg(megabytes(p["done"].toDouble()), megabytes(p["total"].toDouble()));
                if (p["rate"].toDouble() > 0)
                    size += QStringLiteral("<br>") + tr("%1/s").arg(megabytes(p["rate"].toDouble()));
                if (p["left_s"].isDouble())
                    size += tr(" · %1 left").arg(duration(p["left_s"].toDouble()));
                if (p["resumed_at"].isDouble())
                    size += QStringLiteral("<br>") + tr("gone on at %1").arg(megabytes(p["resumed_at"].toDouble()));
            } else if (f["fetch"].toBool() && fwState == "fetch" && p.isEmpty()) {
                size += QStringLiteral("<br>") + tr("waiting");
            }
            auto *sz = wrapped(size);
            sz->setAlignment(Qt::AlignRight | Qt::AlignTop);
            filesGrid->addWidget(sz, row, 2, Qt::AlignTop);
            row++;
        }
        filesBox->setVisible(row > 0);
        fwNote->hide();
        if (fwState == "supply") {
            fwNote->setText(tr("%1<br><br>Put the file into <b>%2</b>, then <i>Look again</i>.")
                                .arg(plan["where"].toString().toHtmlEscaped(), QDir::toNativeSeparators(plan["folder"].toString()).toHtmlEscaped()));
            tint(fwNote, "info");
            fwNote->show();
        } else if (fwState == "failed" || fwState == "cancelled") {
            QString link;
            for (const auto &fv : plan["files"].toArray())
                if (fv.toObject()["fetch"].toBool() && fv.toObject()["url"].isString())
                    link = fv.toObject()["url"].toString();
            fwNote->setText(fwState == "cancelled" ? tr("Stopped. What was fetched is kept: the next try goes on from there.")
                                                   : tr("%1<br><br>No internet here, or the maker's server did not answer? Try again when there is, or download the file on another computer "
                                                        "(the maker's own link below) and put it into %2.<br><span style=\"font-family:monospace\">%3</span>")
                                                         .arg(fwError.toHtmlEscaped(), QDir::toNativeSeparators(plan["folder"].toString()).toHtmlEscaped(), link.toHtmlEscaped()));
            tint(fwNote, fwState == "cancelled" ? "info" : "warn");
            fwNote->show();
        } else if (fwState == "here") {
            fwNote->setText(tr("The files are the ones scribbler was tried with, or files at hand that a printer is made from as they are."));
            tint(fwNote, "ok");
            fwNote->show();
        }
        if (fwState == "fetch" && plan["fetch_bytes"].toDouble() > 0 && fwHint->text().isEmpty())
            fwHint->setText(tr("%1 to fetch, kept in %2 for every later printer of this kind.").arg(megabytes(plan["fetch_bytes"].toDouble()), QDir::toNativeSeparators(plan["folder"].toString()).toHtmlEscaped()));
        if (at == 2) {
            foot();
            if (fwState == "failed" || fwState == "cancelled") {
                auto *again = extra(tr("Try again"), [this] { fetchNow(); });
                again->setDefault(true);
                extra(tr("Copy the link"), [this] {
                    for (const auto &fv : plan["files"].toArray())
                        if (fv.toObject()["fetch"].toBool() && fv.toObject()["url"].isString())
                            QGuiApplication::clipboard()->setText(fv.toObject()["url"].toString());
                });
                extra(tr("Choose the file…"), [this] { chooseOwn(); });
            } else if (fwState == "supply" || fwState == "here" || fwState == "plan") {
                extra(tr("Open the firmware folder"), [this] {
                    QDir().mkpath(plan["folder"].toString());
                    QDesktopServices::openUrl(QUrl::fromLocalFile(plan["folder"].toString()));
                });
                if (fwState == "supply")
                    extra(tr("Look again"), [this] { loadPlan(); });
            }
        }
    }

    // A file of the user's: checked when it has the name of the file this program knows, then
    // copied into the firmware folder, where making the printer finds it
    void chooseOwn()
    {
        const QString path = QFileDialog::getOpenFileName(this, tr("The %1's firmware").arg(modelName()));
        if (path.isEmpty())
            return;
        const QByteArray m = picked.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "check_own"}, {"path", path}}).toJson(QJsonDocument::Compact);
        fwHint->setText(tr("Checking %1…").arg(QFileInfo(path).fileName().toHtmlEscaped()));
        async(this, [m, j] { return take(nvm_fetch_json(m.constData(), j.constData(), nullptr, nullptr)); }, [this, path](const QJsonObject &r) {
            const QString expected = r["expected"].toObject()["file"].toString();
            if (!r["known"].toBool()) {
                QMessageBox::information(this, tr("Its firmware"),
                                         expected.isEmpty() ? tr("A file for this printer is taken by its name: put it into %1.").arg(QDir::toNativeSeparators(plan["folder"].toString()))
                                                            : tr("This file is not named as the %1's firmware is (%2): a printer is made from the file of that name, in %3.")
                                                                  .arg(modelName(), expected, QDir::toNativeSeparators(plan["folder"].toString())));
                return;
            }
            if (!r["differs"].isNull()) {
                QMessageBox box(QMessageBox::Warning, tr("A different file"),
                                tr("This file has the name of the maker's %1 but not its contents: %2. A damaged download, or a file someone changed. Firmware is never run on this computer, only inside the emulator; still, a printer made from it is not the one scribbler was tried with.")
                                    .arg(expected, r["differs"].toString()),
                                QMessageBox::NoButton, this);
                QPushButton *fetchInstead = box.addButton(tr("Fetch the maker's file instead"), QMessageBox::AcceptRole);
                box.addButton(tr("Use it anyway"), QMessageBox::DestructiveRole);
                box.exec();
                if (box.clickedButton() == fetchInstead)
                    return fetchNow();
            }
            const QString to = plan["folder"].toString() + "/" + QFileInfo(path).fileName();
            QDir().mkpath(plan["folder"].toString());
            fwHint->setText(tr("Copying it into the firmware folder…"));
            async(this, [path, to] { return QJsonObject{{"ok", QFile::exists(to) || QFile::copy(path, to)}}; }, [this](const QJsonObject &) { loadPlan(); });
        });
    }

    // ---- step 4: make it ready

    QWidget *buildReady()
    {
        readyStack = new QStackedWidget;
        // choose
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(24, 18, 24, 18);
        v->setSpacing(12);
        readyTitle = heading();
        v->addWidget(readyTitle);
        readyLead = wrapped();
        v->addWidget(readyLead);
        goldenChoice = new QRadioButton(tr("Make a golden printer by its recipe (recommended)"));
        goldenWords = wrapped();
        plainChoice = new QRadioButton(tr("Just make the printer"));
        plainWords = wrapped(tr("Ready to start in a minute; it begins at its first-start pages, and you take it through them yourself, as with a real one."));
        for (QLabel *l : {goldenWords, plainWords}) {
            l->setContentsMargins(26, 0, 0, 0);
            l->setStyleSheet(QStringLiteral("color: %1;").arg(shell::look().soft.name()));
        }
        v->addWidget(goldenChoice);
        v->addWidget(goldenWords);
        v->addWidget(plainChoice);
        v->addWidget(plainWords);
        auto *form = new QFormLayout;
        chipsChoice = new QComboBox;
        chipsChoice->addItem(tr("Simulated: fast (the usual choice)"), QStringLiteral("simulated"));
        chipsChoice->addItem(tr("Emulated: their maker's firmware, about a core each"), QStringLiteral("emulated"));
        form->addRow(tr("Controller chips"), chipsChoice);
        speedups = new QCheckBox;
        speedNote = wrapped();
        auto *sp = new QVBoxLayout;
        sp->addWidget(speedups);
        sp->addWidget(speedNote);
        form->addRow(tr("While the recipe runs"), sp);
        developer = new QCheckBox(tr("adb and a root shell (chosen now only: it puts scribbler's adb service on the printer's disk)"));
        developer->setChecked(true);
        form->addRow(tr("Developer access"), developer);
        auto *nameRow = new QHBoxLayout;
        thenMake = new QCheckBox(tr("Make a printer from it, named"));
        thenMake->setChecked(true);
        nameEdit = new QLineEdit;
        nameEdit->setMaxLength(60);
        connect(nameEdit, &QLineEdit::textChanged, this, [this] { if (at == 3) foot(); });
        nameRow->addWidget(thenMake);
        nameRow->addWidget(nameEdit, 1);
        form->addRow(tr("Then"), nameRow);
        v->addLayout(form);
        v->addStretch(1);
        connect(goldenChoice, &QRadioButton::toggled, this, [this] { choicesFollow(); });
        readyStack->addWidget(scrolled(w));
        // running
        auto *r = new QWidget;
        auto *h = new QHBoxLayout(r);
        h->setContentsMargins(24, 18, 24, 18);
        h->setSpacing(16);
        auto *left = new QVBoxLayout;
        runTitle = heading();
        left->addWidget(runTitle);
        runBar = new QProgressBar;
        runBar->setRange(0, 1000);
        runBar->setTextVisible(false);
        runBar->setMaximumHeight(10);
        left->addWidget(runBar);
        runHint = wrapped();
        left->addWidget(runHint);
        stepList = new QTreeWidget;
        stepList->setHeaderHidden(true);
        stepList->setColumnCount(3);
        stepList->setRootIsDecorated(false);
        stepList->setSelectionMode(QAbstractItemView::NoSelection);
        stepList->setFocusPolicy(Qt::NoFocus);
        stepList->header()->setStretchLastSection(false);
        stepList->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        stepList->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        stepList->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        left->addWidget(stepList, 1);
        runError = wrapped();
        runError->hide();
        left->addWidget(runError);
        h->addLayout(left, 6);
        auto *right = new QVBoxLayout;
        screenBox = new QWidget;
        screenBox->setMinimumSize(300, 200);
        auto *sb = new QVBoxLayout(screenBox);
        sb->setContentsMargins(0, 0, 0, 0);
        screenWait = new QLabel(tr("The printer's screen shows here once it is started."));
        screenWait->setAlignment(Qt::AlignCenter);
        screenWait->setWordWrap(true);
        screenWait->setStyleSheet(QStringLiteral("QLabel { color: %1; border: 1px dashed %2; border-radius: 8px; }").arg(shell::look().softer.name(), shell::look().line.name()));
        sb->addWidget(screenWait);
        right->addWidget(screenBox, 3);
        logTail = new QPlainTextEdit;
        logTail->setReadOnly(true);
        logTail->setMaximumBlockCount(400);
        logTail->setLineWrapMode(QPlainTextEdit::NoWrap);
        logTail->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        right->addWidget(logTail, 2);
        h->addLayout(right, 5);
        readyStack->addWidget(r);
        runTick = new QTimer(this);
        connect(runTick, &QTimer::timeout, this, [this] { runSays(); });
        return readyStack;
    }

    void fillChoices()
    {
        const QJsonObject m = offerOf(picked);
        const QJsonObject r = m["recipe"].toObject();
        readyStack->setCurrentIndex(0);
        readyTitle->setText(tr("Make the %1 ready").arg(m["name"].toString()));
        if (nameEdit->text().isEmpty() || !nameEdit->isModified())
            nameEdit->setText(tr("My %1").arg(m["name"].toString()));
        if (r.isEmpty()) {
            readyLead->setText(tr("A new %1 starts as one out of the box, at its maker's first-start pages. There is no recipe for it yet that takes it through them: you do, as with a real one.").arg(m["name"].toString()));
            goldenChoice->setEnabled(false);
            goldenWords->setText(tr("No recipe for the %1 yet.").arg(m["name"].toString()));
            plainChoice->setChecked(true);
        } else {
            readyLead->setText(tr("A new %1 starts as one out of the box: language, terms, network, then its maker's self-check. The recipe <b>%2</b> does all of it for you once, and keeps the result as a golden printer.")
                                   .arg(m["name"].toString(), r["id"].toString()));
            goldenChoice->setEnabled(true);
            goldenChoice->setChecked(true);
            goldenWords->setText(r["made"].toBool() ? tr("The golden printer %1 is there already: the printer is made from it in seconds.").arg(r["snapshot"].toString())
                                                    : tr("About %1, the printer's window open so you can watch. Afterwards every %2 you make from it is ready in seconds (%3).")
                                                          .arg(r["time_s"].isDouble() ? duration(r["time_s"].toDouble()) : tr("half an hour"), m["name"].toString(), r["snapshot"].toString()));
        }
        const QJsonArray sp = r["speedups"].toArray();
        if (sp.isEmpty()) {
            speedups->hide();
            speedNote->setText(tr("Nothing is sped up: %1 runs at the printer's own pace.").arg(r.isEmpty() ? tr("the printer") : r["id"].toString()));
        } else {
            const QJsonObject s = sp.first().toObject();
            speedups->show();
            speedups->setChecked(true);
            speedups->setText(tr("%1 while the recipe runs (less faithful: %2)").arg(s["label"].toString(), s["line"].toString()));
            speedNote->setText(tr("The recipe's choice; its golden printer has it off again and says it was used."));
        }
        speedNote->setStyleSheet(QStringLiteral("color: %1;").arg(shell::look().softer.name()));
        choicesFollow();
    }

    void choicesFollow()
    {
        const bool golden = goldenChoice->isChecked();
        const QJsonObject r = offerOf(picked)["recipe"].toObject();
        speedups->setEnabled(golden && !r["made"].toBool());
        developer->setEnabled(!golden);
        developer->setToolTip(golden ? tr("The recipe makes it with adb (it works through it)") : QString());
        chipsChoice->setEnabled(!golden);
        thenMake->setEnabled(golden);
        if (!golden)
            thenMake->setChecked(true);
        if (at == 3)
            foot();
    }

    void beginRun(const QJsonObject &r)
    {
        readyStack->setCurrentIndex(1);
        runRecipe = r["id"].toString();
        runSnapshot = r["snapshot"].toString();
        runExpected = r["time_s"].toDouble();
        runState = QStringLiteral("making");
        printerId.clear();
        runLog.clear();
        lastStep = QJsonObject();
        makeStderr.clear();
        stepList->clear();
        logTail->clear();
        runError->hide();
        delete screen;
        screen = nullptr;
        screenWait->show();
        runTitle->setText(tr("Making golden printer %1").arg(runSnapshot));
        runBar->setValue(0);
        runBar->setStyleSheet(QString());
        runClock.start();
        runTick->start(1000);
        runSays();
        if (onActive)
            onActive(true);
    }

    void startMaking()
    {
        const QJsonObject m = offerOf(picked);
        const QJsonObject r = m["recipe"].toObject();
        madeName = nameEdit->text().trimmed();
        if (goldenChoice->isChecked() && !r.isEmpty()) {
            if (r["made"].toBool())
                return fromGolden(r["snapshot"].toString());
            runGolden(r);
        } else {
            makePlain();
        }
    }

    void runGolden(const QJsonObject &r)
    {
        const QString tool = timingTool();
        beginRun(r);
        showStep(3);
        if (tool.isEmpty()) {
            runFailed(tr("The command line tool (scribbler) was not found beside this program."));
            return;
        }
        QStringList args{QStringLiteral("golden"), QStringLiteral("make"), r["id"].toString(), QStringLiteral("--model"), picked, QStringLiteral("--progress"), QStringLiteral("json")};
        if (!r["speedups"].toArray().isEmpty() && !speedups->isChecked())
            args << QStringLiteral("--no-speedups");
        logTail->appendPlainText(withoutHome(QStringLiteral("scribbler ") + args.join(' ')));
        make = new QProcess(this);
        connect(make, &QProcess::readyReadStandardOutput, this, [this] {
            while (make->canReadLine()) {
                const QJsonObject e = QJsonDocument::fromJson(make->readLine()).object();
                if (!e.isEmpty())
                    goldenEvent(e);
            }
        });
        connect(make, &QProcess::readyReadStandardError, this, [this] { makeStderr += QString::fromUtf8(make->readAllStandardError()); makeStderr = makeStderr.right(4000); });
        connect(make, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
            make->deleteLater();
            make = nullptr;
            if (runState == "making")
                runFailed(code == 0 ? tr("The job ended without a word.") : makeStderr.trimmed().section('\n', -1));
        });
        connect(make, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) {
                runFailed(tr("The command line tool could not be started."));
                make->deleteLater();
                make = nullptr;
            }
        });
        make->start(tool, args);
        foot();
    }

    QTreeWidgetItem *stepRow(int step)
    {
        while (stepList->topLevelItemCount() < step)
            new QTreeWidgetItem(stepList, {QString(), QString(), QString()});
        return stepList->topLevelItem(step - 1);
    }

    void goldenEvent(const QJsonObject &e)
    {
        const QString kind = e["kind"].toString();
        if (kind == "recipe") {
            printerId = e["printer"].toString();
            runLog = e["log"].toString();
            if (e["expected_s"].isDouble())
                runExpected = e["expected_s"].toDouble();
            if (!screen && !printerId.isEmpty() && fixture.isEmpty()) {
                screen = new ScreenView(printerId);
                screen->setAttribute(Qt::WA_TransparentForMouseEvents);     // (looked at only: the recipe touches the screen)
                screenBox->layout()->addWidget(screen);
                screenWait->hide();
            }
            foot();
        } else if (kind == "step") {
            const int i = e["step"].toInt();
            QTreeWidgetItem *it = stepRow(i);
            const QString state = e["state"].toString();
            it->setText(0, state == "ok" ? QStringLiteral("✓") : state == "failed" ? QStringLiteral("✕") : state == "skipped" ? QStringLiteral("–") : QStringLiteral("…"));
            it->setText(1, e["label"].toString());
            if (e["took_s"].isDouble())
                it->setText(2, duration(e["took_s"].toDouble()));
            else if (e["expected_s"].isDouble() && state == "running")
                it->setText(2, tr("≈ %1").arg(duration(e["expected_s"].toDouble())));
            const shell::Look l = shell::look();
            for (int c = 0; c < 3; c++)
                it->setBackground(c, state == "running" ? QBrush(l.picked) : QBrush());
            it->setForeground(0, state == "ok" ? l.okText : state == "failed" ? l.badText : l.link);
            stepList->scrollToItem(it);
            lastStep = e;
            runSays();
        } else if (kind == "line") {
            logTail->appendPlainText(withoutHome(e["text"].toString()));
        } else if (kind == "done") {
            runTick->stop();
            runState = QStringLiteral("done");
            madeMeta = e["snapshot"].toObject();
            madeSnapshot = runSnapshot;
            runBar->setValue(1000);
            if (thenMake->isChecked())
                fromGolden(runSnapshot);
            else {
                madeId.clear();
                drawDone();
                showStep(4);
            }
        } else if (kind == "failed") {
            runFailed(e["error"].toString());
        }
    }

    QJsonObject lastStep;

    void runSays()
    {
        const double t = runClock.isValid() ? runClock.elapsed() / 1000.0 : 0;
        const int step = lastStep["step"].toInt(), of = lastStep["of"].toInt();
        QString s = of ? tr("Step %1 of %2 · %3 so far").arg(step).arg(of).arg(duration(t)) : tr("%1 so far").arg(duration(t));
        // the bar: by the time the recipe took before, or by its steps, whichever is further
        const double bySteps = of ? double(qMax(0, step - 1)) / of : 0;
        if (runExpected > 0 && runState == "making") {
            s += t < runExpected ? tr(" · about %1 left (from the recipe's own times)").arg(duration(runExpected - t)) : tr(" · longer than its last run");
            runBar->setValue(int(1000 * qMin(0.99, qMax(bySteps, t / runExpected))));
        } else if (of) {
            runBar->setValue(int(1000 * bySteps));
        }
        if (runState == "making" || runState == "plain")
            runHint->setText(s);
    }

    void runFailed(const QString &why)
    {
        runTick->stop();
        runState = QStringLiteral("failed");
        const int step = lastStep["step"].toInt();
        runTitle->setText(step ? tr("The recipe stopped at step %1").arg(step) : tr("It did not work"));
        runHint->setText(tr("Stopped after %1.").arg(duration(runClock.isValid() ? runClock.elapsed() / 1000.0 : 0)));
        const shell::Look l = shell::look();
        runBar->setStyleSheet(QStringLiteral("QProgressBar::chunk { background: %1; }").arg(l.badText.name()));
        runError->setText(withoutHome(why).toHtmlEscaped() + (printerId.isEmpty() ? QString() : tr("<br>The printer is kept, switched off, to be looked at.")));
        runError->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %2; border-radius: 6px; padding: 7px 10px; }").arg(l.badBack.name(), l.badText.name()));
        runError->show();
        // the step it stopped at, marked so
        for (int i = 0; i < stepList->topLevelItemCount(); i++)
            if (stepList->topLevelItem(i)->text(0) == QStringLiteral("…")) {
                stepList->topLevelItem(i)->setText(0, QStringLiteral("✕"));
                stepList->topLevelItem(i)->setForeground(0, l.badText);
                for (int c = 0; c < 3; c++)
                    stepList->topLevelItem(i)->setBackground(c, QBrush());
            }
        if (at == 3)
            foot();
    }

    void stopMaking()
    {
        if (!make)
            return;
        if (QMessageBox::question(this, tr("Stop"), tr("Stop making the golden printer? The printer it is being made on is kept, to be looked at or deleted.")) != QMessageBox::Yes)
            return;
        make->terminate();
        if (!make->waitForFinished(3000))
            make->kill();
    }

    void openLog()
    {
        // the run's log, as the recipe named it (else where its first line says it is)
        if (!runLog.isEmpty())
            return void(QDesktopServices::openUrl(QUrl::fromLocalFile(runLog)));
        const QString text = logTail->toPlainText();
        const QRegularExpression re(QStringLiteral("its log: (.+\\.log)"));
        const QRegularExpressionMatch mt = re.match(text);
        if (mt.hasMatch())
            QDesktopServices::openUrl(QUrl::fromLocalFile(mt.captured(1).replace("~", QDir::homePath())));
    }

    static void plainLine(const char *text, void *user)
    {
        auto *self = static_cast<Page *>(user);
        const QString t = QString::fromUtf8(text);
        QMetaObject::invokeMethod(self, [self, t] { self->logTail->appendPlainText(withoutHome(t)); }, Qt::QueuedConnection);
    }

    void makePlain()
    {
        const QJsonObject m = offerOf(picked);
        beginRun(QJsonObject());
        runState = QStringLiteral("plain");
        runTitle->setText(tr("Making %1").arg(madeName));
        showStep(3);
        QJsonObject o;
        o["adb"] = developer->isChecked() ? "on" : "off";
        if (developer->isChecked() && m["board"].toObject()["shell"].toBool())
            o["shell"] = "on";
        o["run"] = chipsChoice->currentData().toString();
        const QByteArray n = madeName.toUtf8(), id = picked.toUtf8(), oj = QJsonDocument(o).toJson(QJsonDocument::Compact);
        async(this, [this, n, id, oj] { return take(nvm_create_with_json(n.constData(), id.constData(), "", oj.constData(), &Page::plainLine, this)); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool()) {
                runState = QStringLiteral("making");
                return runFailed(r["error"].toString());
            }
            runState = QStringLiteral("done");
            runTick->stop();
            madeId = r["id"].toString();
            madeSnapshot.clear();
            drawDone();
            showStep(4);
            if (selectPrinter)
                selectPrinter(madeId);
        });
    }

    // the printer from the golden printer (`create NAME from=GOLDEN`)
    void fromGolden(const QString &snap)
    {
        madeSnapshot = snap;
        runTitle->setText(tr("Making %1 from the golden printer %2").arg(madeName, snap));
        readyStack->setCurrentIndex(1);
        showStep(3);
        if (!fixture.isEmpty())
            return;
        const QByteArray s = snap.toUtf8(), n = madeName.toUtf8();
        async(this, [s, n] { return take(nvm_snapshot_do_json("from", s.constData(), n.constData(), "", nullptr, nullptr)); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool()) {
                runState = QStringLiteral("making");
                return runFailed(r["error"].toString());
            }
            madeId = r["id"].toString();
            runState = QStringLiteral("done");
            if (madeMeta.isEmpty())
                for (const auto &v : take(nvm_snapshots_json())["snapshots"].toArray())
                    if (v.toObject()["name"].toString() == madeSnapshot)
                        madeMeta = v.toObject();
            drawDone();
            showStep(4);
            if (selectPrinter)
                selectPrinter(madeId);
        });
    }

    // ---- step 5: done

    QWidget *buildDone()
    {
        auto *w = new QWidget;
        auto *v = new QVBoxLayout(w);
        v->setContentsMargins(24, 18, 24, 18);
        v->setSpacing(12);
        doneTitle = heading();
        v->addWidget(doneTitle);
        doneLead = wrapped();
        v->addWidget(doneLead);
        doneCards = new QWidget;
        doneCardsRow = new QHBoxLayout(doneCards);
        doneCardsRow->setContentsMargins(0, 0, 0, 0);
        doneCardsRow->setSpacing(14);
        v->addWidget(doneCards);
        v->addStretch(1);
        return w;
    }

    QFrame *doneCard(const QString &top, const QString &big, const QString &words)
    {
        const shell::Look l = shell::look();
        auto *c = new QFrame;
        c->setObjectName("card");
        c->setStyleSheet(QStringLiteral("QFrame#card { border: 1px solid %1; border-radius: 10px; background: %2; }").arg(l.line.name(), l.card.name()));
        auto *cv = new QVBoxLayout(c);
        cv->setContentsMargins(16, 14, 16, 14);
        auto *t = new QLabel(top);
        t->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        cv->addWidget(t);
        auto *b = new QLabel(big);
        QFont f = b->font();
        f.setPointSizeF(f.pointSizeF() * 1.35);
        f.setBold(true);
        b->setFont(f);
        cv->addWidget(b);
        auto *wl = wrapped(words);
        wl->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
        cv->addWidget(wl);
        return c;
    }

    void drawDone()
    {
        while (QLayoutItem *it = doneCardsRow->takeAt(0)) {
            delete it->widget();
            delete it;
        }
        const QJsonObject m = offerOf(picked);
        const QString model = m["name"].toString();
        doneTitle->setText(madeId.isEmpty() ? tr("The golden printer %1 is made").arg(madeSnapshot) : tr("Your %1 is ready").arg(model));
        QString lead;
        if (!madeSnapshot.isEmpty())
            lead = tr("Golden printer <b>%1</b>%2.").arg(madeSnapshot, madeMeta["took_s"].isDouble() ? tr(" was made in %1").arg(duration(madeMeta["took_s"].toDouble())) : QString());
        if (!madeId.isEmpty())
            lead += (lead.isEmpty() ? QString() : QStringLiteral(" ")) + tr("<b>%1</b> was made%2.").arg(madeName.toHtmlEscaped(), madeSnapshot.isEmpty() ? QString() : tr(" from it"));
        doneLead->setText(lead);
        if (!madeId.isEmpty()) {
            auto *c = doneCard(madeName, tr("Off · ready to start"),
                               madeSnapshot.isEmpty() ? tr("%1 · made from its firmware; it starts at its first-start pages").arg(model) : tr("%1 · from golden %2").arg(model, madeSnapshot));
            auto *row = new QHBoxLayout;
            auto *start = new QPushButton(tr("Start it"));
            const QString id = madeId;
            connect(start, &QPushButton::clicked, this, [this, id] { if (startPrinter) startPrinter(id); });
            auto *open = new QPushButton(tr("Open its window"));
            connect(open, &QPushButton::clicked, this, [this, id] { if (openWindow) openWindow(id); });
            row->addWidget(start);
            row->addWidget(open);
            row->addStretch(1);
            static_cast<QVBoxLayout *>(c->layout())->addLayout(row);
            doneCardsRow->addWidget(c, 1);
        }
        if (!madeSnapshot.isEmpty()) {
            const QString sped = madeMeta["speedups"].toString();
            auto *c = doneCard(tr("The golden printer"), madeSnapshot,
                               tr("Kept as a snapshot. File > New from a snapshot makes another %1 from it in seconds. %2")
                                   .arg(model, sped.isEmpty() || sped == "none" ? tr("Nothing was sped up.") : tr("Speed-ups: %1.").arg(sped.toHtmlEscaped())));
            // a recipe that starts from this golden printer (SimpleAF on a K1C): offered, never run by itself
            for (const auto &fv : m["follow_ons"].toArray()) {
                const QJsonObject f = fv.toObject();
                auto *b = new QPushButton(tr("Add: %1…").arg(f["title"].toString()));
                b->setToolTip(tr("Recipe %1, from this golden printer; about %2").arg(f["id"].toString(), f["time_s"].isDouble() ? duration(f["time_s"].toDouble()) : tr("?")));
                connect(b, &QPushButton::clicked, this, [this, f] {
                    madeName = tr("%1 (%2)").arg(nameEdit->text().trimmed(), f["id"].toString());
                    thenMake->setChecked(true);
                    runGolden(f);
                });
                static_cast<QVBoxLayout *>(c->layout())->addWidget(b, 0, Qt::AlignLeft);
            }
            doneCardsRow->addWidget(c, 1);
        }
        if (at == 4)
            foot();
    }
};

} // namespace wizard
