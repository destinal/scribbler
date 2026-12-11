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
#include <memory>
#ifdef Q_OS_UNIX
#include <pwd.h>
#include <unistd.h>
#endif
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
                fore = l.dark ? QColor(0x08, 0x11, 0x1c) : QColor(Qt::white);     // (on the mark's blue)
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

// A path for words: the home folder as ~, a long one cut in the middle (the whole in a tooltip)
inline QString shortPath(const QString &path, int most = 64)
{
    QString p = withoutHome(path);
#ifdef Q_OS_UNIX
    // (also the account's own home when HOME points elsewhere)
    if (const passwd *pw = getpwuid(getuid())) {
        const QString own = QString::fromLocal8Bit(pw->pw_dir);
        if (own.size() > 1 && (p == own || p.startsWith(own + QLatin1Char('/'))))
            p = QStringLiteral("~") + p.mid(own.size());
    }
#endif
    p = QDir::toNativeSeparators(p);
    return p.size() <= most ? p : p.left(most / 2 - 4) + QStringLiteral("…") + p.right(most / 2 + 3);
}

// Everything in a layout goes, the widgets of the layouts inside it too
inline void clearLayout(QLayout *l)
{
    while (QLayoutItem *it = l->takeAt(0)) {
        if (it->layout())
            clearLayout(it->layout());
        delete it->widget();
        delete it;
    }
}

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
        names = {tr("Your computer"), tr("Printer"), tr("Firmware"), tr("Build"), tr("Done")};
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

    // For a test run of the real wizard: SCRIBBLER_WIZARD_PLAY="ACTION ARG|...", each action done as soon
    // as it can be (tried twice a second): begin, next (when Next can be pressed), pick MODEL, plain,
    // golden, name TEXT, make (step 4's Make it), wait STEP (0-4), wait-fw STATE (plan, fetch, here,
    // failed...), wait-run STATE (making, done, failed...), wait-made (step 5 with a printer), cancel
    // (nvm_cancel), stop (the golden make, as Stop does), sleep SECONDS, grab FILE.png (the launcher's window), start (step 5's Start);
    // SCRIBBLER_WIZARD_SHOTS="DIR SECONDS": a picture of the window every SECONDS, DIR/wizard-NNNN.png
    void drive(const QString &script, const QString &shots)
    {
        auto steps = std::make_shared<QStringList>(script.split('|', Qt::SkipEmptyParts));
        auto since = std::make_shared<QElapsedTimer>();
        since->start();
        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this, steps, since, t] {
            if (steps->isEmpty())
                return t->deleteLater();
            const QString what = steps->first().section(' ', 0, 0), arg = steps->first().section(' ', 1);
            bool done = true;
            if (what == "begin")
                begin();
            else if (what == "next")
                done = next->isVisible() && next->isEnabled() && (forward(), true);
            else if (what == "pick")
                done = !offers.isEmpty() && (pickModel(arg), true);
            else if (what == "plain" || what == "golden")
                (what == "plain" ? plainChoice : goldenChoice)->setChecked(true);
            else if (what == "name")
                nameEdit->setText(arg);
            else if (what == "make")
                done = at == 3 && readyStack->currentIndex() == 0 && next->isEnabled() && (forward(), true);
            else if (what == "wait")
                done = at == arg.toInt();
            else if (what == "wait-fw")
                done = fwState == arg;
            else if (what == "wait-run")
                done = runState == arg;
            else if (what == "wait-made")
                done = at == 4 && !madeId.isEmpty();
            else if (what == "cancel")
                stopped = true, nvm_cancel();
            else if (what == "stop") {      // (the golden make's Stop, without its question)
                if (make) {
                    stopped = true;
                    make->terminate();
                    if (!make->waitForFinished(3000))
                        make->kill();
                }
            }
            else if (what == "sleep")
                done = since->elapsed() >= qint64(arg.toDouble() * 1000);
            else if (what == "grab")
                window()->grab().save(arg);
            else if (what == "start")
                done = at == 4 && !madeId.isEmpty() && (forward(), true);
            if (done) {
                fprintf(stderr, "wizard play: %s done\n", qPrintable(steps->first()));
                steps->removeFirst();
                since->restart();
            }
        });
        t->start(500);
        const QString dir = shots.section(' ', 0, 0);
        const double every = shots.section(' ', 1).toDouble();
        if (!dir.isEmpty() && every > 0) {
            auto n = std::make_shared<int>(0);
            auto *g = new QTimer(this);
            connect(g, &QTimer::timeout, this, [this, dir, n] { window()->grab().save(QStringLiteral("%1/wizard-%2.png").arg(dir).arg(++*n, 4, 10, QChar('0'))); });
            g->start(int(every * 1000));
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
    struct FileRow {
        Mark *mark;
        QLabel *name, *detail, *size;
        QProgressBar *bar;
    };
    QList<FileRow> rows;            // the plan's files, as drawn (rowNames: for which)
    QStringList rowNames;
    bool fetching = false;
    // step 4
    QLabel *readyTitle = nullptr, *readyLead = nullptr, *speedNote = nullptr;
    QRadioButton *goldenChoice = nullptr, *plainChoice = nullptr;
    QLabel *goldenWords = nullptr, *plainWords = nullptr;
    QComboBox *chipsChoice = nullptr;
    QComboBox *screenChoice = nullptr;      // (shown for a model whose touch screen has a processor of its own)
    QWidget *screenLabel = nullptr;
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
        v->addWidget(wrapped(tr("scribbler runs a 3D printer's real software (the maker's Linux system, Klipper and the touch screen) on emulated boards and chips, so you can try it without the printer. "
                                "scribbler doesn't include any maker's firmware: it's downloaded from the maker when you create a printer, or you provide the file.")));
        auto *card = new QFrame;
        card->setObjectName("card");
        const shell::Look l = shell::look();
        card->setStyleSheet(QStringLiteral("QFrame#card { border: 1px solid %1; border-radius: 10px; background: %2; }").arg(l.line.name(), l.card.name()));
        auto *cv = new QVBoxLayout(card);
        cv->setContentsMargins(16, 14, 16, 14);
        auto *ct = new QLabel(tr("The quickest way to your first printer"));
        ct->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        cv->addWidget(ct);
        cv->addWidget(wrapped(tr("1. Check your computer (about a minute) · 2. Choose a printer · 3. Download its firmware from the maker · 4. Let a recipe run its first-time setup and self-test once "
                                 "and save the result as a <b>golden printer</b>. Every printer you create from it after that is ready in seconds.")));
        auto *row = new QHBoxLayout;
        auto *go = new QPushButton(tr("Set up a printer"));
        go->setDefault(true);
        go->setStyleSheet(QStringLiteral("QPushButton { background: %1; color: white; border: 0; border-radius: 8px; padding: 9px 18px; font-weight: 600; }").arg(l.accent.name()));
        connect(go, &QPushButton::clicked, this, [this] { begin(); });
        auto *byHand = new QPushButton(tr("Create one manually (New…)"));
        connect(byHand, &QPushButton::clicked, this, [this] { if (onNewPrinter) onNewPrinter(); });
        auto *fromSnap = new QPushButton(tr("From a snapshot…"));
        connect(fromSnap, &QPushButton::clicked, this, [this] { if (onFromSnapshot) onFromSnapshot(); });
        row->addWidget(go);
        row->addWidget(byHand);
        row->addWidget(fromSnap);
        row->addStretch(1);
        cv->addLayout(row);
        v->addWidget(card);
        auto *hint = wrapped(tr("You see this page until you have a printer. After that, it's in the File menu."));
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
        closeButton = new QPushButton(tr("Close (keeps your progress)"));
        closeButton->setToolTip(tr("Downloaded files are kept, and a golden printer being built keeps building (it shows in the list)"));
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
    QString footFor;        // the firmware state step 3's buttons were made for
    bool stopped = false;   // the run was stopped by Stop or Cancel (not a failure)

    void foot()
    {
        footFor.clear();
        clearExtras();
        back->setVisible(at > 0 && at < 4 && !making() && runState != "failed");
        next->setVisible(true);
        next->setEnabled(true);
        if (at == 0) {
            back->setVisible(false);
            next->setText(onlyCheck ? tr("Done") : timingBusy ? tr("Next (timing test continues)") : tr("Next"));
            next->setEnabled(hostResult.contains("checks") && !(hostResult["exit"].toInt() == 2 && !onlyCheck && stops() > 0));
            extra(tr("Copy results"), [this] { copyResults(); });
            extra(tr("Check again"), [this] { checkHost(); });
        } else if (at == 1) {
            const QJsonObject m = offerOf(picked);
            next->setText(m["source_needed"].isArray() ? tr("Create it in New…") : tr("Next"));
            next->setEnabled(!picked.isEmpty() && needExit < 2);
        } else if (at == 2) {
            next->setText(fwState == "fetch" ? tr("Next (after download)") : fwState == "supply" ? tr("Next (once the file is added)") : tr("Next"));
            next->setEnabled(fwState == "here");
            if (fwState == "fetch")
                extra(tr("Cancel download"), [] { nvm_cancel(); });
        } else if (at == 3) {
            if (readyStack->currentIndex() == 0) {
                next->setText(tr("Create"));
                next->setEnabled(goldenChoice->isChecked() || !nameEdit->text().trimmed().isEmpty());
            } else if (runState == "failed") {
                next->setVisible(false);
                if (!printerId.isEmpty()) {
                    extra(tr("Open printer"), [this] { if (selectPrinter) selectPrinter(printerId); });
                    extra(tr("Export report…"), [this] { if (exportReport) exportReport(printerId); });
                }
                if (!runRecipe.isEmpty())
                    extra(tr("Recipe log"), [this] { openLog(); });
                auto *again = extra(tr("Start over"), [this] { runState.clear(); readyStack->setCurrentIndex(0); fillChoices(); foot(); });
                again->setDefault(true);
            } else {
                next->setVisible(false);
                if (!printerId.isEmpty())
                    extra(tr("Open window"), [this] { if (openWindow) openWindow(printerId); });
                if (make && make->state() != QProcess::NotRunning)
                    extra(tr("Stop"), [this] { stopMaking(); });
                if (runState == "plain")
                    extra(tr("Cancel"), [this] { stopped = true; nvm_cancel(); });
                auto *hint = new QLabel(tr("You can close this window: the build continues and shows in the list."));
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
        hostTitle = heading(tr("Checking your computer…"));
        v->addWidget(hostTitle);
        v->addWidget(wrapped(tr("Each check shows what it found and why it matters. Nothing on your computer is changed; if something needs fixing, you'll see what to do.")));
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
        hostTitle->setText(tr("Checking your computer…"));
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
                hostTitle->setText(tr("The checks couldn't run: %1").arg(r["error"].toString()));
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
            QString says = withoutHome(c["says"].toString()).toHtmlEscaped(), detail = withoutHome(c["detail"].toString()).toHtmlEscaped();
            const bool measuring = c["id"].toString() == "timing" && timingBusy;
            if (measuring) {
                level = QStringLiteral("run");
                says = tr("Measuring timing precision (short waits and two idle chips)… %1 of about 15 s").arg(timingClock.isValid() ? timingClock.elapsed() / 1000 : 0);
                detail = tr("Same test as scribbler timing --emulators. It keeps running if you continue.");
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
                auto *b = new QPushButton(tr("Copy folder path"));
                const QString path = hostResult["facts"].toObject()["work"].toString();
                connect(b, &QPushButton::clicked, this, [path] { QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path)); });
                checksGrid->addWidget(b, row, 3, Qt::AlignTop);
            } else if (act == "choose-folder") {
                auto *b = new QPushButton(tr("Open folder"));
                const QString path = hostResult["facts"].toObject()["work"].toString();
                connect(b, &QPushButton::clicked, this, [path] { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); });
                checksGrid->addWidget(b, row, 3, Qt::AlignTop);
            }
            row++;
        }
        const int exit = hostResult["exit"].toInt();
        if (!hostResult.contains("checks"))
            hostTitle->setText(tr("Checking your computer…"));
        else if (exit == 2)
            hostTitle->setText(tr("Your computer can't run printers yet"));
        else if (warns)
            hostTitle->setText(warns == 1 ? tr("Your computer is ready, with one warning") : tr("Your computer is ready, with %1 warnings").arg(warns));
        else
            hostTitle->setText(tr("Your computer is ready"));
        hostNote->setVisible(warns > 0);
        if (exit == 2) {
            hostNote->setText(tr("Items marked with a cross prevent creating or starting a printer. See the details for how to fix them."));
            tint(hostNote, "stop");
        } else {
            hostNote->setText(tr("You can continue. Warnings may slow printers down or affect a later step, but they won't stop setup. Disk space is checked again once you choose a printer."));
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
        v->addWidget(heading(tr("Choose a printer")));
        v->addWidget(wrapped(tr("Printers marked \"works\" have been tested to start, home, level and print. Firmware is downloaded from the maker for you; for a few printers the maker offers no download, so you provide the file.")));
        auto *row = new QHBoxLayout;
        findModel = new QLineEdit;
        findModel->setPlaceholderText(tr("Search models"));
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
            return tr("<b>You provide it</b>: a copy of a real printer's eMMC (made in New…)");
        if (m["firmware_at_hand"].toBool())
            return tr("Firmware already downloaded");
        if (m["can_fetch"].toBool())
            return m["maker"].toString().isEmpty() ? tr("Downloaded from the project's releases") : tr("Firmware downloaded from %1").arg(m["maker"].toString());
        return tr("<b>You provide it</b>: %1").arg(m["where"].toString().section(". ", 0, 0).toHtmlEscaped());
    }

    QString recipeWords(const QJsonObject &m) const
    {
        const QJsonObject r = m["recipe"].toObject();
        if (r.isEmpty())
            return tr("No recipe yet: starts at its first-run setup screens");
        QString t = tr("Golden: %1").arg(r["snapshot"].toString());
        if (r["time_s"].isDouble())
            t += tr(", about %1").arg(duration(r["time_s"].toDouble()));
        if (r["made"].toBool())
            t += tr(" (built)");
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
            if (state == "works" && !m["tested_version"].toString().isEmpty())
                name->setToolTip(tr("Tested with firmware version %1").arg(m["tested_version"].toString()));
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
        pickHint->setText(untested->isChecked() ? tr("All printers, sorted by maker.") : tr("Showing the %1 tested printers.").arg(works));
    }

    void pickModel(const QString &id)
    {
        picked = id;
        for (auto &c : cards)
            c.second->setPicked(c.first == id);
        const QJsonObject m = offerOf(id);
        needExit = 0;
        needNote->show();
        needNote->setText(tr("Checking what the %1 needs…").arg(m["name"].toString()));
        tint(needNote, "info");
        foot();
        auto said = [this, m](const QJsonObject &r) {
            const QJsonObject n = r["needs"].toObject();
            needExit = r["exit"].toInt();
            if (!m["needs"].isObject() && needExit < 2) {      // (an untested model: nothing measured or estimated)
                needNote->setText(tr("Requirements for the %1 aren't known yet.").arg(m["name"].toString()));
                tint(needNote, "info");
                return foot();
            }
            QString disk;
            for (const auto &c : r["checks"].toArray())
                if (c.toObject()["id"].toString() == "disk")
                    disk = c.toObject()["says"].toString();
            const QString needs = tr("The %1 needs about %2 GB of disk space (with its golden printer), plus %3 GB of memory and %4 cores while running")
                                      .arg(m["name"].toString())
                                      .arg(n["disk_gb"].toDouble(), 0, 'f', 0)
                                      .arg(n["mem_gb"].toDouble(), 0, 'f', 1)
                                      .arg(n["cores"].toDouble(), 0, 'f', 1);
            if (needExit == 2) {
                needNote->setText(needs + tr(". Not enough space: %1. Free up some space, or keep printers somewhere else (SCRIBBLER_WORK).").arg(disk));
                tint(needNote, "stop");
            } else {
                needNote->setText(needs + tr(". Your computer has enough room."));
                tint(needNote, "ok");
            }
            if (n["estimate"].toBool())
                needNote->setText(needNote->text() + tr(" (estimates)"));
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
        fwTitle->setText(tr("Firmware"));
        fwLead->setText(tr("Checking what's needed…"));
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
            supplied |= o["role"].toString() == "supplied" && o["local"].isNull();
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
            fwHint->setText(withoutHome(e["text"].toString()).remove(QRegularExpression(QStringLiteral("\\b[0-9a-f]{32}_"))).toHtmlEscaped());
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
        const shell::Look l = shell::look();
        const QString name = modelName();
        if (fwState == "fetch")
            fwTitle->setText(tr("Downloading firmware"));
        else if (fwState == "here")
            fwTitle->setText(tr("Firmware ready"));
        else if (fwState == "supply")
            fwTitle->setText(tr("Firmware needed"));
        else
            fwTitle->setText(tr("Firmware"));
        if (fwState == "supply")
            fwLead->setText(tr("The maker doesn't offer a download scribbler can use, so you'll need to get the file yourself and add it to the firmware folder. scribbler never shares or re-hosts a maker's files."));
        else if (fwState == "fetch")
            fwLead->setText(tr("Downloading from the maker. Each file is verified before it's kept, and an interrupted download picks up where it left off."));
        else if (fwState == "here")
            fwLead->setText(tr("Everything needed for the %1 is downloaded and verified.").arg(name));
        else
            fwLead->setText(plan.isEmpty() ? tr("Checking what's needed…") : QString());
        // the rows: made once for the plan's files, then only their words, marks and bars change
        // (progress comes four times a second)
        QStringList files;
        for (const auto &fv : plan["files"].toArray())
            files << fv.toObject()["file"].toString();
        if (files != rowNames) {
            clearLayout(filesGrid);
            rows.clear();
            rowNames = files;
            for (int r = 0; r < files.size(); r++) {
                FileRow w;
                w.mark = new Mark(QStringLiteral("info"));
                w.name = new QLabel;
                QFont nf = w.name->font();
                nf.setWeight(QFont::DemiBold);
                w.name->setFont(nf);
                w.name->setTextInteractionFlags(Qt::TextSelectableByMouse);
                w.detail = new QLabel;
                w.detail->setWordWrap(true);
                w.detail->setTextFormat(Qt::PlainText);
                w.detail->setStyleSheet(QStringLiteral("color: %1;").arg(l.soft.name()));
                w.bar = new QProgressBar;
                w.bar->setRange(0, 1000);
                w.bar->setTextVisible(false);
                w.bar->setFixedHeight(6);
                w.bar->hide();
                w.size = new QLabel;
                w.size->setTextFormat(Qt::RichText);
                w.size->setAlignment(Qt::AlignRight | Qt::AlignTop);
                w.size->setMinimumWidth(170);
                auto *cell = new QWidget;      // (one widget a row: its height follows the wrapped words)
                auto *col = new QVBoxLayout(cell);
                col->setContentsMargins(0, 0, 0, 0);
                col->setSpacing(3);
                col->addWidget(w.name);
                col->addWidget(w.detail);
                col->addWidget(w.bar);
                filesGrid->addWidget(w.mark, r, 0, Qt::AlignTop);
                filesGrid->addWidget(cell, r, 1);
                filesGrid->addWidget(w.size, r, 2, Qt::AlignTop);
                rows << w;
            }
        }
        int row = 0;
        for (const auto &fv : plan["files"].toArray()) {
            const QJsonObject f = fv.toObject();
            const QString file = f["file"].toString();
            const QJsonObject p = fetchProgress.value(file);
            FileRow &w = rows[row];
            QString level = f["local"].isString() || f["role"].toString() == "adbd" ? QStringLiteral("ok") : QStringLiteral("info");
            if (!p.isEmpty())
                level = p["end"].toBool() ? QStringLiteral("ok") : QStringLiteral("run");
            if ((fwState == "failed" || fwState == "cancelled") && f["fetch"].toBool() && (p.isEmpty() || !p["end"].toBool()))
                level = QStringLiteral("stop");
            if (fwState == "supply" && f["role"].toString() == "supplied")
                level = QStringLiteral("warn");
            w.mark->setLevel(level);
            w.name->setText(file);
            // "From Creality's file server · latest version (1.1.0.17) · size and MD5 verified · saved in ~/…/"
            QString detail = f["detail"].toString();
            const QString local = f["local"].toString();
            const bool path = QDir::isAbsolutePath(local);
            if (f["role"].toString() == "adbd")
                detail += tr(" · nothing to download");
            else if (path)
                detail += tr(" · saved in %1").arg(shortPath(QFileInfo(local).path() + QStringLiteral("/")));
            else if (!local.isEmpty())
                detail += tr(" · already downloaded");
            w.detail->setToolTip(path ? QDir::toNativeSeparators(withoutHome(local)) : QString());
            w.detail->setText(detail);
            const bool going = !p.isEmpty() && !p["end"].toBool();
            w.bar->setVisible(going);
            if (going) {
                const double total = p["total"].toDouble();
                w.bar->setValue(total > 0 ? int(1000 * p["done"].toDouble() / total) : 0);
            }
            QString size = f["size"].isDouble() ? megabytes(f["size"].toDouble()) : f["fetch"].toBool() ? tr("size shown when downloading") : QString();
            if (f["role"].toString() == "adbd")
                size = tr("included");
            if (!p.isEmpty() && !p["end"].toBool()) {
                size = tr("%1 of %2").arg(megabytes(p["done"].toDouble()), megabytes(p["total"].toDouble()));
                if (p["rate"].toDouble() > 0)
                    size += QStringLiteral("<br>") + tr("%1/s").arg(megabytes(p["rate"].toDouble()));
                if (p["left_s"].isDouble())
                    size += tr(" · %1 left").arg(duration(p["left_s"].toDouble()));
                if (p["resumed_at"].isDouble())
                    size += QStringLiteral("<br>") + tr("resumed at %1").arg(megabytes(p["resumed_at"].toDouble()));
            } else if (f["fetch"].toBool() && fwState == "fetch" && p.isEmpty()) {
                size += QStringLiteral("<br>") + tr("waiting");
            }
            w.size->setText(size);
            row++;
        }
        filesBox->setVisible(row > 0);
        fwHint->setVisible(fwState != "here");      // (its last words, "checking …", are done with)
        fwNote->hide();
        if (fwState == "supply") {
            fwNote->setText(tr("%1<br><br>Put the file in <b>%2</b>, then click <i>Check again</i>.")
                                .arg(plan["where"].toString().toHtmlEscaped(), shortPath(plan["folder"].toString()).toHtmlEscaped()));
            tint(fwNote, "info");
            fwNote->show();
        } else if (fwState == "failed" || fwState == "cancelled") {
            QString link;
            for (const auto &fv : plan["files"].toArray())
                if (fv.toObject()["fetch"].toBool() && fv.toObject()["url"].isString())
                    link = fv.toObject()["url"].toString();
            fwNote->setText(fwState == "cancelled" ? tr("Download stopped. What was downloaded so far is kept, and the next try continues from there.")
                                                   : tr("%1<br><br>No internet connection, or the maker's server didn't respond? Try again later, or download the file on another computer "
                                                        "(the maker's link is below) and put it in %2.<br><span style=\"font-family:monospace\">%3</span>")
                                                         .arg(withoutHome(fwError).toHtmlEscaped(), shortPath(plan["folder"].toString()).toHtmlEscaped(), link.toHtmlEscaped()));
            tint(fwNote, fwState == "cancelled" ? "info" : "warn");
            fwNote->show();
        } else if (fwState == "here") {
            // green only when every file is the one scribbler was tested with; else say which isn't
            QStringList untested;
            for (const auto &fv : plan["files"].toArray()) {
                const QJsonObject f = fv.toObject();
                if (f["tested"].toBool())
                    continue;
                const QString v = f["version"].toString(), t = f["tested_version"].toString();
                const QString what = f["role"] == "update" ? tr("The update file") : f["role"] == "factory" ? tr("The factory package") : tr("Your file");
                const int cmp = v.isEmpty() || t.isEmpty() ? 0 : QVersionNumber::compare(QVersionNumber::fromString(v), QVersionNumber::fromString(t));
                if (cmp > 0)
                    untested << tr("%1 %2 is newer than the one scribbler was tested with (%3); it will be used as is.").arg(what, v, t);
                else if (cmp < 0)
                    untested << tr("%1 %2 is older than the one scribbler was tested with (%3); it will be used as is.").arg(what, v, t);
                else
                    untested << tr("%1 %2 hasn't been tested with scribbler; it will be used as is.").arg(what, v.isEmpty() ? f["file"].toString() : v);
            }
            QString testedWith;
            for (const auto &fv : plan["files"].toArray())
                if (fv.toObject()["role"] == "update" && fv.toObject()["tested"].toBool())
                    testedWith = fv.toObject()["tested_version"].toString();
            fwNote->setText(!untested.isEmpty() ? untested.join(' ').toHtmlEscaped()
                            : testedWith.isEmpty() ? tr("These are the exact files scribbler was tested with.")
                                                   : tr("These are the exact files scribbler was tested with (firmware %1).").arg(testedWith.toHtmlEscaped()));
            tint(fwNote, untested.isEmpty() ? "ok" : "warn");
            fwNote->show();
        }
        if (fwState == "fetch" && plan["fetch_bytes"].toDouble() > 0 && fwHint->text().isEmpty())
            fwHint->setText(tr("%1 to download. Saved in %2 and reused for every printer of this model.").arg(megabytes(plan["fetch_bytes"].toDouble()), shortPath(plan["folder"].toString()).toHtmlEscaped()));
        if (at == 2 && footFor != fwState) {     // (the buttons only when the state changes: not at each progress)
            foot();
            footFor = fwState;
            if (fwState == "failed" || fwState == "cancelled") {
                auto *again = extra(tr("Try again"), [this] { fetchNow(); });
                again->setDefault(true);
                extra(tr("Copy link"), [this] {
                    for (const auto &fv : plan["files"].toArray())
                        if (fv.toObject()["fetch"].toBool() && fv.toObject()["url"].isString())
                            QGuiApplication::clipboard()->setText(fv.toObject()["url"].toString());
                });
                extra(tr("Choose file…"), [this] { chooseOwn(); });
            } else if (fwState == "supply" || fwState == "here" || fwState == "plan") {
                extra(tr("Open firmware folder"), [this] {
                    QDir().mkpath(plan["folder"].toString());
                    QDesktopServices::openUrl(QUrl::fromLocalFile(plan["folder"].toString()));
                });
                if (fwState == "supply")
                    extra(tr("Check again"), [this] { loadPlan(); });
            }
        }
    }

    // A file of the user's: checked when it has the name of the file this program knows, then
    // copied into the firmware folder, where making the printer finds it
    void chooseOwn()
    {
        const QString path = QFileDialog::getOpenFileName(this, tr("Choose the %1 firmware").arg(modelName()));
        if (path.isEmpty())
            return;
        const QByteArray m = picked.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "check_own"}, {"path", path}}).toJson(QJsonDocument::Compact);
        fwHint->setText(tr("Verifying %1…").arg(QFileInfo(path).fileName().toHtmlEscaped()));
        async(this, [m, j] { return take(nvm_fetch_json(m.constData(), j.constData(), nullptr, nullptr)); }, [this, path](const QJsonObject &r) {
            const QString expected = r["expected"].toObject()["file"].toString();
            if (!r["known"].toBool()) {
                QMessageBox::information(this, tr("Firmware"),
                                         expected.isEmpty() ? tr("Firmware files are recognized by their name: put the file in %1.").arg(shortPath(plan["folder"].toString()))
                                                            : tr("This file doesn't have the %1 firmware's name (%2). scribbler uses the file with that name, in %3.")
                                                                  .arg(modelName(), expected, shortPath(plan["folder"].toString())));
                return;
            }
            if (!r["differs"].isNull()) {
                QMessageBox box(QMessageBox::Warning, tr("File doesn't match"),
                                tr("This file is named like the maker's %1, but its contents are different: %2. It may be a damaged download or a modified file. Firmware never runs on your computer, only inside the emulator, but a printer made from it won't match what scribbler was tested with.")
                                    .arg(expected, r["differs"].toString()),
                                QMessageBox::NoButton, this);
                QPushButton *fetchInstead = box.addButton(tr("Download the maker's file instead"), QMessageBox::AcceptRole);
                box.addButton(tr("Use it anyway"), QMessageBox::DestructiveRole);
                box.exec();
                if (box.clickedButton() == fetchInstead)
                    return fetchNow();
            }
            const QString to = plan["folder"].toString() + "/" + QFileInfo(path).fileName();
            QDir().mkpath(plan["folder"].toString());
            fwHint->setText(tr("Copying it to the firmware folder…"));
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
        goldenChoice = new QRadioButton(tr("Build a golden printer with its recipe (recommended)"));
        goldenWords = wrapped();
        plainChoice = new QRadioButton(tr("Just create the printer"));
        plainWords = wrapped(tr("Ready in about a minute. It starts at its first-run setup screens, and you go through them yourself, just like with a real printer."));
        for (QLabel *l : {goldenWords, plainWords}) {
            l->setContentsMargins(26, 0, 0, 0);
            l->setStyleSheet(QStringLiteral("color: %1;").arg(shell::look().soft.name()));
        }
        v->addWidget(goldenChoice);
        v->addWidget(goldenWords);
        v->addWidget(plainChoice);
        v->addWidget(plainWords);
        auto *form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);     // (wrapped words get the row's width)
        chipsChoice = new QComboBox;
        chipsChoice->addItem(tr("Simulated: fast (recommended)"), QStringLiteral("simulated"));
        chipsChoice->addItem(tr("Emulated: runs the chip maker's firmware, about one core per chip"), QStringLiteral("emulated"));
        form->addRow(tr("Controller chips"), chipsChoice);
        // a touch screen with a processor of its own (the Plus 4's): its firmware emulated, or our model of the panel
        screenChoice = new QComboBox;
        screenChoice->addItem(tr("Emulated: runs the panel's own firmware, about one core"), QStringLiteral("emulated"));
        screenChoice->addItem(tr("Simulated: our model of the panel, a few per cent of a core"), QStringLiteral("simulated"));
        screenChoice->setToolTip(tr("Either way the screen shows QIDI's screen program. You can switch later in the printer's settings."));
        form->addRow(tr("Touch screen"), screenChoice);
        screenLabel = form->labelForField(screenChoice);
        speedups = new QCheckBox;
        speedNote = wrapped();
        auto *sp = new QVBoxLayout;
        sp->addWidget(speedups);
        sp->addWidget(speedNote);
        form->addRow(tr("While the recipe runs"), sp);
        developer = new QCheckBox(tr("adb and a root shell (can only be chosen now: it installs scribbler's adb service on the printer's disk)"));
        developer->setChecked(true);
        form->addRow(tr("Developer access"), developer);
        auto *nameRow = new QHBoxLayout;
        thenMake = new QCheckBox(tr("Then create a printer from it, named"));
        thenMake->setChecked(true);
        nameEdit = new QLineEdit;
        nameEdit->setMaxLength(60);
        connect(nameEdit, &QLineEdit::textChanged, this, [this] { if (at == 3) foot(); });
        nameRow->addWidget(thenMake);
        nameRow->addWidget(nameEdit, 1);
        form->addRow(tr("Afterwards"), nameRow);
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
        left->addStretch(0);        // (takes the room when there is no step list: a plain create)
        h->addLayout(left, 6);
        auto *right = new QVBoxLayout;
        screenBox = new QWidget;
        screenBox->setMinimumSize(300, 200);
        auto *sb = new QVBoxLayout(screenBox);
        sb->setContentsMargins(0, 0, 0, 0);
        screenWait = new QLabel(tr("The printer's screen appears here once it starts."));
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
        readyTitle->setText(tr("Build the %1").arg(m["name"].toString()));
        if (nameEdit->text().isEmpty() || !nameEdit->isModified())
            nameEdit->setText(tr("My %1").arg(m["name"].toString()));
        if (r.isEmpty()) {
            readyLead->setText(tr("A new %1 starts just like one fresh out of the box, at the maker's first-run setup screens. There's no recipe for it yet, so you go through them yourself, just like with a real printer.").arg(m["name"].toString()));
            goldenChoice->setEnabled(false);
            goldenWords->setText(tr("No recipe for the %1 yet.").arg(m["name"].toString()));
            plainChoice->setChecked(true);
        } else {
            readyLead->setText(tr("A new %1 starts just like one fresh out of the box: language, terms, network, then the maker's self-test. The recipe <b>%2</b> does all of this for you once and saves the result as a golden printer.")
                                   .arg(m["name"].toString(), r["id"].toString()));
            goldenChoice->setEnabled(true);
            goldenChoice->setChecked(true);
            goldenWords->setText(r["made"].toBool() ? tr("The golden printer %1 is already built, so your printer will be ready in seconds.").arg(r["snapshot"].toString())
                                                    : tr("Takes about %1, with the printer's window open so you can watch. After that, every %2 you create from it (%3) is ready in seconds.")
                                                          .arg(r["time_s"].isDouble() ? duration(r["time_s"].toDouble()) : tr("half an hour"), m["name"].toString(), r["snapshot"].toString()));
        }
        const bool serialScreen = m["serial_screen"].isObject();
        screenChoice->setVisible(serialScreen);
        if (screenLabel)
            screenLabel->setVisible(serialScreen);
        if (!serialScreen)
            screenChoice->setCurrentIndex(0);
        const QJsonArray sp = r["speedups"].toArray();
        if (sp.isEmpty()) {
            speedups->hide();
            speedNote->setText(r.isEmpty() ? tr("None. The printer runs at its real speed.") : tr("None. The recipe runs the printer at its real speed."));
        } else {
            const QJsonObject s = sp.first().toObject();
            speedups->show();
            speedups->setChecked(true);
            speedups->setText(tr("%1 while the recipe runs (less faithful: %2)").arg(s["label"].toString(), s["line"].toString()));
            speedNote->setText(tr("Chosen by the recipe. It's turned off again in the golden printer, which notes that it was used."));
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
        developer->setToolTip(golden ? tr("The recipe needs adb to do its work") : QString());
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
        stopped = false;
        stepList->setVisible(!r.isEmpty());     // (a plain create has no steps)
        lastStep = QJsonObject();
        makeStderr.clear();
        stepList->clear();
        logTail->clear();
        runError->hide();
        delete screen;
        screen = nullptr;
        screenWait->show();
        runTitle->setText(tr("Building golden printer %1").arg(runSnapshot));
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
            runFailed(tr("The command-line tool (scribbler) wasn't found next to the launcher."));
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
                runFailed(code == 0 ? tr("The build ended without an error message.") : makeStderr.trimmed().section('\n', -1));
        });
        connect(make, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) {
                runFailed(tr("The command-line tool couldn't be started."));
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
            logTail->appendPlainText(withoutHome(e["text"].toString()).remove(QRegularExpression(QStringLiteral("\\b[0-9a-f]{32}_"))));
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
            s += t < runExpected ? tr(" · about %1 left (based on the recipe's past runs)").arg(duration(runExpected - t)) : tr(" · taking longer than last time");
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
        const QString after = duration(runClock.isValid() ? runClock.elapsed() / 1000.0 : 0);
        const shell::Look l = shell::look();
        if (stopped && !printerId.isEmpty()) {
            // the recipe's process is gone, its printer is not: switched off here (else its emulators run on)
            const QByteArray i = printerId.toUtf8();
            async(this, [i] { return take(nvm_stop_json(i.constData())); }, [](const QJsonObject &) {});
        }
        if (stopped) {      // (by Stop or Cancel: no error, say what is left)
            runTitle->setText(step ? tr("Stopped at step %1").arg(step) : tr("Stopped"));
            runHint->setText(tr("Stopped after %1.").arg(after));
            runBar->setStyleSheet(QStringLiteral("QProgressBar::chunk { background: %1; }").arg(l.soft.name()));
            runError->setText(!printerId.isEmpty() ? tr("The printer it was being built on is kept (turned off) so you can look into it or delete it.")
                                                   : runRecipe.isEmpty() ? tr("Nothing was kept: the printer wasn't created.") : tr("Nothing was kept."));
            tint(runError, "info");
        } else {
            runTitle->setText(step ? tr("The recipe stopped at step %1").arg(step) : tr("Build failed"));
            runHint->setText(tr("Stopped after %1.").arg(after));
            runBar->setStyleSheet(QStringLiteral("QProgressBar::chunk { background: %1; }").arg(l.badText.name()));
            runError->setText(withoutHome(why).toHtmlEscaped() + (printerId.isEmpty() ? QString() : tr("<br>The printer is kept (turned off) so you can look into it.")));
            runError->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %2; border-radius: 6px; padding: 7px 10px; }").arg(l.badBack.name(), l.badText.name()));
        }
        runError->show();
        // the step it stopped at, marked so
        for (int i = 0; i < stepList->topLevelItemCount(); i++)
            if (stepList->topLevelItem(i)->text(0) == QStringLiteral("…")) {
                stepList->topLevelItem(i)->setText(0, stopped ? QStringLiteral("–") : QStringLiteral("✕"));
                stepList->topLevelItem(i)->setForeground(0, stopped ? l.soft : l.badText);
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
        if (QMessageBox::question(this, tr("Stop"), tr("Stop building the golden printer? The printer it's being built on is kept, so you can look into it or delete it.")) != QMessageBox::Yes)
            return;
        stopped = true;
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
        QMetaObject::invokeMethod(self, [self, t] { self->logTail->appendPlainText(withoutHome(t).remove(QRegularExpression(QStringLiteral("\\b[0-9a-f]{32}_")))); }, Qt::QueuedConnection);
    }

    void makePlain()
    {
        const QJsonObject m = offerOf(picked);
        beginRun(QJsonObject());
        runState = QStringLiteral("plain");
        runTitle->setText(tr("Creating %1").arg(madeName));
        showStep(3);
        QJsonObject o;
        o["adb"] = developer->isChecked() ? "on" : "off";
        if (developer->isChecked() && m["board"].toObject()["shell"].toBool())
            o["shell"] = "on";
        o["run"] = chipsChoice->currentData().toString();
        if (m["serial_screen"].isObject() && screenChoice->currentData().toString() != "emulated")
            o["screen"] = screenChoice->currentData().toString();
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
        runTitle->setText(tr("Creating %1 from the golden printer %2").arg(madeName, snap));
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
            // (the touch screen chosen: a setting of the new printer, as `create` would have made it)
            if (offerOf(picked)["serial_screen"].isObject() && screenChoice->currentData().toString() != "emulated") {
                const QByteArray i = madeId.toUtf8(), v = QJsonDocument(QJsonObject{{"screen", screenChoice->currentData().toString()}}).toJson(QJsonDocument::Compact);
                take(nvm_set_settings_json(i.constData(), v.constData()));
            }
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
        doneTitle->setText(madeId.isEmpty() ? tr("Golden printer %1 is built").arg(madeSnapshot) : tr("Your %1 is ready").arg(model));
        QString lead;
        if (!madeSnapshot.isEmpty())
            lead = tr("Golden printer <b>%1</b>%2.").arg(madeSnapshot, madeMeta["took_s"].isDouble() ? tr(" was built in %1").arg(duration(madeMeta["took_s"].toDouble())) : QString());
        if (!madeId.isEmpty())
            lead += (lead.isEmpty() ? QString() : QStringLiteral(" ")) + tr("<b>%1</b> was created%2.").arg(madeName.toHtmlEscaped(), madeSnapshot.isEmpty() ? QString() : tr(" from it"));
        doneLead->setText(lead);
        if (!madeId.isEmpty()) {
            auto *c = doneCard(madeName, tr("Off · ready to start"),
                               madeSnapshot.isEmpty() ? tr("%1 · created from its firmware; starts at its first-run setup screens").arg(model) : tr("%1 · from golden %2").arg(model, madeSnapshot));
            auto *row = new QHBoxLayout;
            auto *start = new QPushButton(tr("Start"));
            const QString id = madeId;
            connect(start, &QPushButton::clicked, this, [this, id] { if (startPrinter) startPrinter(id); });
            auto *open = new QPushButton(tr("Open window"));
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
                               tr("Saved as a snapshot. Use File > New from a snapshot to create another %1 from it in seconds. %2")
                                   .arg(model, sped.isEmpty() || sped == "none" ? tr("No speed-ups were used.") : tr("Speed-ups: %1.").arg(sped.toHtmlEscaped())));
            // a recipe that starts from this golden printer (SimpleAF on a K1C): offered, never run by itself
            for (const auto &fv : m["follow_ons"].toArray()) {
                const QJsonObject f = fv.toObject();
                auto *b = new QPushButton(tr("Add: %1…").arg(f["title"].toString()));
                b->setToolTip(tr("Recipe %1, starting from this golden printer; takes about %2").arg(f["id"].toString(), f["time_s"].isDouble() ? duration(f["time_s"].toDouble()) : tr("?")));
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
